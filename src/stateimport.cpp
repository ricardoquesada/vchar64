/****************************************************************************
Copyright 2015-2026 Ricardo Quesada

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
****************************************************************************/

// Bounds-checked, endian-safe binary importers for StateImport (vchar64_core).
//
// Security and correctness invariants enforced across all parsers:
// - Bounded clamping with stream seeks: CharPad CTM v4-v9 and VChar64 files
//   can declare up to 65,536 characters or tiles. ReadClampedCharset(),
//   ReadClampedTileColors(), and metadata readers (CTM v4-v7 char_attribs,
//   CTM v8-v9 CHARMATRS / CTM v6-v9 TILETAGS / TILENAMES, and VChar64 v6
//   FourCC chunks "MNAM", "KERN", "CHCL", "CHMT", "TLTG", "TLNM", "MTNM",
//   "TRRN", "ENTY", "MCOL", "RCOL", "ROOM", "XOPT", "ANIM", "HWP0", "KMAP",
//   "BNKS", "MBNK", "RBNK", and "MSCR") store
//   at most 256 chars (2,048 B) and 1,024 tiles in Text/ECM modes, or up to
//   4,096 chars (32,768 B) and 4,096 tiles in Bitmap CTM v8-v9 / VChar64 v6
//   files, and seek() past excess records so subsequent blocks remain
//   stream-aligned without buffer overflow.
// - Separate CTM header structs: loadCTM() peeks only the 4-byte "CTM" +
//   version prefix before reading CTMHeader4 (24 B), CTMHeader5 (20 B),
//   CTMHeader6 (10 B), CTMHeader7 (12 B), CTMHeader8 (14 B), or CTMHeader9
//   (19 B) separately, avoiding cross-struct pointer aliasing UB.

#include "stateimport.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QFile>
#include <QIODevice>
#include <QLatin1Char>
#include <QSize>
#include <QString>
#include <QtEndian>
#include <QtGlobal>

#include "core/animation.h"
#include "core/asmdialect.h"
#include "core/binaryio.h"
#include "core/entitylayer.h"
#include "core/fontkerning.h"
#include "core/hardwareprofile.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/result.h"
#include "core/terrainset.h"
#include "state.h"

namespace {

using ::vchar64::EnsureOpenReadOnly;
using ::vchar64::ReadExactBytes;

// CharPad CTM v6-v9 block markers use the 2-byte sequence $DA, ($B0 | block_index).
constexpr uint8_t kCtmBlockMagic = 0xDAU;
constexpr uint8_t kCtmBlockTagMask = 0xB0U;

// Discontinued CharPad 3.0 prototype version tag that shares the exact CTM v8
// 14-byte header and block layout.
constexpr uint8_t kCtm8PrototypeVersion = 82U;

// Returns true if a seekable `device` has at least `required_bytes` unread bytes
// remaining (always returns true for sequential devices whose size is unknown).
// Used before allocating multi-megabyte buffers from untrusted file headers.
[[nodiscard]] bool HasRemainingBytes(const QIODevice& device, uint64_t required_bytes) noexcept
{
    if (device.isSequential()) {
        return true;
    }
    const qint64 remaining = device.size() - device.pos();
    return remaining >= 0 && static_cast<uint64_t>(remaining) >= required_bytes;
}

// Parses a v6 "MNAM" chunk payload into `out_names` (sized to `map_count`).
// Returns false if the chunk payload is truncated or malformed.
[[nodiscard]] bool ParseMapNamesChunk(
    const QByteArray& payload,
    int map_count,
    std::vector<QString>* out_names)
{
    if (out_names == nullptr || payload.size() < 2) {
        return false;
    }
    const quint16 entry_count = qFromLittleEndian<quint16>(
        reinterpret_cast<const uchar*>(payload.constData()));
    qsizetype offset = 2;
    out_names->assign(static_cast<size_t>(std::max(0, map_count)), QString());

    for (quint16 map_index = 0U; map_index < entry_count; ++map_index) {
        if (offset + 2 > payload.size()) {
            return false;
        }
        const quint16 byte_length = qFromLittleEndian<quint16>(
            reinterpret_cast<const uchar*>(payload.constData() + offset));
        offset += 2;
        if (offset + static_cast<qsizetype>(byte_length) > payload.size()) {
            return false;
        }
        if (static_cast<int>(map_index) < map_count && byte_length > 0U) {
            (*out_names)[static_cast<size_t>(map_index)] = QString::fromUtf8(
                payload.constData() + offset,
                static_cast<qsizetype>(byte_length))
                                                               .trimmed()
                                                               .left(State::kMaxMapNameLength);
        }
        offset += static_cast<qsizetype>(byte_length);
    }
    if (offset != payload.size()) {
        return false;
    }
    return true;
}

constexpr uint8_t kKerningChunkVersion = 1U;
constexpr uint8_t kKerningFlagEnabled = 0x01U;
constexpr uint8_t kKerningFlagExportChecked = 0x02U;
constexpr uint8_t kKerningValidFlagsMask = kKerningFlagEnabled | kKerningFlagExportChecked;

// Holds staged kerning metrics and export settings decoded from a v6 "KERN" chunk.
struct ParsedKerningChunk {
    bool export_kerning_checked = false;
    uint16_t address_kerning = 0x5000U;
    uint16_t raw_glyph_count = 0U;
    vchar64::FontKerningTable table;
};

// Parses and validates a v6 "KERN" metadata chunk payload into `out_chunk`.
// Checks uint64_t byte bounds, version 1, flag/count consistency, tile index
// bounds, and UTF-32 code-point validity. Returns false on any malformed input.
[[nodiscard]] bool ParseFontKerningChunk(
    const QByteArray& payload,
    int max_tiles,
    int tile_pixel_width,
    ParsedKerningChunk* out_chunk)
{
    if (out_chunk == nullptr || max_tiles < 1 || payload.size() < 10) {
        return false;
    }

    const uchar* const bytes = reinterpret_cast<const uchar*>(payload.constData());
    const uint8_t chunk_version = bytes[0];
    const uint8_t flags = bytes[1];
    const uint8_t default_tracking_px = bytes[2];
    const uint16_t address_kerning = qFromLittleEndian<quint16>(bytes + 4);
    const uint16_t glyph_count = qFromLittleEndian<quint16>(bytes + 6);
    const uint16_t pair_count = qFromLittleEndian<quint16>(bytes + 8);

    if (chunk_version != kKerningChunkVersion
        || (flags & static_cast<uint8_t>(~kKerningValidFlagsMask)) != 0U) {
        return false;
    }

    const bool kerning_enabled = (flags & kKerningFlagEnabled) != 0U;
    const bool export_kerning_checked = (flags & kKerningFlagExportChecked) != 0U;

    if (!kerning_enabled && (glyph_count != 0U || pair_count != 0U)) {
        return false;
    }
    if (kerning_enabled && (glyph_count == 0U || static_cast<int>(glyph_count) > max_tiles)) {
        return false;
    }
    if (static_cast<int>(pair_count) > vchar64::FontKerningTable::kMaxPairs) {
        return false;
    }

    const uint64_t expected_bytes = 10ULL
        + static_cast<uint64_t>(glyph_count) * 8ULL
        + static_cast<uint64_t>(pair_count) * 6ULL;
    if (expected_bytes != static_cast<uint64_t>(payload.size())) {
        return false;
    }

    ParsedKerningChunk parsed;
    parsed.export_kerning_checked = export_kerning_checked;
    parsed.address_kerning = address_kerning;
    parsed.raw_glyph_count = glyph_count;
    parsed.table.enabled = kerning_enabled;
    parsed.table.defaultTrackingPx = static_cast<uint8_t>(
        std::min<int>(static_cast<int>(default_tracking_px), vchar64::FontKerningTable::kMaxTrackingPx));

    if (kerning_enabled) {
        parsed.table.glyphs.reserve(static_cast<size_t>(glyph_count));
        size_t offset = 10U;
        for (uint16_t glyph_index = 0U; glyph_index < glyph_count; ++glyph_index) {
            const int16_t left_margin = static_cast<int16_t>(
                qFromLittleEndian<quint16>(bytes + offset));
            const uint16_t advance_width = qFromLittleEndian<quint16>(bytes + offset + 2U);
            const uint32_t raw_code_point = qFromLittleEndian<quint32>(bytes + offset + 4U);
            const char32_t sanitized_code_point = (raw_code_point <= 0x10FFFFU
                                                      && (raw_code_point < 0xD800U || raw_code_point > 0xDFFFU))
                ? static_cast<char32_t>(raw_code_point)
                : char32_t { 0U };
            parsed.table.glyphs.push_back(vchar64::GlyphSpacingMetric {
                left_margin,
                advance_width,
                sanitized_code_point });
            offset += 8U;
        }

        parsed.table.pairs.reserve(static_cast<size_t>(pair_count));
        for (uint16_t pair_index = 0U; pair_index < pair_count; ++pair_index) {
            const uint16_t left_tile = qFromLittleEndian<quint16>(bytes + offset);
            const uint16_t right_tile = qFromLittleEndian<quint16>(bytes + offset + 2U);
            const int16_t delta_px = static_cast<int16_t>(
                qFromLittleEndian<quint16>(bytes + offset + 4U));
            if (left_tile >= glyph_count || right_tile >= glyph_count) {
                return false;
            }
            parsed.table.pairs.push_back(vchar64::KerningPair {
                left_tile,
                right_tile,
                delta_px });
            offset += 6U;
        }

        parsed.table.normalize(static_cast<int>(glyph_count), tile_pixel_width);
    }

    *out_chunk = std::move(parsed);
    return true;
}

// Holds staged per-character Color RAM and optional Screen RAM colors decoded
// from a v6 "CHCL" metadata chunk.
struct ParsedCharColorsChunk {
    State::CharColorsBuffer char_colors;
    bool has_screen_colors = false;
    State::CharScreenColorsBuffer char_screen_colors;
};

// Parses and validates a v6 "CHCL" metadata chunk payload into `out_chunk`.
// Format: uint16 LE count (1..effective_chars), count * (color & 0x0F),
// uint8 has_screen_colors (0|1), optional count * screen_color.
// Returns false on truncated or malformed payloads.
[[nodiscard]] bool ParseCharColorsChunk(
    const QByteArray& payload,
    int effective_chars,
    ParsedCharColorsChunk* out_chunk)
{
    if (out_chunk == nullptr || effective_chars < 1 || payload.size() < 3) {
        return false;
    }

    const uchar* const bytes = reinterpret_cast<const uchar*>(payload.constData());
    const uint16_t count = qFromLittleEndian<quint16>(bytes);
    if (count == 0U || static_cast<int>(count) > effective_chars) {
        return false;
    }

    const uint64_t flag_offset = 2ULL + static_cast<uint64_t>(count);
    if (flag_offset + 1ULL > static_cast<uint64_t>(payload.size())) {
        return false;
    }

    const uint8_t has_screen_colors = bytes[static_cast<size_t>(flag_offset)];
    if (has_screen_colors > 1U) {
        return false;
    }

    const uint64_t expected_bytes = flag_offset
        + 1ULL
        + (has_screen_colors == 1U ? static_cast<uint64_t>(count) : 0ULL);
    if (expected_bytes != static_cast<uint64_t>(payload.size())) {
        return false;
    }

    ParsedCharColorsChunk parsed;
    parsed.char_colors = State::makeDefaultCharColorsBuffer(effective_chars);
    for (size_t i = 0U; i < static_cast<size_t>(count); ++i) {
        parsed.char_colors[i] = static_cast<uint8_t>(bytes[2U + i] & 0x0FU);
    }

    parsed.has_screen_colors = (has_screen_colors == 1U);
    if (parsed.has_screen_colors) {
        parsed.char_screen_colors = State::makeDefaultCharScreenColorsBuffer(effective_chars);
        const size_t screen_offset = static_cast<size_t>(flag_offset + 1ULL);
        for (size_t i = 0U; i < static_cast<size_t>(count); ++i) {
            parsed.char_screen_colors[i] = bytes[screen_offset + i];
        }
    }

    *out_chunk = std::move(parsed);
    return true;
}

// Holds staged 4-bit character materials and export settings decoded from a
// v6 "CHMT" metadata chunk.
struct ParsedCharMaterialsChunk {
    bool export_enabled = false;
    uint16_t address_materials = 0x5400U;
    std::vector<uint8_t> materials;
};

// Parses and validates a v6 "CHMT" metadata chunk payload into `out_chunk`.
// Format: uint8 export_enabled (0|1), uint16 LE address_materials,
// uint16 LE count (0..effective_chars), count * (material & 0x0F).
// Returns false on truncated or malformed payloads.
[[nodiscard]] bool ParseCharMaterialsChunk(
    const QByteArray& payload,
    int effective_chars,
    ParsedCharMaterialsChunk* out_chunk)
{
    if (out_chunk == nullptr || effective_chars < 1 || payload.size() < 5) {
        return false;
    }

    const uchar* const bytes = reinterpret_cast<const uchar*>(payload.constData());
    const uint8_t export_enabled = bytes[0];
    if (export_enabled > 1U) {
        return false;
    }

    const uint16_t address_materials = qFromLittleEndian<quint16>(bytes + 1);
    const uint16_t count = qFromLittleEndian<quint16>(bytes + 3);
    if (static_cast<int>(count) > effective_chars) {
        return false;
    }

    const uint64_t expected_bytes = 5ULL + static_cast<uint64_t>(count);
    if (expected_bytes != static_cast<uint64_t>(payload.size())) {
        return false;
    }

    ParsedCharMaterialsChunk parsed;
    parsed.export_enabled = (export_enabled == 1U);
    parsed.address_materials = address_materials;
    if (count > 0U) {
        bool any_non_zero = false;
        parsed.materials.resize(static_cast<size_t>(count), 0U);
        for (size_t char_index = 0U; char_index < static_cast<size_t>(count); ++char_index) {
            const uint8_t material = static_cast<uint8_t>(bytes[5U + char_index] & State::kMaxCharMaterial);
            parsed.materials[char_index] = material;
            if (material != 0U) {
                any_non_zero = true;
            }
        }
        if (!any_non_zero) {
            parsed.materials.clear();
        }
    }

    *out_chunk = std::move(parsed);
    return true;
}

// Holds staged 8-bit tile tags and export settings decoded from a v6 "TLTG"
// metadata chunk.
struct ParsedTileTagsChunk {
    bool export_enabled = false;
    uint16_t address_tile_tags = 0x5800U;
    std::vector<uint8_t> tags;
};

// Parses and validates a v6 "TLTG" metadata chunk payload into `out_chunk`.
// Format: uint8 export_enabled (0|1), uint16 LE address_tile_tags,
// uint16 LE count (0..num_tiles), count * tile_tag.
// Returns false on truncated or malformed payloads.
[[nodiscard]] bool ParseTileTagsChunk(
    const QByteArray& payload,
    int num_tiles,
    ParsedTileTagsChunk* out_chunk)
{
    if (out_chunk == nullptr || num_tiles < 1 || payload.size() < 5) {
        return false;
    }

    const uchar* const bytes = reinterpret_cast<const uchar*>(payload.constData());
    const uint8_t export_enabled = bytes[0];
    if (export_enabled > 1U) {
        return false;
    }

    const uint16_t address_tile_tags = qFromLittleEndian<quint16>(bytes + 1);
    const uint16_t count = qFromLittleEndian<quint16>(bytes + 3);
    if (static_cast<int>(count) > num_tiles) {
        return false;
    }

    const uint64_t expected_bytes = 5ULL + static_cast<uint64_t>(count);
    if (expected_bytes != static_cast<uint64_t>(payload.size())) {
        return false;
    }

    ParsedTileTagsChunk parsed;
    parsed.export_enabled = (export_enabled == 1U);
    parsed.address_tile_tags = address_tile_tags;
    if (count > 0U) {
        bool any_non_zero = false;
        parsed.tags.resize(static_cast<size_t>(count), 0U);
        for (size_t tile_index = 0U; tile_index < static_cast<size_t>(count); ++tile_index) {
            parsed.tags[tile_index] = bytes[5U + tile_index];
            if (parsed.tags[tile_index] != 0U) {
                any_non_zero = true;
            }
        }
        if (!any_non_zero) {
            parsed.tags.clear();
        }
    }

    *out_chunk = std::move(parsed);
    return true;
}

// Parses and validates a v6 "TLNM" metadata chunk payload into `out_names`.
// Format: uint16 LE count (<= num_tiles), count * (uint16 LE byte_length +
// bytes). Enforces exact byte-length matching and sanitizes each name to
// <= 32 ASCII characters. Returns false on truncated or malformed payloads.
[[nodiscard]] bool ParseTileNamesChunk(
    const QByteArray& payload,
    int num_tiles,
    std::vector<QString>* out_names)
{
    if (out_names == nullptr || num_tiles < 1 || payload.size() < 2) {
        return false;
    }

    const quint16 entry_count = qFromLittleEndian<quint16>(
        reinterpret_cast<const uchar*>(payload.constData()));
    if (static_cast<int>(entry_count) > num_tiles) {
        return false;
    }

    qsizetype offset = 2;
    std::vector<QString> parsed(static_cast<size_t>(num_tiles));
    for (quint16 tile_index = 0U; tile_index < entry_count; ++tile_index) {
        if (offset + 2 > payload.size()) {
            return false;
        }
        const quint16 byte_length = qFromLittleEndian<quint16>(
            reinterpret_cast<const uchar*>(payload.constData() + offset));
        offset += 2;
        if (offset + static_cast<qsizetype>(byte_length) > payload.size()) {
            return false;
        }
        if (byte_length > 0U) {
            parsed[static_cast<size_t>(tile_index)] = State::sanitizeTileName(
                QString::fromUtf8(
                    payload.constData() + offset,
                    static_cast<qsizetype>(byte_length)));
        }
        offset += static_cast<qsizetype>(byte_length);
    }

    if (offset != payload.size()) {
        return false;
    }

    *out_names = std::move(parsed);
    return true;
}

// CharPad CTM v6-v9 display mode values (v6 supports Text_HR/Text_MC via
// FLAGS.MCMODE; v7 adds Text_EC; v8 and v9 add Bitmap_HR and Bitmap_MC).
enum class CtmBlockDisplayMode : uint8_t {
    kTextHr = 0U,
    kTextMc = 1U,
    kTextEc = 2U,
    kBitmapHr = 3U,
    kBitmapMc = 4U,
};

// Normalized header fields shared across block-framed CharPad CTM v6, v7, v8,
// and v9 files.
struct ParsedCtmBlockHeader {
    uint8_t format_version = 9U;
    qint64 header_size = 0;
    CtmBlockDisplayMode display_mode = CtmBlockDisplayMode::kTextHr;
    uint8_t color_method = 0U;
    bool has_tile_system = false;
    bool has_combined_char_attribs = false;
    std::array<uint8_t, 4> bg_colors { 0U, 0U, 0U, 6U };
    std::array<uint8_t, 3> proj_colors { 1U, 0U, 0U };
    bool has_flexi_grid = false;
    uint16_t flexi_grid_width = 0U;
    uint16_t flexi_grid_height = 0U;
    uint8_t flexi_grid_config = 0U;
};

// Opens `filename` read-only and invokes `parser(file)`, returning
// FileOpenFailed if the file cannot be opened.
template <typename ResultT, typename ParserFn>
vchar64::Result<ResultT> OpenAndParseFile(const QString& filename, ParserFn&& parser)
{
    QFile file(filename);
    if (!file.open(QIODevice::ReadOnly)) {
        return vchar64::Result<ResultT>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open '%1': %2").arg(filename, file.errorString()));
    }
    return std::forward<ParserFn>(parser)(file);
}

// Advances `device` by `byte_count` bytes with overflow and EOF bounds
// validation, returning false on invalid count or seek failure.
[[nodiscard]] bool SkipExactBytes(QIODevice& device, qint64 byte_count)
{
    if (byte_count < 0) {
        return false;
    }
    if (byte_count == 0) {
        return true;
    }
    const qint64 target_position = device.pos() + byte_count;
    if (target_position < device.pos() || target_position > device.size()) {
        return false;
    }
    return device.seek(target_position);
}

// Reads up to `max_chars` 8-byte glyphs into `out_charset` and seeks past any
// excess characters (> `max_chars`), recording a non-fatal warning on truncation.
// When `preserve_exact_count` is false (Text/ECM), `out_charset` is always
// allocated to `max_chars * 8` bytes (2,048 B); when true (Bitmap), it is sized
// to `max(1, min(num_chars_in_file, max_chars)) * 8` bytes. Returns false on
// invalid bounds or read/seek failure.
[[nodiscard]] bool ReadClampedCharset(
    QIODevice& device,
    int num_chars_in_file,
    State::CharsetBuffer& out_charset,
    vchar64::ImportReport& report,
    qint64& total_bytes_consumed,
    int max_chars = State::CHAR_BUFFER_SIZE / 8,
    bool preserve_exact_count = false)
{
    if (num_chars_in_file < 0 || max_chars < 1 || max_chars > State::kMaxBitmapChars) {
        return false;
    }

    const int chars_stored = std::min(num_chars_in_file, max_chars);
    const int buffer_chars = preserve_exact_count ? std::max(1, chars_stored) : max_chars;
    out_charset = State::makeDefaultCharsetBuffer(buffer_chars);
    const qint64 bytes_to_read = static_cast<qint64>(chars_stored) * 8LL;
    if (!ReadExactBytes(device, out_charset.data(), bytes_to_read)) {
        return false;
    }
    total_bytes_consumed += bytes_to_read;

    if (num_chars_in_file > chars_stored) {
        const qint64 excess_bytes = static_cast<qint64>(num_chars_in_file - chars_stored) * 8LL;
        if (!SkipExactBytes(device, excess_bytes)) {
            return false;
        }
        total_bytes_consumed += excess_bytes;
        report.warnings.append(
            QStringLiteral("Charset clamped from %1 characters to %2 characters.")
                .arg(num_chars_in_file)
                .arg(max_chars));
    }

    return true;
}

// Reads up to `max_stored` 4-bit Color RAM nibbles into `out_colors` and seeks
// past any excess entries, recording a non-fatal warning on truncation.
// Returns false on invalid bounds or read/seek failure.
[[nodiscard]] bool ReadClampedTileColors(
    QIODevice& device,
    int count_in_file,
    State::TileColorsBuffer& out_colors,
    vchar64::ImportReport& report,
    const QString& label,
    qint64& total_bytes_consumed,
    int max_stored = State::kLegacyTileColorsCount)
{
    if (count_in_file < 0 || max_stored < 0
        || static_cast<size_t>(max_stored) > out_colors.size()) {
        return false;
    }

    const int stored = std::min(count_in_file, max_stored);
    const size_t stored_count = static_cast<size_t>(stored);
    std::vector<uint8_t> raw_attributes(stored_count, 0U);
    if (!ReadExactBytes(device, raw_attributes.data(), static_cast<qint64>(stored))) {
        return false;
    }
    total_bytes_consumed += static_cast<qint64>(stored);

    for (size_t i = 0U; i < stored_count; ++i) {
        out_colors[i] = static_cast<uint8_t>(raw_attributes[i] & 0x0FU);
    }

    if (count_in_file > stored) {
        const qint64 excess = static_cast<qint64>(count_in_file - stored);
        if (!SkipExactBytes(device, excess)) {
            return false;
        }
        total_bytes_consumed += excess;
        report.warnings.append(
            QStringLiteral("Clamped %1 block from %2 entries to %3 entries.")
                .arg(label)
                .arg(count_in_file)
                .arg(stored));
    }

    return true;
}

// Reads up to `max_stored` CTM v8/v9 Bitmap color tuples (`stride == 2` for
// `Bitmap_HR`: `[VmxLo, VmxHi]`; `stride == 3` for `Bitmap_MC`:
// `[CmxLo, VmxLo, VmxHi]`) into `out_colors` (`CmxLo`) and `out_screen_colors`
// (`(VmxHi << 4) | VmxLo`), seeking past any excess entries with a warning in
// `out_report` and adding consumed bytes to `out_bytes_consumed`.
// Returns false on invalid bounds, truncated input, or seek failure.
[[nodiscard]] bool ReadClampedCtmBitmapColors(
    QIODevice& device,
    int count_in_file,
    int stride,
    int max_stored,
    const QString& label,
    State::TileColorsBuffer& out_colors,
    State::TileScreenColorsBuffer& out_screen_colors,
    vchar64::ImportReport& out_report,
    qint64& out_bytes_consumed)
{
    if (count_in_file < 0 || (stride != 2 && stride != 3) || max_stored < 0
        || static_cast<size_t>(max_stored) > out_colors.size()
        || static_cast<size_t>(max_stored) > out_screen_colors.size()) {
        return false;
    }

    const uint64_t total_required_bytes = static_cast<uint64_t>(count_in_file)
        * static_cast<uint64_t>(stride);
    if (!HasRemainingBytes(device, total_required_bytes)) {
        return false;
    }

    const int stored = std::min(count_in_file, max_stored);
    const size_t stored_count = static_cast<size_t>(stored);
    const size_t stored_bytes = stored_count * static_cast<size_t>(stride);
    std::vector<uint8_t> raw_attributes(stored_bytes, 0U);
    if (!ReadExactBytes(device, raw_attributes.data(), static_cast<qint64>(stored_bytes))) {
        return false;
    }
    out_bytes_consumed += static_cast<qint64>(stored_bytes);

    for (size_t entry_index = 0U; entry_index < stored_count; ++entry_index) {
        const size_t entry_offset = entry_index * static_cast<size_t>(stride);
        if (stride == 2) {
            const uint8_t vmx_lo = static_cast<uint8_t>(raw_attributes[entry_offset] & 0x0FU);
            const uint8_t vmx_hi = static_cast<uint8_t>(raw_attributes[entry_offset + 1U] & 0x0FU);
            out_screen_colors[entry_index] = static_cast<uint8_t>((vmx_hi << 4U) | vmx_lo);
        } else {
            const uint8_t cmx_lo = static_cast<uint8_t>(raw_attributes[entry_offset] & 0x0FU);
            const uint8_t vmx_lo = static_cast<uint8_t>(raw_attributes[entry_offset + 1U] & 0x0FU);
            const uint8_t vmx_hi = static_cast<uint8_t>(raw_attributes[entry_offset + 2U] & 0x0FU);
            out_colors[entry_index] = cmx_lo;
            out_screen_colors[entry_index] = static_cast<uint8_t>((vmx_hi << 4U) | vmx_lo);
        }
    }

    if (count_in_file > stored) {
        const qint64 excess_bytes = static_cast<qint64>(count_in_file - stored)
            * static_cast<qint64>(stride);
        if (!SkipExactBytes(device, excess_bytes)) {
            return false;
        }
        out_bytes_consumed += excess_bytes;
        out_report.warnings.append(
            QStringLiteral("Clamped %1 block from %2 entries to %3 entries.")
                .arg(label)
                .arg(count_in_file)
                .arg(stored));
    }

    return true;
}

// Reads and validates the next sequential 2-byte CTM v6-v9 block marker
// ($DA, $B0 | next_block_index), advancing next_block_index and bytes_consumed
// on success. Returns FileReadFailed on a short read or InvalidMagic if the
// marker bytes do not match or next_block_index exceeds the 4-bit tag limit.
[[nodiscard]] vchar64::Result<void> ReadCtmBlockMarker(
    QIODevice& device,
    uint8_t format_version,
    uint8_t& next_block_index,
    qint64& bytes_consumed)
{
    if (next_block_index > 0x0FU) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidMagic,
            QStringLiteral("CTM v%1 block index %2 exceeds 4-bit tag limit")
                .arg(format_version)
                .arg(next_block_index));
    }

    std::array<uint8_t, 2> marker { };
    if (!ReadExactBytes(device, marker.data(), static_cast<qint64>(marker.size()))) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v%1 block marker at block %2")
                .arg(format_version)
                .arg(next_block_index));
    }

    const uint8_t expected_tag = static_cast<uint8_t>(kCtmBlockTagMask | next_block_index);
    if (marker[0] != kCtmBlockMagic || marker[1] != expected_tag) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidMagic,
            QStringLiteral("Unexpected CTM v%1 block marker 0x%2 0x%3 (expected 0xDA 0x%4)")
                .arg(format_version)
                .arg(marker[0], 2, 16, QLatin1Char('0'))
                .arg(marker[1], 2, 16, QLatin1Char('0'))
                .arg(expected_tag, 2, 16, QLatin1Char('0')));
    }

    ++next_block_index;
    bytes_consumed += static_cast<qint64>(marker.size());
    return vchar64::Result<void>::ok();
}

// Scans and skips `num_tiles` NUL-terminated ASCII tile names using a fixed
// stack buffer, rewinding any overshoot bytes past the final terminator.
// Returns true and adds the exact consumed byte count to `bytes_consumed` on
// success, or false on sequential devices or premature EOF.
[[nodiscard]] bool SkipCtmTileNames(
    QIODevice& device,
    int num_tiles,
    qint64& bytes_consumed)
{
    if (num_tiles < 0 || device.isSequential()) {
        return false;
    }
    if (num_tiles == 0) {
        return true;
    }

    std::array<char, 4096> scan_buffer { };
    int terminators_found = 0;

    while (terminators_found < num_tiles) {
        const qint64 chunk_start_offset = device.pos();
        const qint64 bytes_read = device.read(
            scan_buffer.data(),
            static_cast<qint64>(scan_buffer.size()));
        if (bytes_read <= 0) {
            return false;
        }

        for (qint64 offset = 0; offset < bytes_read; ++offset) {
            if (scan_buffer[static_cast<size_t>(offset)] == '\0') {
                ++terminators_found;
                if (terminators_found == num_tiles) {
                    const qint64 consumed_in_chunk = offset + 1LL;
                    if (!device.seek(chunk_start_offset + consumed_in_chunk)) {
                        return false;
                    }
                    bytes_consumed += consumed_in_chunk;
                    return true;
                }
            }
        }
        bytes_consumed += bytes_read;
    }

    return true;
}

// Reads up to `max_stored` CTM v4-v7 char_attribs bytes, optionally storing
// the low nybble (`& 0x0F`) into `*out_colors` and extracting the high nybble
// (`(byte >> 4) & 0x0F`) into `*out_materials` (lazy-empty if all zero).
// Skips any excess bytes beyond `max_stored` to preserve stream alignment,
// appending any truncation warning to `out_report` and adding consumed bytes
// to `out_bytes_consumed`. Returns false on invalid bounds or read/seek
// failure.
[[nodiscard]] bool ReadClampedCtmCharAttribs(
    QIODevice& device,
    int count_in_file,
    int max_stored,
    const QString& label,
    State::TileColorsBuffer* out_colors,
    std::vector<uint8_t>* out_materials,
    vchar64::ImportReport& out_report,
    qint64& out_bytes_consumed)
{
    if (count_in_file < 0 || max_stored < 0
        || (out_colors != nullptr && static_cast<size_t>(max_stored) > out_colors->size())) {
        return false;
    }

    const int stored = std::min(count_in_file, max_stored);
    const size_t stored_count = static_cast<size_t>(stored);
    std::vector<uint8_t> raw_attributes(stored_count, 0U);
    if (!ReadExactBytes(device, raw_attributes.data(), static_cast<qint64>(stored))) {
        return false;
    }
    out_bytes_consumed += static_cast<qint64>(stored);

    if (out_colors != nullptr) {
        for (size_t i = 0U; i < stored_count; ++i) {
            (*out_colors)[i] = static_cast<uint8_t>(raw_attributes[i] & 0x0FU);
        }
    }

    if (out_materials != nullptr) {
        bool any_non_zero = false;
        std::vector<uint8_t> materials(stored_count, 0U);
        for (size_t char_index = 0U; char_index < stored_count; ++char_index) {
            const uint8_t material = static_cast<uint8_t>(
                (raw_attributes[char_index] >> 4U) & State::kMaxCharMaterial);
            materials[char_index] = material;
            if (material != 0U) {
                any_non_zero = true;
            }
        }
        if (any_non_zero) {
            *out_materials = std::move(materials);
        } else {
            out_materials->clear();
        }
    }

    if (count_in_file > stored) {
        const qint64 excess = static_cast<qint64>(count_in_file - stored);
        if (!SkipExactBytes(device, excess)) {
            return false;
        }
        out_bytes_consumed += excess;
        if (out_colors != nullptr) {
            out_report.warnings.append(
                QStringLiteral("Clamped %1 block from %2 entries to %3 entries.")
                    .arg(label)
                    .arg(count_in_file)
                    .arg(stored));
        }
    }

    return true;
}

// Reads up to `max_stored` bytes from a CTM v6-v9 single-byte metadata block
// (`CHARMATRS` with `byte_mask = 0x0F`, or `TILETAGS` with `byte_mask = 0xFF`),
// skipping any excess entries. Leaves `out_values` empty when all read entries
// are zero. Returns false on invalid bounds or read/seek failure.
[[nodiscard]] bool ReadClampedCtmByteMetadata(
    QIODevice& device,
    int count_in_file,
    int max_stored,
    uint8_t byte_mask,
    std::vector<uint8_t>& out_values,
    qint64& total_bytes_consumed)
{
    if (count_in_file < 0 || max_stored < 0) {
        return false;
    }

    const int stored = std::min(count_in_file, max_stored);
    const size_t stored_count = static_cast<size_t>(stored);
    std::vector<uint8_t> raw_bytes(stored_count, 0U);
    if (!ReadExactBytes(device, raw_bytes.data(), static_cast<qint64>(stored))) {
        return false;
    }
    total_bytes_consumed += static_cast<qint64>(stored);

    bool any_non_zero = false;
    for (size_t entry_index = 0U; entry_index < stored_count; ++entry_index) {
        raw_bytes[entry_index] = static_cast<uint8_t>(raw_bytes[entry_index] & byte_mask);
        if (raw_bytes[entry_index] != 0U) {
            any_non_zero = true;
        }
    }
    if (any_non_zero) {
        out_values = std::move(raw_bytes);
    } else {
        out_values.clear();
    }

    if (count_in_file > stored) {
        const qint64 excess = static_cast<qint64>(count_in_file - stored);
        if (!SkipExactBytes(device, excess)) {
            return false;
        }
        total_bytes_consumed += excess;
    }

    return true;
}

// Reads `effective_tiles` NUL-terminated ASCII tile names using a bounded 4 KiB
// stack buffer, sanitizing each to <= 32 printable ASCII chars, and skips any
// excess `num_tiles - effective_tiles` names via SkipCtmTileNames(). Leaves
// `out_names` empty when all stored tile names are empty. Returns false on
// invalid bounds, sequential devices, or premature EOF.
[[nodiscard]] bool ReadCtmTileNames(
    QIODevice& device,
    int num_tiles,
    int effective_tiles,
    std::vector<QString>& out_names,
    qint64& bytes_consumed)
{
    if (num_tiles < 0 || effective_tiles < 0 || effective_tiles > num_tiles || device.isSequential()) {
        return false;
    }
    out_names.clear();
    if (num_tiles == 0) {
        return true;
    }

    constexpr size_t kMaxRawNameBytes = 256U;
    std::array<char, 4096> scan_buffer { };
    std::vector<QString> staged(static_cast<size_t>(effective_tiles));
    QByteArray current_raw;
    current_raw.reserve(64);
    int names_read = 0;
    bool any_non_empty = false;

    while (names_read < effective_tiles) {
        const qint64 chunk_start_offset = device.pos();
        const qint64 bytes_read = device.read(
            scan_buffer.data(),
            static_cast<qint64>(scan_buffer.size()));
        if (bytes_read <= 0) {
            return false;
        }

        for (qint64 offset = 0; offset < bytes_read; ++offset) {
            const char byte = scan_buffer[static_cast<size_t>(offset)];
            if (byte == '\0') {
                const QString sanitized = State::sanitizeTileName(QString::fromLatin1(current_raw));
                if (!sanitized.isEmpty()) {
                    any_non_empty = true;
                }
                staged[static_cast<size_t>(names_read)] = sanitized;
                current_raw.clear();
                ++names_read;
                if (names_read == effective_tiles) {
                    const qint64 consumed_in_chunk = offset + 1LL;
                    if (!device.seek(chunk_start_offset + consumed_in_chunk)) {
                        return false;
                    }
                    bytes_consumed += consumed_in_chunk;
                    break;
                }
            } else if (static_cast<size_t>(current_raw.size()) < kMaxRawNameBytes) {
                current_raw.append(byte);
            }
        }
        if (names_read < effective_tiles) {
            bytes_consumed += bytes_read;
        }
    }

    if (num_tiles > effective_tiles
        && !SkipCtmTileNames(device, num_tiles - effective_tiles, bytes_consumed)) {
        return false;
    }

    if (any_non_empty) {
        out_names = std::move(staged);
    }
    return true;
}

// Parses and validates a v6 "MCOL" per-map $D021-$D024 color override chunk
// payload into `out_overrides` (sized to `map_count`). Returns false if the
// version, count, flag byte, or total payload length is invalid.
[[nodiscard]] bool ParseMapColorOverridesChunk(
    const QByteArray& payload,
    size_t map_count,
    std::vector<State::MapColorOverride>* out_overrides)
{
    if (out_overrides == nullptr || payload.size() < 3) {
        return false;
    }
    const uchar* const data = reinterpret_cast<const uchar*>(payload.constData());
    if (data[0] != 1U) {
        return false;
    }
    const quint16 count = qFromLittleEndian<quint16>(data + 1);
    const qsizetype expected_size = 3 + static_cast<qsizetype>(count) * 6;
    if (count > State::kMaxMaps || payload.size() != expected_size) {
        return false;
    }

    std::vector<State::MapColorOverride> parsed(map_count);
    for (quint16 map_index = 0U; map_index < count; ++map_index) {
        const qsizetype base = 3 + static_cast<qsizetype>(map_index) * 6;
        if (data[base] > 1U) {
            return false;
        }
        if (static_cast<size_t>(map_index) < parsed.size()) {
            State::MapColorOverride color_override;
            color_override.enabled = (data[base] == 1U);
            for (int pen = 0; pen < State::PEN_MAX; ++pen) {
                color_override.penColors[static_cast<size_t>(pen)] = static_cast<uint8_t>(data[base + 1 + pen] & 0x0FU);
            }
            parsed[static_cast<size_t>(map_index)] = color_override;
        }
    }
    *out_overrides = std::move(parsed);
    return true;
}

// Parses and validates a v6 "RCOL" sparse per-room VIC-II color overrides chunk
// payload into `out_overrides` (sized to `map_count`). Returns false if the
// version, record count, map_index, flag byte, or total byte length is invalid.
[[nodiscard]] bool ParseRoomColorOverridesChunk(
    const QByteArray& payload,
    size_t map_count,
    std::vector<State::RoomColorMap>* out_overrides)
{
    if (out_overrides == nullptr || payload.size() < 5) {
        return false;
    }
    const uchar* const data = reinterpret_cast<const uchar*>(payload.constData());
    if (data[0] != 1U) {
        return false;
    }
    const quint32 count = qFromLittleEndian<quint32>(data + 1);
    const uint64_t expected_size = 5ULL + static_cast<uint64_t>(count) * 10ULL;
    if (expected_size != static_cast<uint64_t>(payload.size())) {
        return false;
    }

    std::vector<State::RoomColorMap> parsed(map_count);
    for (quint32 record_index = 0U; record_index < count; ++record_index) {
        const qsizetype base = 5 + static_cast<qsizetype>(record_index) * 10;
        const quint16 map_index = qFromLittleEndian<quint16>(data + base);
        const quint16 room_index = qFromLittleEndian<quint16>(data + base + 2);
        const uint8_t enabled = data[base + 4];
        if (static_cast<size_t>(map_index) >= map_count || enabled > 1U) {
            return false;
        }
        if (enabled == 1U) {
            State::RoomColorOverride room_override;
            room_override.enabled = true;
            for (int pen = 0; pen < State::PEN_MAX; ++pen) {
                room_override.penColors[static_cast<size_t>(pen)] = static_cast<uint8_t>(data[base + 5 + pen] & 0x0FU);
            }
            parsed[static_cast<size_t>(map_index)][static_cast<int>(room_index)] = room_override;
        } else {
            parsed[static_cast<size_t>(map_index)].erase(static_cast<int>(room_index));
        }
    }
    *out_overrides = std::move(parsed);
    return true;
}

// Parses and validates a v6 "BNKS" (version 2) multi-bank Charset/Tileset chunk
// payload. Bank 0's binary buffers come from the primary file body; "BNKS" v2
// provides all bank display names (0..bank_count-1) plus complete per-bank
// mode, color-mode, tile-geometry, and asset buffers for banks 1..N-1. Enforces
// 16-bit Arbitrary tile_table width whenever char_count > 256 and decodes
// optional metadata sections in wire order 0x01, 0x10, 0x02, 0x04, 0x08.
[[nodiscard]] bool ParseCharsetBanksChunk(
    const QByteArray& payload,
    std::vector<State::CharsetBank>* out_banks)
{
    if (out_banks == nullptr || payload.size() < 2) {
        return false;
    }
    const uchar* const data = reinterpret_cast<const uchar*>(payload.constData());
    const size_t total_size = static_cast<size_t>(payload.size());
    size_t offset = 0U;

    const auto read_u8 = [&](uint8_t* value) -> bool {
        if (total_size - offset < 1U) {
            return false;
        }
        *value = data[offset++];
        return true;
    };
    const auto read_u16 = [&](uint16_t* value) -> bool {
        if (total_size - offset < 2U) {
            return false;
        }
        *value = qFromLittleEndian<quint16>(data + offset);
        offset += 2U;
        return true;
    };

    uint8_t version = 0U;
    uint8_t bank_count = 0U;
    if (!read_u8(&version) || version != 2U
        || !read_u8(&bank_count)
        || bank_count < 1U
        || bank_count > static_cast<uint8_t>(State::kMaxCharsetBanks)) {
        return false;
    }

    std::vector<State::CharsetBank> parsed(static_cast<size_t>(bank_count));
    for (size_t bank_index = 0U; bank_index < static_cast<size_t>(bank_count); ++bank_index) {
        uint16_t name_bytes = 0U;
        if (!read_u16(&name_bytes)
            || name_bytes > 256U
            || total_size - offset < static_cast<size_t>(name_bytes)) {
            return false;
        }
        if (name_bytes > 0U) {
            parsed[bank_index].name = QString::fromUtf8(
                payload.constData() + static_cast<qsizetype>(offset),
                static_cast<qsizetype>(name_bytes))
                                          .trimmed()
                                          .left(State::kMaxBankNameLength);
            offset += static_cast<size_t>(name_bytes);
        }
    }

    for (size_t bank_index = 1U; bank_index < static_cast<size_t>(bank_count); ++bank_index) {
        State::CharsetBank& bank = parsed[bank_index];
        uint8_t raw_mode = 0U;
        uint8_t raw_fg_mode = 0U;
        uint8_t raw_tile_width = 0U;
        uint8_t raw_tile_height = 0U;
        uint8_t raw_interleaved = 0U;
        uint8_t raw_layout_mode = 0U;
        if (!read_u8(&raw_mode)
            || raw_mode > static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR)
            || !read_u8(&raw_fg_mode)
            || raw_fg_mode > static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR_DEF)
            || !read_u8(&raw_tile_width)
            || !read_u8(&raw_tile_height)
            || !read_u8(&raw_interleaved)
            || !read_u8(&raw_layout_mode)
            || raw_layout_mode > static_cast<uint8_t>(State::TILE_LAYOUT_FORMULA_SHEET)) {
            return false;
        }

        const State::CharacterMode bank_mode = static_cast<State::CharacterMode>(raw_mode);
        const bool bank_is_bitmap = State::isBitmapMode(bank_mode);
        const State::ForegroundColorMode bank_fg_mode = static_cast<State::ForegroundColorMode>(raw_fg_mode);
        const State::TileLayoutMode bank_layout_mode = static_cast<State::TileLayoutMode>(raw_layout_mode);
        const int tile_width = static_cast<int>(raw_tile_width);
        const int tile_height = static_cast<int>(raw_tile_height);
        const int interleaved = static_cast<int>(raw_interleaved);
        if (tile_width < 1 || tile_width > State::MAX_TILE_WIDTH
            || tile_height < 1 || tile_height > State::MAX_TILE_HEIGHT
            || (tile_width * tile_height) > State::kMaxTileArea
            || interleaved < 1 || interleaved > State::kMaxInterleaved) {
            return false;
        }
        if (bank_layout_mode == State::TILE_LAYOUT_FORMULA_SHEET) {
            if (bank_is_bitmap || interleaved < tile_width) {
                return false;
            }
        } else if (bank_layout_mode == State::TILE_LAYOUT_ARBITRARY && interleaved != 1) {
            return false;
        }

        const int bank_max_chars = State::maxChars(bank_mode);
        uint16_t char_count = 0U;
        if (!read_u16(&char_count)
            || char_count < 1U
            || static_cast<int>(char_count) > bank_max_chars) {
            return false;
        }
        const size_t charset_bytes = static_cast<size_t>(char_count) * 8U;
        if (total_size - offset < charset_bytes) {
            return false;
        }
        const int effective_bank_chars = bank_is_bitmap ? static_cast<int>(char_count) : 256;
        bank.charset.assign(static_cast<size_t>(effective_bank_chars) * 8U, uint8_t { 0U });
        std::copy_n(data + offset, charset_bytes, bank.charset.data());
        offset += charset_bytes;

        const int bank_max_tiles = State::maxAllowedTiles(bank_mode);
        uint16_t tile_count = 0U;
        uint16_t colors_count = 0U;
        if (!read_u16(&tile_count)
            || tile_count < 1U
            || static_cast<int>(tile_count) > bank_max_tiles
            || !read_u16(&colors_count)
            || colors_count < 1U
            || static_cast<int>(colors_count) > bank_max_tiles
            || total_size - offset < static_cast<size_t>(colors_count)) {
            return false;
        }

        const bool bank_is_arbitrary = (bank_layout_mode == State::TILE_LAYOUT_ARBITRARY);
        if (!bank_is_arbitrary) {
            const State::TileProperties formula_properties {
                QSize(tile_width, tile_height),
                interleaved,
                bank_layout_mode,
                0
            };
            const int expected_formula_tiles = State::formulaMaxTiles(formula_properties, effective_bank_chars);
            if (static_cast<int>(tile_count) != expected_formula_tiles) {
                return false;
            }
        }

        bank.characterMode = bank_mode;
        bank.foregroundColorMode = bank_fg_mode;
        bank.tileProperties = State::TileProperties {
            QSize(tile_width, tile_height),
            interleaved,
            bank_layout_mode,
            bank_is_arbitrary ? static_cast<int>(tile_count) : 0
        };

        bank.tileColors = State::makeDefaultTileColorsBuffer(bank_max_tiles);
        for (size_t i = 0U; i < static_cast<size_t>(colors_count); ++i) {
            bank.tileColors[i] = static_cast<uint8_t>(data[offset + i] & 0x0FU);
        }
        offset += static_cast<size_t>(colors_count);

        bank.tileScreenColors = State::makeDefaultTileScreenColorsBuffer(bank_max_tiles);
        if (bank_is_bitmap) {
            if (total_size - offset < static_cast<size_t>(colors_count)) {
                return false;
            }
            std::copy_n(data + offset, static_cast<size_t>(colors_count), bank.tileScreenColors.data());
            offset += static_cast<size_t>(colors_count);
        }

        bank.charColors = State::makeDefaultCharColorsBuffer(effective_bank_chars);
        if (bank_is_bitmap) {
            bank.charScreenColors = State::makeDefaultCharScreenColorsBuffer(effective_bank_chars);
        } else {
            bank.charScreenColors.clear();
        }

        if (bank_is_arbitrary) {
            uint8_t tile_table_cell_width = 0U;
            if (!read_u8(&tile_table_cell_width)
                || (tile_table_cell_width != 1U && tile_table_cell_width != 2U)
                || (char_count > 256U && tile_table_cell_width == 1U)) {
                return false;
            }
            const size_t tile_area = static_cast<size_t>(tile_width) * static_cast<size_t>(tile_height);
            const size_t entries = static_cast<size_t>(tile_count) * tile_area;
            const size_t table_bytes = entries * static_cast<size_t>(tile_table_cell_width);
            if (total_size - offset < table_bytes) {
                return false;
            }
            const uint16_t max_valid_char = static_cast<uint16_t>(effective_bank_chars - 1);
            bank.tileTable.resize(entries);
            if (tile_table_cell_width == 1U) {
                for (size_t entry_index = 0U; entry_index < entries; ++entry_index) {
                    const uint16_t char_index = static_cast<uint16_t>(data[offset + entry_index]);
                    bank.tileTable[entry_index] = std::min(char_index, max_valid_char);
                }
            } else {
                for (size_t entry_index = 0U; entry_index < entries; ++entry_index) {
                    const uint16_t char_index = qFromLittleEndian<quint16>(data + offset + entry_index * 2U);
                    bank.tileTable[entry_index] = std::min(char_index, max_valid_char);
                }
            }
            offset += table_bytes;
        }

        uint8_t flags = 0U;
        if (!read_u8(&flags) || (flags & ~0x1FU) != 0U) {
            return false;
        }
        if (!bank_is_bitmap && (flags & 0x10U) != 0U) {
            return false;
        }
        if ((flags & 0x01U) != 0U) {
            uint16_t char_color_count = 0U;
            if (!read_u16(&char_color_count)
                || char_color_count > char_count
                || total_size - offset < static_cast<size_t>(char_color_count)) {
                return false;
            }
            for (size_t i = 0U; i < static_cast<size_t>(char_color_count); ++i) {
                bank.charColors[i] = static_cast<uint8_t>(data[offset + i] & 0x0FU);
            }
            offset += static_cast<size_t>(char_color_count);
        }
        if ((flags & 0x10U) != 0U) {
            uint16_t char_screen_color_count = 0U;
            if (!read_u16(&char_screen_color_count)
                || char_screen_color_count > char_count
                || total_size - offset < static_cast<size_t>(char_screen_color_count)) {
                return false;
            }
            std::copy_n(
                data + offset,
                static_cast<size_t>(char_screen_color_count),
                bank.charScreenColors.data());
            offset += static_cast<size_t>(char_screen_color_count);
        }
        if ((flags & 0x02U) != 0U) {
            uint16_t char_material_count = 0U;
            if (!read_u16(&char_material_count)
                || char_material_count > char_count
                || total_size - offset < static_cast<size_t>(char_material_count)) {
                return false;
            }
            bank.charMaterials.resize(static_cast<size_t>(char_material_count));
            for (size_t i = 0U; i < static_cast<size_t>(char_material_count); ++i) {
                bank.charMaterials[i] = static_cast<uint8_t>(data[offset + i] & State::kMaxCharMaterial);
            }
            offset += static_cast<size_t>(char_material_count);
        }
        if ((flags & 0x04U) != 0U) {
            uint16_t tag_count = 0U;
            if (!read_u16(&tag_count)
                || tag_count > tile_count
                || total_size - offset < static_cast<size_t>(tag_count)) {
                return false;
            }
            bank.tileTags.assign(data + offset, data + offset + static_cast<size_t>(tag_count));
            offset += static_cast<size_t>(tag_count);
        }
        if ((flags & 0x08U) != 0U) {
            uint16_t tile_name_count = 0U;
            if (!read_u16(&tile_name_count) || tile_name_count > tile_count) {
                return false;
            }
            bank.tileNames.resize(static_cast<size_t>(tile_name_count));
            for (size_t tile_index = 0U; tile_index < static_cast<size_t>(tile_name_count); ++tile_index) {
                uint16_t name_length = 0U;
                if (!read_u16(&name_length)
                    || name_length > 128U
                    || total_size - offset < static_cast<size_t>(name_length)) {
                    return false;
                }
                if (name_length > 0U) {
                    bank.tileNames[tile_index] = State::sanitizeTileName(QString::fromLatin1(
                        payload.constData() + static_cast<qsizetype>(offset),
                        static_cast<qsizetype>(name_length)));
                    offset += static_cast<size_t>(name_length);
                }
            }
        }
    }

    if (offset != total_size) {
        return false;
    }
    *out_banks = std::move(parsed);
    return true;
}

// Holds staged sparse per-map Bitmap Screen RAM color planes decoded from a
// v6 "MSCR" chunk.
struct ParsedMapScreenColorsChunk {
    std::vector<State::ScreenColorMapBuffer> planes;
    std::vector<bool> has_entry;
};

// Parses and validates a v6 "MSCR" sparse per-map Bitmap Screen RAM colors
// chunk payload into `out_chunk`. Enforces version == 1, strictly increasing
// in-range map indices with no duplicates, exact cell lengths per map, and no
// trailing bytes. Returns false on any malformed payload.
[[nodiscard]] bool ParseMapScreenColorsChunk(
    const QByteArray& payload,
    const std::vector<QSize>& map_sizes,
    ParsedMapScreenColorsChunk* out_chunk)
{
    if (out_chunk == nullptr || payload.size() < 3) {
        return false;
    }
    const uchar* const data = reinterpret_cast<const uchar*>(payload.constData());
    const size_t total_size = static_cast<size_t>(payload.size());
    if (data[0] != 1U) {
        return false;
    }
    const quint16 entry_count = qFromLittleEndian<quint16>(data + 1);
    if (static_cast<size_t>(entry_count) > map_sizes.size()) {
        return false;
    }

    ParsedMapScreenColorsChunk parsed;
    parsed.planes.resize(map_sizes.size());
    parsed.has_entry.assign(map_sizes.size(), false);

    size_t offset = 3U;
    int previous_map_index = -1;
    for (quint16 entry = 0U; entry < entry_count; ++entry) {
        if (total_size - offset < 2U) {
            return false;
        }
        const quint16 raw_map_index = qFromLittleEndian<quint16>(data + offset);
        offset += 2U;
        const int map_index = static_cast<int>(raw_map_index);
        if (map_index < 0
            || static_cast<size_t>(map_index) >= map_sizes.size()
            || map_index <= previous_map_index) {
            return false;
        }
        previous_map_index = map_index;

        const QSize map_dim = map_sizes[static_cast<size_t>(map_index)];
        const size_t cell_count = static_cast<size_t>(map_dim.width())
            * static_cast<size_t>(map_dim.height());
        if (total_size - offset < cell_count) {
            return false;
        }
        parsed.planes[static_cast<size_t>(map_index)].assign(
            data + offset,
            data + offset + cell_count);
        parsed.has_entry[static_cast<size_t>(map_index)] = true;
        offset += cell_count;
    }

    if (offset != total_size) {
        return false;
    }
    *out_chunk = std::move(parsed);
    return true;
}

// Parses and validates a v6 "MBNK" per-map default bank index chunk payload.
[[nodiscard]] bool ParseMapBanksChunk(
    const QByteArray& payload,
    size_t map_count,
    std::vector<int>* out_map_banks)
{
    if (out_map_banks == nullptr || payload.size() < 3) {
        return false;
    }
    const uchar* const data = reinterpret_cast<const uchar*>(payload.constData());
    if (data[0] != 1U) {
        return false;
    }
    const quint16 count = qFromLittleEndian<quint16>(data + 1);
    if (count > State::kMaxMaps
        || static_cast<qsizetype>(3U + static_cast<size_t>(count)) != payload.size()) {
        return false;
    }
    std::vector<int> parsed(map_count, 0);
    for (size_t i = 0U; i < std::min<size_t>(map_count, static_cast<size_t>(count)); ++i) {
        parsed[i] = static_cast<int>(data[3U + i]);
    }
    *out_map_banks = std::move(parsed);
    return true;
}

// Parses and validates a v6 "RBNK" sparse per-room bank overrides chunk payload.
[[nodiscard]] bool ParseRoomBanksChunk(
    const QByteArray& payload,
    size_t map_count,
    std::vector<State::RoomBankMap>* out_room_banks)
{
    if (out_room_banks == nullptr || payload.size() < 5) {
        return false;
    }
    const uchar* const data = reinterpret_cast<const uchar*>(payload.constData());
    if (data[0] != 1U) {
        return false;
    }
    const quint32 count = qFromLittleEndian<quint32>(data + 1);
    if (count > 100000U || static_cast<uint64_t>(5ULL + static_cast<uint64_t>(count) * 5ULL) != static_cast<uint64_t>(payload.size())) {
        return false;
    }
    std::vector<State::RoomBankMap> parsed(map_count);
    for (quint32 record_index = 0U; record_index < count; ++record_index) {
        const size_t base = 5U + static_cast<size_t>(record_index) * 5U;
        const quint16 map_index = qFromLittleEndian<quint16>(data + base);
        const quint16 room_index = qFromLittleEndian<quint16>(data + base + 2U);
        const uint8_t bank_index = data[base + 4U];
        if (static_cast<size_t>(map_index) >= map_count) {
            return false;
        }
        parsed[static_cast<size_t>(map_index)][static_cast<int>(room_index)] = static_cast<int>(bank_index);
    }
    *out_room_banks = std::move(parsed);
    return true;
}

// Parses and validates a 7-byte v6 "ROOM" Room Grid configuration chunk
// payload into `out_config`. Returns false on invalid version, boolean flags,
// or room dimensions outside [1..kMaxMapDim].
[[nodiscard]] bool ParseRoomGridChunk(
    const QByteArray& payload,
    State::RoomGridConfig* out_config)
{
    if (out_config == nullptr || payload.size() != 7) {
        return false;
    }
    const uchar* const data = reinterpret_cast<const uchar*>(payload.constData());
    if (data[0] != 1U || data[1] > 1U || data[6] > 1U) {
        return false;
    }
    const int room_width = static_cast<int>(qFromLittleEndian<quint16>(data + 2));
    const int room_height = static_cast<int>(qFromLittleEndian<quint16>(data + 4));
    if (room_width < 1 || room_width > State::kMaxMapDim
        || room_height < 1 || room_height > State::kMaxMapDim) {
        return false;
    }
    out_config->enabled = (data[1] == 1U);
    out_config->roomSize = QSize(room_width, room_height);
    out_config->showRoomIndices = (data[6] == 1U);
    return true;
}

// Holds staged extended export options decoded from a v6 "XOPT" metadata chunk.
struct ParsedExtendedExportOptionsChunk {
    uint16_t features_high_mask = 0U;
    uint16_t entities_address = 0x5C00U;
    vchar64::AsmDialect asm_dialect = vchar64::AsmDialect::k64tass;
    vchar64::MapExportOrder map_export_order = vchar64::MapExportOrder::kRowMajor;
    bool rle_compress_map = false;
    bool bundle_single_file = false;
    vchar64::EntitySortOrder entity_sort_order = vchar64::EntitySortOrder::kNone;
};

// Parses and validates a 9-byte v6 "XOPT" extended export options chunk
// payload into `out_options`. Returns false on invalid version, size, or enum
// range values.
[[nodiscard]] bool ParseExtendedExportOptionsChunk(
    const QByteArray& payload,
    ParsedExtendedExportOptionsChunk* out_options)
{
    if (out_options == nullptr || payload.size() != 9) {
        return false;
    }
    const uchar* const data = reinterpret_cast<const uchar*>(payload.constData());
    if (data[0] != 1U
        || data[5] > static_cast<uint8_t>(vchar64::AsmDialect::kDasm)
        || data[6] > static_cast<uint8_t>(vchar64::MapExportOrder::kRoomSliced)
        || data[8] > static_cast<uint8_t>(vchar64::EntitySortOrder::kByRoom)) {
        return false;
    }
    out_options->features_high_mask = qFromLittleEndian<quint16>(data + 1);
    out_options->entities_address = qFromLittleEndian<quint16>(data + 3);
    out_options->asm_dialect = static_cast<vchar64::AsmDialect>(data[5]);
    out_options->map_export_order = static_cast<vchar64::MapExportOrder>(data[6]);
    out_options->rle_compress_map = (data[7] & 0x01U) != 0U;
    out_options->bundle_single_file = (data[7] & 0x02U) != 0U;
    out_options->entity_sort_order = static_cast<vchar64::EntitySortOrder>(data[8]);
    return true;
}

// Returns true when `display_mode` is one of the CharPad Pro Bitmap modes.
[[nodiscard]] constexpr bool IsBitmapDisplayMode(CtmBlockDisplayMode display_mode) noexcept
{
    return display_mode == CtmBlockDisplayMode::kBitmapHr
        || display_mode == CtmBlockDisplayMode::kBitmapMc;
}

// Maps a CharPad CTM v6-v9 display mode to the corresponding `State::CharacterMode`.
[[nodiscard]] constexpr State::CharacterMode CtmDisplayModeToCharacterMode(
    CtmBlockDisplayMode display_mode) noexcept
{
    switch (display_mode) {
    case CtmBlockDisplayMode::kTextHr:
        return State::CHARACTER_MODE_HIRES;
    case CtmBlockDisplayMode::kTextMc:
        return State::CHARACTER_MODE_MULTICOLOR;
    case CtmBlockDisplayMode::kTextEc:
        return State::CHARACTER_MODE_EXTENDED_COLOR;
    case CtmBlockDisplayMode::kBitmapHr:
        return State::CHARACTER_MODE_BITMAP_HIRES;
    case CtmBlockDisplayMode::kBitmapMc:
        return State::CHARACTER_MODE_BITMAP_MULTICOLOR;
    }
    return State::CHARACTER_MODE_HIRES;
}

// Staged buffers and parser progress shared across the block-framed CTM v6-v9
// reader stages prior to atomic commit into `State`.
struct StagedCtmBlockData {
    vchar64::ImportReport report;
    qint64 bytes_consumed = 0;
    uint8_t next_block_index = 0U;
    int effective_chars = 256;
    State::CharsetBuffer charset;
    State::TileColorsBuffer tile_colors;
    State::TileScreenColorsBuffer tile_screen_colors;
    State::CharColorsBuffer char_colors;
    State::CharScreenColorsBuffer char_screen_colors;
    std::vector<uint8_t> char_materials;
    int tile_width = 1;
    int tile_height = 1;
    int effective_tiles = 0;
    std::vector<uint16_t> tile_table;
    std::vector<uint8_t> tile_tags;
    std::vector<QString> tile_names;
    QSize map_size;
    State::MapBuffer map;
};

// Reads CTM v6-v9 Block 0 (charset), Block 1 (combined `CHARATTS` for v6/v7 or
// `CHARMATRS` for v8/v9), and the optional v8/v9 per-character color block into
// `staged`.
[[nodiscard]] vchar64::Result<void> ReadCtmBlockCharsetAndAttributes(
    QIODevice& device,
    const ParsedCtmBlockHeader& header,
    StagedCtmBlockData& staged)
{
    const uint8_t version = header.format_version;
    const bool is_bitmap = IsBitmapDisplayMode(header.display_mode);
    const int bitmap_color_stride = (header.display_mode == CtmBlockDisplayMode::kBitmapHr) ? 2 : 3;
    const int max_chars = is_bitmap ? State::kMaxBitmapChars : 256;
    const int max_allowed_tiles = is_bitmap ? State::kMaxBitmapTiles : State::kMaxArbitraryTiles;

    // Block 0: Charset data ($DA $B0, 16-bit LE count - 1, 8 * num_chars bytes).
    if (const vchar64::Result<void> charset_marker = ReadCtmBlockMarker(
            device,
            version,
            staged.next_block_index,
            staged.bytes_consumed);
        !charset_marker.isOk()) {
        return charset_marker;
    }

    std::array<uint8_t, 2> raw_char_count { };
    if (!ReadExactBytes(device, raw_char_count.data(), static_cast<qint64>(raw_char_count.size()))) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v%1 charset count").arg(version));
    }
    staged.bytes_consumed += static_cast<qint64>(raw_char_count.size());
    const int num_chars = static_cast<int>(qFromLittleEndian<quint16>(raw_char_count.data())) + 1;
    staged.effective_chars = is_bitmap ? std::clamp(num_chars, 1, max_chars) : 256;

    if (!ReadClampedCharset(
            device,
            num_chars,
            staged.charset,
            staged.report,
            staged.bytes_consumed,
            max_chars,
            is_bitmap)) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v%1 charset payload").arg(version));
    }

    staged.tile_colors = State::makeDefaultTileColorsBuffer(max_allowed_tiles);
    staged.tile_screen_colors = State::makeDefaultTileScreenColorsBuffer(max_allowed_tiles);
    staged.char_colors = State::makeDefaultCharColorsBuffer(staged.effective_chars);
    staged.char_screen_colors = is_bitmap
        ? State::makeDefaultCharScreenColorsBuffer(staged.effective_chars)
        : State::CharScreenColorsBuffer { };

    if (header.has_combined_char_attribs) {
        // CTM v6/v7 Block 1: Combined CHARATTS ($DA $B1, num_chars bytes:
        // low nybble = per-char colour when color_method == 2, high nybble = material).
        if (const vchar64::Result<void> char_attribs_marker = ReadCtmBlockMarker(
                device,
                version,
                staged.next_block_index,
                staged.bytes_consumed);
            !char_attribs_marker.isOk()) {
            return char_attribs_marker;
        }

        State::CharColorsBuffer* const char_attribute_colors = (header.color_method == 2U)
            ? &staged.char_colors
            : nullptr;
        if (!ReadClampedCtmCharAttribs(
                device,
                num_chars,
                staged.effective_chars,
                QStringLiteral("CTM v%1 char attribute").arg(version),
                char_attribute_colors,
                &staged.char_materials,
                staged.report,
                staged.bytes_consumed)) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v%1 char attribute block").arg(version));
        }
        return vchar64::Result<void>::ok();
    }

    // CTM v8/v9 Block 1: Charset materials ($DA $B1, num_chars bytes, low nybble).
    if (const vchar64::Result<void> materials_marker = ReadCtmBlockMarker(
            device,
            version,
            staged.next_block_index,
            staged.bytes_consumed);
        !materials_marker.isOk()) {
        return materials_marker;
    }
    if (!ReadClampedCtmByteMetadata(
            device,
            num_chars,
            staged.effective_chars,
            State::kMaxCharMaterial,
            staged.char_materials,
            staged.bytes_consumed)) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v%1 charset materials block").arg(version));
    }

    // Optional Block: Charset colours (present only when color_method == 2).
    if (header.color_method == 2U) {
        if (const vchar64::Result<void> char_colors_marker = ReadCtmBlockMarker(
                device,
                version,
                staged.next_block_index,
                staged.bytes_consumed);
            !char_colors_marker.isOk()) {
            return char_colors_marker;
        }

        if (is_bitmap) {
            if (!ReadClampedCtmBitmapColors(
                    device,
                    num_chars,
                    bitmap_color_stride,
                    staged.effective_chars,
                    QStringLiteral("CTM v%1 charset color").arg(version),
                    staged.char_colors,
                    staged.char_screen_colors,
                    staged.report,
                    staged.bytes_consumed)) {
                return vchar64::Result<void>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated CTM v%1 charset color block").arg(version));
            }
        } else if (!ReadClampedTileColors(
                       device,
                       num_chars,
                       staged.char_colors,
                       staged.report,
                       QStringLiteral("CTM v%1 charset color").arg(version),
                       staged.bytes_consumed,
                       staged.effective_chars)) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v%1 charset color block").arg(version));
        }
    }

    return vchar64::Result<void>::ok();
}

// Reads the optional CTM v6-v9 Tile System blocks (tile composition table,
// optional per-tile colors, tile tags, and NUL-terminated tile names) into
// `staged`.
[[nodiscard]] vchar64::Result<void> ReadCtmBlockTileSystem(
    QIODevice& device,
    const ParsedCtmBlockHeader& header,
    StagedCtmBlockData& staged)
{
    const uint8_t version = header.format_version;
    const bool is_bitmap = IsBitmapDisplayMode(header.display_mode);
    const int bitmap_color_stride = (header.display_mode == CtmBlockDisplayMode::kBitmapHr) ? 2 : 3;
    const int max_allowed_tiles = is_bitmap ? State::kMaxBitmapTiles : State::kMaxArbitraryTiles;

    if (const vchar64::Result<void> tile_data_marker = ReadCtmBlockMarker(
            device,
            version,
            staged.next_block_index,
            staged.bytes_consumed);
        !tile_data_marker.isOk()) {
        return tile_data_marker;
    }

    std::array<uint8_t, 4> tile_header { };
    if (!ReadExactBytes(device, tile_header.data(), static_cast<qint64>(tile_header.size()))) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v%1 tile block header").arg(version));
    }
    staged.bytes_consumed += static_cast<qint64>(tile_header.size());

    const int num_tiles = static_cast<int>(qFromLittleEndian<quint16>(tile_header.data())) + 1;
    const int tile_width = static_cast<int>(tile_header[2]);
    const int tile_height = static_cast<int>(tile_header[3]);
    if (tile_width < 1 || tile_width > State::MAX_TILE_WIDTH
        || tile_height < 1 || tile_height > State::MAX_TILE_HEIGHT
        || (tile_width * tile_height) > State::kMaxTileArea) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Invalid CTM v%1 tile dimensions %2x%3")
                .arg(version)
                .arg(tile_width)
                .arg(tile_height));
    }

    const int effective_tiles = std::min(num_tiles, max_allowed_tiles);
    if (num_tiles > max_allowed_tiles) {
        staged.report.warnings.append(
            QStringLiteral("Clamped CTM v%1 tile count from %2 to %3.")
                .arg(version)
                .arg(num_tiles)
                .arg(max_allowed_tiles));
    }

    const uint64_t total_tile_bytes = static_cast<uint64_t>(num_tiles)
        * static_cast<uint64_t>(tile_width)
        * static_cast<uint64_t>(tile_height)
        * static_cast<uint64_t>(sizeof(uint16_t));
    if (!HasRemainingBytes(device, total_tile_bytes)) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v%1 tile composition table").arg(version));
    }

    const size_t tile_table_cells = static_cast<size_t>(effective_tiles)
        * static_cast<size_t>(tile_width)
        * static_cast<size_t>(tile_height);
    std::vector<uint16_t> raw_tile_data(tile_table_cells, uint16_t { 0U });
    const qint64 tile_data_bytes = static_cast<qint64>(tile_table_cells * sizeof(uint16_t));
    if (!ReadExactBytes(device, raw_tile_data.data(), tile_data_bytes)) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v%1 tile composition table").arg(version));
    }
    staged.bytes_consumed += tile_data_bytes;

    staged.tile_width = tile_width;
    staged.tile_height = tile_height;
    staged.effective_tiles = effective_tiles;
    staged.tile_table.resize(tile_table_cells, uint16_t { 0U });

    const uint16_t max_valid_char = static_cast<uint16_t>(staged.effective_chars - 1);
    size_t clamped_tile_chars = 0U;
    for (size_t cell_offset = 0U; cell_offset < tile_table_cells; ++cell_offset) {
        const uint16_t raw_char = qFromLittleEndian<quint16>(raw_tile_data[cell_offset]);
        if (raw_char > max_valid_char) {
            ++clamped_tile_chars;
            staged.tile_table[cell_offset] = max_valid_char;
        } else {
            staged.tile_table[cell_offset] = raw_char;
        }
    }
    if (clamped_tile_chars > 0U) {
        staged.report.warnings.append(
            QStringLiteral("Clamped %1 CTM v%2 tile sub-char index(es) exceeding %3.")
                .arg(clamped_tile_chars)
                .arg(version)
                .arg(max_valid_char));
    }

    if (num_tiles > effective_tiles) {
        const qint64 excess_tile_bytes = static_cast<qint64>(num_tiles - effective_tiles)
            * static_cast<qint64>(tile_width)
            * static_cast<qint64>(tile_height)
            * static_cast<qint64>(sizeof(uint16_t));
        if (!SkipExactBytes(device, excess_tile_bytes)) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v%1 excess tile composition table").arg(version));
        }
        staged.bytes_consumed += excess_tile_bytes;
    }

    // Optional tile colours block (present only when color_method == 1).
    if (header.color_method == 1U) {
        if (const vchar64::Result<void> tile_colors_marker = ReadCtmBlockMarker(
                device,
                version,
                staged.next_block_index,
                staged.bytes_consumed);
            !tile_colors_marker.isOk()) {
            return tile_colors_marker;
        }

        if (is_bitmap) {
            if (!ReadClampedCtmBitmapColors(
                    device,
                    num_tiles,
                    bitmap_color_stride,
                    max_allowed_tiles,
                    QStringLiteral("CTM v%1 tile color").arg(version),
                    staged.tile_colors,
                    staged.tile_screen_colors,
                    staged.report,
                    staged.bytes_consumed)) {
                return vchar64::Result<void>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated CTM v%1 tile color block").arg(version));
            }
        } else if (!ReadClampedTileColors(
                       device,
                       num_tiles,
                       staged.tile_colors,
                       staged.report,
                       QStringLiteral("CTM v%1 tile color").arg(version),
                       staged.bytes_consumed,
                       State::kMaxArbitraryTiles)) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v%1 tile color block").arg(version));
        }
    }

    // Tile tags block (num_tiles bytes, clamped to effective_tiles).
    if (const vchar64::Result<void> tile_tags_marker = ReadCtmBlockMarker(
            device,
            version,
            staged.next_block_index,
            staged.bytes_consumed);
        !tile_tags_marker.isOk()) {
        return tile_tags_marker;
    }
    if (!ReadClampedCtmByteMetadata(
            device,
            num_tiles,
            effective_tiles,
            0xFFU,
            staged.tile_tags,
            staged.bytes_consumed)) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v%1 tile tags block").arg(version));
    }

    // Tile names block (num_tiles NUL-terminated ASCII strings, clamped to effective_tiles).
    if (const vchar64::Result<void> tile_names_marker = ReadCtmBlockMarker(
            device,
            version,
            staged.next_block_index,
            staged.bytes_consumed);
        !tile_names_marker.isOk()) {
        return tile_names_marker;
    }
    if (!ReadCtmTileNames(
            device,
            num_tiles,
            effective_tiles,
            staged.tile_names,
            staged.bytes_consumed)) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated or unterminated CTM v%1 tile names block").arg(version));
    }

    return vchar64::Result<void>::ok();
}

// Reads the final CTM v6-v9 map block (16-bit LE width, height, and cell array)
// into `staged` and clamps out-of-range cell indices with a warning.
[[nodiscard]] vchar64::Result<void> ReadCtmBlockMap(
    QIODevice& device,
    const ParsedCtmBlockHeader& header,
    StagedCtmBlockData& staged)
{
    const uint8_t version = header.format_version;
    if (const vchar64::Result<void> map_marker = ReadCtmBlockMarker(
            device,
            version,
            staged.next_block_index,
            staged.bytes_consumed);
        !map_marker.isOk()) {
        return map_marker;
    }

    std::array<uint8_t, 4> map_header { };
    if (!ReadExactBytes(device, map_header.data(), static_cast<qint64>(map_header.size()))) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v%1 map block header").arg(version));
    }
    staged.bytes_consumed += static_cast<qint64>(map_header.size());

    const int map_width = static_cast<int>(qFromLittleEndian<quint16>(map_header.data()));
    const int map_height = static_cast<int>(qFromLittleEndian<quint16>(map_header.data() + 2));
    if (map_width < 1 || map_width > State::kMaxMapDim
        || map_height < 1 || map_height > State::kMaxMapDim) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Invalid CTM v%1 map dimensions %2x%3")
                .arg(version)
                .arg(map_width)
                .arg(map_height));
    }

    const uint64_t map_cell_count = static_cast<uint64_t>(map_width)
        * static_cast<uint64_t>(map_height);
    if (map_cell_count > static_cast<uint64_t>(State::kMaxMapCells)) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("CTM v%1 map cell count exceeds maximum").arg(version));
    }

    const uint64_t required_map_bytes = map_cell_count * static_cast<uint64_t>(sizeof(uint16_t));
    if (!HasRemainingBytes(device, required_map_bytes)) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v%1 16-bit map payload").arg(version));
    }

    staged.map_size = QSize(map_width, map_height);
    staged.map.assign(static_cast<size_t>(map_cell_count), uint16_t { 0U });
    if (!ReadExactBytes(device, staged.map.data(), static_cast<qint64>(required_map_bytes))) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v%1 16-bit map payload").arg(version));
    }
    staged.bytes_consumed += static_cast<qint64>(required_map_bytes);

    const uint16_t max_valid_index = static_cast<uint16_t>(
        header.has_tile_system ? staged.effective_tiles : staged.effective_chars);
    size_t clamped_map_cells = 0U;
    for (uint16_t& cell : staged.map) {
        uint16_t decoded_index = qFromLittleEndian<quint16>(cell);
        if (decoded_index >= max_valid_index) {
            decoded_index = static_cast<uint16_t>(max_valid_index - 1U);
            ++clamped_map_cells;
        }
        cell = decoded_index;
    }
    if (clamped_map_cells > 0U) {
        staged.report.warnings.append(
            QStringLiteral("Clamped %1 CTM v%2 map cell(s) exceeding valid index limit %3.")
                .arg(clamped_map_cells)
                .arg(version)
                .arg(max_valid_index));
    }

    return vchar64::Result<void>::ok();
}

// Atomically commits validated CTM v6-v9 buffers and metadata from `staged`
// and `header` into `state`.
[[nodiscard]] vchar64::Result<void> CommitCtmBlockData(
    State& state,
    const ParsedCtmBlockHeader& header,
    StagedCtmBlockData& staged)
{
    const uint8_t version = header.format_version;
    const bool is_bitmap = IsBitmapDisplayMode(header.display_mode);
    const State::CharacterMode target_character_mode = CtmDisplayModeToCharacterMode(header.display_mode);
    const State::TileProperties tile_properties = header.has_tile_system
        ? State::TileProperties {
              QSize(staged.tile_width, staged.tile_height),
              1,
              State::TILE_LAYOUT_ARBITRARY,
              staged.effective_tiles
          }
        : State::TileProperties { QSize(1, 1), 1 };

    if (!state.assignImportedBuffers(
            staged.charset,
            staged.tile_colors,
            staged.map_size,
            { std::move(staged.map) },
            /*newColorMaps=*/ { },
            tile_properties,
            std::move(staged.tile_table),
            target_character_mode,
            std::move(staged.tile_screen_colors),
            /*newScreenColorMaps=*/ { })) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Failed to commit CTM v%1 buffers into State").arg(version));
    }

    state.setPenColorDirect(
        State::PEN_BACKGROUND,
        static_cast<uint8_t>(header.bg_colors[0] & 0x0FU));
    if (is_bitmap) {
        state.setPenColorDirect(
            State::PEN_MULTICOLOR1,
            static_cast<uint8_t>(header.proj_colors[2] & 0x0FU));
        state.setPenColorDirect(
            State::PEN_MULTICOLOR2,
            static_cast<uint8_t>(header.proj_colors[1] & 0x0FU));
    } else {
        state.setPenColorDirect(
            State::PEN_MULTICOLOR1,
            static_cast<uint8_t>(header.bg_colors[1] & 0x0FU));
        state.setPenColorDirect(
            State::PEN_MULTICOLOR2,
            static_cast<uint8_t>(header.bg_colors[2] & 0x0FU));
    }
    state.setPenColorDirect(
        State::PEN_BACKGROUND3,
        static_cast<uint8_t>(header.bg_colors[3] & 0x0FU));
    state.setPenColorDirect(
        State::PEN_FOREGROUND,
        static_cast<uint8_t>(header.proj_colors[0] & 0x0FU));

    State::ForegroundColorMode target_foreground_mode = State::FOREGROUND_COLOR_GLOBAL;
    if (header.color_method == 1U) {
        target_foreground_mode = State::FOREGROUND_COLOR_PER_TILE;
    } else if (header.color_method == 2U) {
        target_foreground_mode = State::FOREGROUND_COLOR_PER_CHAR_DEF;
    }
    state.setForegroundColorModeDirect(target_foreground_mode);
    if (header.color_method == 2U) {
        state.setCharColorsDirect(staged.char_colors.data(), staged.char_colors.size());
        if (is_bitmap) {
            state.setCharScreenColorsDirect(
                staged.char_screen_colors.data(),
                staged.char_screen_colors.size());
        }
    }
    if (!staged.char_materials.empty()) {
        state.setCharMaterialsDirect(staged.char_materials.data(), staged.char_materials.size());
    }
    if (!staged.tile_tags.empty()) {
        state.setTileTagsDirect(staged.tile_tags.data(), staged.tile_tags.size());
    }
    if (!staged.tile_names.empty()) {
        state.setTileNamesDirect(staged.tile_names);
    }
    state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_C64);
    if (header.has_flexi_grid) {
        const int room_width = static_cast<int>(header.flexi_grid_width);
        const int room_height = static_cast<int>(header.flexi_grid_height);
        if (room_width >= 1 && room_width <= State::kMaxMapDim
            && room_height >= 1 && room_height <= State::kMaxMapDim) {
            State::RoomGridConfig room_grid_config;
            room_grid_config.enabled = (header.flexi_grid_config & 0x80U) != 0U;
            room_grid_config.roomSize = QSize(room_width, room_height);
            room_grid_config.showRoomIndices = true;
            state.setRoomGridDirect(room_grid_config);
        }
    }

    return vchar64::Result<void>::ok();
}

// Parses the `$DA $Bn`-framed payload blocks shared across CharPad CTM v6, v7,
// v8, and v9 after the version-specific header has been read and validated into
// `header`, then commits staged buffers atomically into `state`.
[[nodiscard]] vchar64::Result<vchar64::ImportReport> LoadBlockFramedCtm(
    State& state,
    QIODevice& device,
    const ParsedCtmBlockHeader& header)
{
    StagedCtmBlockData staged;
    staged.bytes_consumed = header.header_size;

    if (const vchar64::Result<void> charset_result = ReadCtmBlockCharsetAndAttributes(device, header, staged);
        !charset_result.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            charset_result.error().code,
            charset_result.error().detail);
    }
    if (header.has_tile_system) {
        if (const vchar64::Result<void> tiles_result = ReadCtmBlockTileSystem(device, header, staged);
            !tiles_result.isOk()) {
            return vchar64::Result<vchar64::ImportReport>::err(
                tiles_result.error().code,
                tiles_result.error().detail);
        }
    }
    if (const vchar64::Result<void> map_result = ReadCtmBlockMap(device, header, staged);
        !map_result.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            map_result.error().code,
            map_result.error().detail);
    }
    if (const vchar64::Result<void> commit_result = CommitCtmBlockData(state, header, staged);
        !commit_result.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            commit_result.error().code,
            commit_result.error().detail);
    }

    staged.report.bytesRead = staged.bytes_consumed;
    return vchar64::Result<vchar64::ImportReport>::ok(std::move(staged.report));
}

// Reads a fixed-size packed CTM header `HeaderT` from `device`, checking
// remaining bytes first so truncated seekable inputs return FileTooSmall.
template <typename HeaderT>
[[nodiscard]] vchar64::Result<HeaderT> ReadCtmFixedHeader(
    QIODevice& device,
    uint8_t format_version)
{
    if (!HasRemainingBytes(device, static_cast<uint64_t>(sizeof(HeaderT)))) {
        return vchar64::Result<HeaderT>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("CTM v%1 file smaller than %2-byte header")
                .arg(format_version)
                .arg(static_cast<int>(sizeof(HeaderT))));
    }

    HeaderT header { };
    if (!ReadExactBytes(device, &header, static_cast<qint64>(sizeof(header)))) {
        return vchar64::Result<HeaderT>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed to read CTM v%1 header").arg(format_version));
    }
    return vchar64::Result<HeaderT>::ok(header);
}

// Validates common CTM v6-v9 display mode, color method (0..2), and Tile System
// requirements before dispatching to `LoadBlockFramedCtm`.
[[nodiscard]] vchar64::Result<void> ValidateCtmBlockHeaderFields(
    uint8_t format_version,
    uint8_t raw_display_mode,
    CtmBlockDisplayMode max_display_mode,
    uint8_t color_method,
    bool has_tile_system)
{
    if (raw_display_mode > static_cast<uint8_t>(max_display_mode)) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("Unsupported CTM v%1 display mode %2")
                .arg(format_version)
                .arg(raw_display_mode));
    }
    if (color_method > 2U) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("Unsupported CTM v%1 color method %2")
                .arg(format_version)
                .arg(color_method));
    }
    if (color_method == 1U && !has_tile_system) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("CTM v%1 per-tile color method requires Tile System to be enabled")
                .arg(format_version));
    }
    return vchar64::Result<void>::ok();
}

// Parses an expanded CharPad CTM v4 project from `device` and commits it to `state`.
[[nodiscard]] vchar64::Result<vchar64::ImportReport> LoadCtm4(State& state, QIODevice& device)
{
    const vchar64::Result<StateImport::CTMHeader4> header_result = ReadCtmFixedHeader<StateImport::CTMHeader4>(device, 4U);
    if (!header_result.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            header_result.error().code,
            header_result.error().detail);
    }
    const StateImport::CTMHeader4& header = header_result.value();

    if (header.expanded == 0U) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::UnexpandedCtmUnsupported,
            QStringLiteral("Unexpanded CTM v4 files are not supported"));
    }

    if (header.color_mode > 2U) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("Unsupported CTM v4 color mode %1").arg(header.color_mode));
    }

    const int tile_width = static_cast<int>(header.tile_width);
    const int tile_height = static_cast<int>(header.tile_height);
    if (tile_width < 1 || tile_width > State::MAX_TILE_WIDTH
        || tile_height < 1 || tile_height > State::MAX_TILE_HEIGHT
        || (tile_width * tile_height) > State::kMaxTileArea) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Invalid CTM v4 tile dimensions %1x%2")
                .arg(tile_width)
                .arg(tile_height));
    }

    const int map_width = static_cast<int>(qFromLittleEndian<quint16>(header.map_width));
    const int map_height = static_cast<int>(qFromLittleEndian<quint16>(header.map_height));
    if (map_width < 1 || map_width > State::kMaxMapDim
        || map_height < 1 || map_height > State::kMaxMapDim) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Invalid CTM v4 map dimensions %1x%2").arg(map_width).arg(map_height));
    }

    const size_t map_cell_count = static_cast<size_t>(map_width) * static_cast<size_t>(map_height);
    if (map_cell_count > State::kMaxMapCells) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("CTM v4 map cell count exceeds maximum"));
    }

    const int num_chars = static_cast<int>(qFromLittleEndian<quint16>(header.num_chars)) + 1;
    const int num_tiles = static_cast<int>(header.num_tiles) + 1;

    vchar64::ImportReport report;
    qint64 bytes_consumed = static_cast<qint64>(sizeof(header));

    State::CharsetBuffer staged_charset { };
    if (!ReadClampedCharset(device, num_chars, staged_charset, report, bytes_consumed)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v4 character data"));
    }

    State::TileColorsBuffer staged_colors = State::makeDefaultTileColorsBuffer();
    State::CharColorsBuffer staged_char_colors = State::makeDefaultCharColorsBuffer(256);
    std::vector<uint8_t> staged_char_materials;

    const qint64 cell_attributes_bytes = static_cast<qint64>(num_tiles)
        * static_cast<qint64>(tile_width)
        * static_cast<qint64>(tile_height);

    if (header.color_mode == 0U) {
        if (!ReadClampedCtmCharAttribs(
                device,
                num_chars,
                State::kLegacyTileColorsCount,
                QStringLiteral("CTM v4 char attribute"),
                nullptr,
                &staged_char_materials,
                report,
                bytes_consumed)
            || !SkipExactBytes(device, cell_attributes_bytes)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v4 attribute blocks"));
        }
        bytes_consumed += cell_attributes_bytes;
    } else if (header.color_mode == 1U) {
        if (!ReadClampedCtmCharAttribs(
                device,
                num_chars,
                State::kLegacyTileColorsCount,
                QStringLiteral("CTM v4 char attribute"),
                nullptr,
                &staged_char_materials,
                report,
                bytes_consumed)
            || !SkipExactBytes(device, cell_attributes_bytes)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v4 char/cell attribute blocks"));
        }
        bytes_consumed += cell_attributes_bytes;

        if (!ReadClampedTileColors(
                device,
                num_tiles,
                staged_colors,
                report,
                QStringLiteral("CTM v4 tile attribute"),
                bytes_consumed)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v4 tile attribute block"));
        }
    } else {
        if (!ReadClampedCtmCharAttribs(
                device,
                num_chars,
                State::kLegacyTileColorsCount,
                QStringLiteral("CTM v4 char attribute"),
                &staged_char_colors,
                &staged_char_materials,
                report,
                bytes_consumed)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v4 char attribute block"));
        }
        if (!SkipExactBytes(device, cell_attributes_bytes)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v4 cell attribute block"));
        }
        bytes_consumed += cell_attributes_bytes;
    }

    if (!HasRemainingBytes(device, static_cast<uint64_t>(map_cell_count))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v4 map data"));
    }
    std::vector<uint8_t> raw_map(map_cell_count, 0U);
    if (!ReadExactBytes(device, raw_map.data(), static_cast<qint64>(map_cell_count))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v4 map data"));
    }
    bytes_consumed += static_cast<qint64>(map_cell_count);
    State::MapBuffer staged_map(raw_map.begin(), raw_map.end());
    const int max_valid_tile = std::max(1, 256 / (tile_width * tile_height));
    size_t clamped_map_cells = 0U;
    for (uint16_t& tile_index : staged_map) {
        if (tile_index >= static_cast<uint16_t>(max_valid_tile)) {
            tile_index = static_cast<uint16_t>(max_valid_tile - 1);
            ++clamped_map_cells;
        }
    }
    if (clamped_map_cells > 0U) {
        report.warnings.append(
            QStringLiteral("Clamped %1 CTM v4 map cell(s) exceeding tile count %2.")
                .arg(clamped_map_cells)
                .arg(max_valid_tile));
    }

    const State::CharacterMode target_mode = (header.vic_res != 0U)
        ? State::CHARACTER_MODE_MULTICOLOR
        : State::CHARACTER_MODE_HIRES;
    const State::TileProperties tile_properties { QSize(tile_width, tile_height), 1 };
    if (!state.assignImportedBuffers(
            staged_charset,
            staged_colors,
            QSize(map_width, map_height),
            { std::move(staged_map) },
            /*newColorMaps=*/ { },
            tile_properties,
            std::vector<uint16_t> { },
            target_mode)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Failed to commit CTM v4 buffers into State"));
    }

    for (int pen = 0; pen < 4; ++pen) {
        state.setPenColorDirect(pen, static_cast<uint8_t>(header.colors[pen] & 0x0FU));
    }
    state.setPenColorDirect(State::PEN_BACKGROUND3, 6U);
    State::ForegroundColorMode target_foreground_mode = State::FOREGROUND_COLOR_GLOBAL;
    if (header.color_mode == 1U) {
        target_foreground_mode = State::FOREGROUND_COLOR_PER_TILE;
    } else if (header.color_mode == 2U) {
        target_foreground_mode = State::FOREGROUND_COLOR_PER_CHAR_DEF;
    }
    state.setForegroundColorModeDirect(target_foreground_mode);
    if (header.color_mode == 2U) {
        state.setCharColorsDirect(staged_char_colors.data(), staged_char_colors.size());
    }
    if (!staged_char_materials.empty()) {
        state.setCharMaterialsDirect(staged_char_materials.data(), staged_char_materials.size());
    }

    report.bytesRead = bytes_consumed;
    return vchar64::Result<vchar64::ImportReport>::ok(std::move(report));
}

// Parses an expanded or unexpanded Tile System CharPad CTM v5 project from
// `device` and commits it to `state`.
[[nodiscard]] vchar64::Result<vchar64::ImportReport> LoadCtm5(State& state, QIODevice& device)
{
    const vchar64::Result<StateImport::CTMHeader5> header_result = ReadCtmFixedHeader<StateImport::CTMHeader5>(device, 5U);
    if (!header_result.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            header_result.error().code,
            header_result.error().detail);
    }
    const StateImport::CTMHeader5& header = header_result.value();

    const bool is_unexpanded_tiles = ((header.flags & 0x03U) == 0x01U);

    if (header.color_mode > 2U) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("Unsupported CTM v5 color mode %1").arg(header.color_mode));
    }

    // CharPad v5 files with Tile System disabled may emit 0 for tile dimensions.
    // Unexpanded Tile System files must declare valid >= 1x1 dimensions.
    if (is_unexpanded_tiles && (header.tile_width == 0U || header.tile_height == 0U)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Invalid CTM v5 unexpanded tile dimensions %1x%2")
                .arg(header.tile_width)
                .arg(header.tile_height));
    }
    const int tile_width = std::max<int>(static_cast<int>(header.tile_width), 1);
    const int tile_height = std::max<int>(static_cast<int>(header.tile_height), 1);
    if (tile_width > State::MAX_TILE_WIDTH
        || tile_height > State::MAX_TILE_HEIGHT
        || (tile_width * tile_height) > State::kMaxTileArea) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Invalid CTM v5 tile dimensions %1x%2")
                .arg(tile_width)
                .arg(tile_height));
    }

    const int map_width = static_cast<int>(qFromLittleEndian<quint16>(header.map_width));
    const int map_height = static_cast<int>(qFromLittleEndian<quint16>(header.map_height));
    if (map_width < 1 || map_width > State::kMaxMapDim
        || map_height < 1 || map_height > State::kMaxMapDim) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Invalid CTM v5 map dimensions %1x%2").arg(map_width).arg(map_height));
    }

    const size_t map_cell_count = static_cast<size_t>(map_width) * static_cast<size_t>(map_height);
    if (map_cell_count > State::kMaxMapCells) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("CTM v5 map cell count exceeds maximum"));
    }

    const int num_chars = static_cast<int>(qFromLittleEndian<quint16>(header.num_chars)) + 1;
    const int num_tiles = static_cast<int>(qFromLittleEndian<quint16>(header.num_tiles)) + 1;
    const int effective_tiles = is_unexpanded_tiles
        ? std::min(num_tiles, State::kMaxArbitraryTiles)
        : num_tiles;

    vchar64::ImportReport report;
    qint64 bytes_consumed = static_cast<qint64>(sizeof(header));

    if (is_unexpanded_tiles && num_tiles > State::kMaxArbitraryTiles) {
        report.warnings.append(
            QStringLiteral("Clamped CTM v5 tile count from %1 to %2.")
                .arg(num_tiles)
                .arg(State::kMaxArbitraryTiles));
    }

    State::CharsetBuffer staged_charset { };
    if (!ReadClampedCharset(device, num_chars, staged_charset, report, bytes_consumed)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v5 character data"));
    }

    State::TileColorsBuffer staged_colors = State::makeDefaultTileColorsBuffer();
    State::CharColorsBuffer staged_char_colors = State::makeDefaultCharColorsBuffer(256);
    std::vector<uint8_t> staged_char_materials;

    // Read char_attribs (num_chars bytes), extracting high-nybble materials in
    // all color modes and low-nybble per-character colors when color_mode == 2.
    State::CharColorsBuffer* const char_attribute_colors = (header.color_mode == 2U)
        ? &staged_char_colors
        : nullptr;
    if (!ReadClampedCtmCharAttribs(
            device,
            num_chars,
            State::kLegacyTileColorsCount,
            QStringLiteral("CTM v5 char attribute"),
            char_attribute_colors,
            &staged_char_materials,
            report,
            bytes_consumed)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v5 char attribute block"));
    }

    std::vector<uint8_t> staged_tile_table;
    if (is_unexpanded_tiles) {
        const size_t tile_table_cells = static_cast<size_t>(effective_tiles)
            * static_cast<size_t>(tile_width)
            * static_cast<size_t>(tile_height);
        const qint64 tile_data_bytes = static_cast<qint64>(tile_table_cells * sizeof(uint16_t));
        if (!HasRemainingBytes(device, static_cast<uint64_t>(tile_data_bytes))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v5 unexpanded tile composition table"));
        }
        std::vector<uint16_t> raw_tile_data(tile_table_cells, 0U);
        if (!ReadExactBytes(device, raw_tile_data.data(), tile_data_bytes)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v5 unexpanded tile composition table"));
        }
        bytes_consumed += tile_data_bytes;

        staged_tile_table.resize(tile_table_cells, uint8_t { 0U });
        size_t clamped_tile_chars = 0U;
        for (size_t cell_offset = 0U; cell_offset < tile_table_cells; ++cell_offset) {
            const uint16_t raw_char = qFromLittleEndian<quint16>(raw_tile_data[cell_offset]);
            if (raw_char > 255U) {
                ++clamped_tile_chars;
                staged_tile_table[cell_offset] = uint8_t { 255U };
            } else {
                staged_tile_table[cell_offset] = static_cast<uint8_t>(raw_char);
            }
        }
        if (clamped_tile_chars > 0U) {
            report.warnings.append(
                QStringLiteral("Clamped %1 CTM v5 tile sub-char index(es) exceeding 255.")
                    .arg(clamped_tile_chars));
        }

        if (num_tiles > effective_tiles) {
            const qint64 excess_tile_bytes = static_cast<qint64>(num_tiles - effective_tiles)
                * static_cast<qint64>(tile_width)
                * static_cast<qint64>(tile_height)
                * static_cast<qint64>(sizeof(uint16_t));
            if (!SkipExactBytes(device, excess_tile_bytes)) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated CTM v5 excess tile composition table"));
            }
            bytes_consumed += excess_tile_bytes;
        }

        if (header.color_mode == 1U) {
            if (!ReadClampedTileColors(
                    device,
                    num_tiles,
                    staged_colors,
                    report,
                    QStringLiteral("CTM v5 tile color"),
                    bytes_consumed,
                    State::kMaxArbitraryTiles)) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated CTM v5 tile color block"));
            }
        }
    } else if (header.color_mode == 1U) {
        if (!ReadClampedTileColors(
                device,
                num_tiles,
                staged_colors,
                report,
                QStringLiteral("CTM v5 tile color"),
                bytes_consumed,
                State::kLegacyTileColorsCount)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v5 tile color block"));
        }
    }

    const qint64 map_byte_count = static_cast<qint64>(map_cell_count * sizeof(uint16_t));
    if (!HasRemainingBytes(device, static_cast<uint64_t>(map_byte_count))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v5 16-bit map data"));
    }
    State::MapBuffer staged_map(map_cell_count, uint16_t { 0U });
    if (!ReadExactBytes(device, staged_map.data(), map_byte_count)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v5 16-bit map data"));
    }
    bytes_consumed += map_byte_count;

    size_t clamped_map_cells = 0U;
    if (is_unexpanded_tiles) {
        for (uint16_t& tile_index : staged_map) {
            tile_index = qFromLittleEndian<quint16>(tile_index);
            if (tile_index >= static_cast<uint16_t>(effective_tiles)) {
                ++clamped_map_cells;
                tile_index = static_cast<uint16_t>(effective_tiles - 1);
            }
        }
        if (clamped_map_cells > 0U) {
            report.warnings.append(
                QStringLiteral("Clamped %1 CTM v5 map cell(s) exceeding tile count %2.")
                    .arg(clamped_map_cells)
                    .arg(effective_tiles));
        }
    } else {
        const int max_valid_tile = std::max(1, 256 / (tile_width * tile_height));
        for (uint16_t& tile_index : staged_map) {
            tile_index = qFromLittleEndian<quint16>(tile_index);
            if (tile_index >= static_cast<uint16_t>(max_valid_tile)) {
                ++clamped_map_cells;
                tile_index = static_cast<uint16_t>(max_valid_tile - 1);
            }
        }
        if (clamped_map_cells > 0U) {
            report.warnings.append(
                QStringLiteral("Clamped %1 CTM v5 map cell(s) exceeding tile count %2.")
                    .arg(clamped_map_cells)
                    .arg(max_valid_tile));
        }
    }

    const State::CharacterMode target_mode = ((header.flags & 0x04U) != 0U)
        ? State::CHARACTER_MODE_MULTICOLOR
        : State::CHARACTER_MODE_HIRES;
    const State::TileProperties tile_properties = is_unexpanded_tiles
        ? State::TileProperties { QSize(tile_width, tile_height), 1, State::TILE_LAYOUT_ARBITRARY, effective_tiles }
        : State::TileProperties { QSize(tile_width, tile_height), 1 };
    if (!state.assignImportedBuffers(
            staged_charset,
            staged_colors,
            QSize(map_width, map_height),
            { std::move(staged_map) },
            /*newColorMaps=*/ { },
            tile_properties,
            std::vector<uint16_t>(staged_tile_table.begin(), staged_tile_table.end()),
            target_mode)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Failed to commit CTM v5 buffers into State"));
    }

    for (int pen = 0; pen < 4; ++pen) {
        state.setPenColorDirect(pen, static_cast<uint8_t>(header.colors[pen] & 0x0FU));
    }
    state.setPenColorDirect(State::PEN_BACKGROUND3, 6U);
    State::ForegroundColorMode target_foreground_mode = State::FOREGROUND_COLOR_GLOBAL;
    if (header.color_mode == 1U) {
        target_foreground_mode = State::FOREGROUND_COLOR_PER_TILE;
    } else if (header.color_mode == 2U) {
        target_foreground_mode = State::FOREGROUND_COLOR_PER_CHAR_DEF;
    }
    state.setForegroundColorModeDirect(target_foreground_mode);
    if (header.color_mode == 2U) {
        state.setCharColorsDirect(staged_char_colors.data(), staged_char_colors.size());
    }
    if (!staged_char_materials.empty()) {
        state.setCharMaterialsDirect(staged_char_materials.data(), staged_char_materials.size());
    }

    report.bytesRead = bytes_consumed;
    return vchar64::Result<vchar64::ImportReport>::ok(std::move(report));
}

// Parses a CharPad CTM v6 project header and delegates block parsing to
// `LoadBlockFramedCtm`.
[[nodiscard]] vchar64::Result<vchar64::ImportReport> LoadCtm6(State& state, QIODevice& device)
{
    const vchar64::Result<StateImport::CTMHeader6> header_result = ReadCtmFixedHeader<StateImport::CTMHeader6>(device, 6U);
    if (!header_result.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            header_result.error().code,
            header_result.error().detail);
    }
    const StateImport::CTMHeader6& header = header_result.value();

    // CTM v6 FLAGS: bit 0 = MCMODE, bit 1 = TILESYS.
    const bool is_multicolor = (header.flags & 0x01U) != 0U;
    const bool has_tile_system = (header.flags & 0x02U) != 0U;
    if (const vchar64::Result<void> validation = ValidateCtmBlockHeaderFields(
            6U,
            0U,
            CtmBlockDisplayMode::kTextMc,
            header.color_method,
            has_tile_system);
        !validation.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            validation.error().code,
            validation.error().detail);
    }

    ParsedCtmBlockHeader parsed_header;
    parsed_header.format_version = 6U;
    parsed_header.header_size = static_cast<qint64>(sizeof(header));
    parsed_header.display_mode = is_multicolor
        ? CtmBlockDisplayMode::kTextMc
        : CtmBlockDisplayMode::kTextHr;
    parsed_header.color_method = header.color_method;
    parsed_header.has_tile_system = has_tile_system;
    parsed_header.has_combined_char_attribs = true;
    parsed_header.bg_colors = { header.bg_colors[0], header.bg_colors[1], header.bg_colors[2], 6U };
    parsed_header.proj_colors = { header.char_color, 0U, 0U };
    return LoadBlockFramedCtm(state, device, parsed_header);
}

// Parses a CharPad CTM v7 project header and delegates block parsing to
// `LoadBlockFramedCtm`.
[[nodiscard]] vchar64::Result<vchar64::ImportReport> LoadCtm7(State& state, QIODevice& device)
{
    const vchar64::Result<StateImport::CTMHeader7> header_result = ReadCtmFixedHeader<StateImport::CTMHeader7>(device, 7U);
    if (!header_result.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            header_result.error().code,
            header_result.error().detail);
    }
    const StateImport::CTMHeader7& header = header_result.value();

    const bool has_tile_system = (header.flags & 0x01U) != 0U;
    if (const vchar64::Result<void> validation = ValidateCtmBlockHeaderFields(
            7U,
            header.display_mode,
            CtmBlockDisplayMode::kTextEc,
            header.color_method,
            has_tile_system);
        !validation.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            validation.error().code,
            validation.error().detail);
    }

    ParsedCtmBlockHeader parsed_header;
    parsed_header.format_version = 7U;
    parsed_header.header_size = static_cast<qint64>(sizeof(header));
    parsed_header.display_mode = static_cast<CtmBlockDisplayMode>(header.display_mode);
    parsed_header.color_method = header.color_method;
    parsed_header.has_tile_system = has_tile_system;
    parsed_header.has_combined_char_attribs = true;
    parsed_header.bg_colors = {
        header.bg_colors[0],
        header.bg_colors[1],
        header.bg_colors[2],
        header.bg_colors[3],
    };
    parsed_header.proj_colors = { header.char_color, 0U, 0U };
    return LoadBlockFramedCtm(state, device, parsed_header);
}

// Parses a CharPad Pro CTM v8 (or prototype v82) project header and delegates
// block parsing to `LoadBlockFramedCtm`.
[[nodiscard]] vchar64::Result<vchar64::ImportReport> LoadCtm8(State& state, QIODevice& device)
{
    const vchar64::Result<StateImport::CTMHeader8> header_result = ReadCtmFixedHeader<StateImport::CTMHeader8>(device, 8U);
    if (!header_result.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            header_result.error().code,
            header_result.error().detail);
    }
    const StateImport::CTMHeader8& header = header_result.value();

    const bool has_tile_system = (header.flags & 0x01U) != 0U;
    if (const vchar64::Result<void> validation = ValidateCtmBlockHeaderFields(
            8U,
            header.display_mode,
            CtmBlockDisplayMode::kBitmapMc,
            header.color_method,
            has_tile_system);
        !validation.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            validation.error().code,
            validation.error().detail);
    }

    ParsedCtmBlockHeader parsed_header;
    parsed_header.format_version = 8U;
    parsed_header.header_size = static_cast<qint64>(sizeof(header));
    parsed_header.display_mode = static_cast<CtmBlockDisplayMode>(header.display_mode);
    parsed_header.color_method = header.color_method;
    parsed_header.has_tile_system = has_tile_system;
    parsed_header.has_combined_char_attribs = false;
    parsed_header.bg_colors = {
        header.bg_colors[0],
        header.bg_colors[1],
        header.bg_colors[2],
        header.bg_colors[3],
    };
    parsed_header.proj_colors = {
        header.proj_colors[0],
        header.proj_colors[1],
        header.proj_colors[2],
    };
    return LoadBlockFramedCtm(state, device, parsed_header);
}

// Parses a CharPad Pro CTM v9 project header (including Flexi-Grid settings)
// and delegates block parsing to `LoadBlockFramedCtm`.
[[nodiscard]] vchar64::Result<vchar64::ImportReport> LoadCtm9(State& state, QIODevice& device)
{
    const vchar64::Result<StateImport::CTMHeader9> header_result = ReadCtmFixedHeader<StateImport::CTMHeader9>(device, 9U);
    if (!header_result.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            header_result.error().code,
            header_result.error().detail);
    }
    const StateImport::CTMHeader9& header = header_result.value();

    const bool has_tile_system = (header.keymap_and_flags & 0x01U) != 0U;
    if (const vchar64::Result<void> validation = ValidateCtmBlockHeaderFields(
            9U,
            header.display_mode,
            CtmBlockDisplayMode::kBitmapMc,
            header.color_method,
            has_tile_system);
        !validation.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            validation.error().code,
            validation.error().detail);
    }

    ParsedCtmBlockHeader parsed_header;
    parsed_header.format_version = 9U;
    parsed_header.header_size = static_cast<qint64>(sizeof(header));
    parsed_header.display_mode = static_cast<CtmBlockDisplayMode>(header.display_mode);
    parsed_header.color_method = header.color_method;
    parsed_header.has_tile_system = has_tile_system;
    parsed_header.has_combined_char_attribs = false;
    parsed_header.bg_colors = {
        header.bg_colors[0],
        header.bg_colors[1],
        header.bg_colors[2],
        header.bg_colors[3],
    };
    parsed_header.proj_colors = {
        header.proj_colors[0],
        header.proj_colors[1],
        header.proj_colors[2],
    };
    parsed_header.has_flexi_grid = true;
    parsed_header.flexi_grid_width = qFromLittleEndian<quint16>(header.flexi_grid_width);
    parsed_header.flexi_grid_height = qFromLittleEndian<quint16>(header.flexi_grid_height);
    parsed_header.flexi_grid_config = header.flexi_grid_config;
    return LoadBlockFramedCtm(state, device, parsed_header);
}

} // namespace

vchar64::Result<vchar64::ImportReport> StateImport::loadRaw(State& state, QIODevice& device)
{
    if (!EnsureOpenReadOnly(device)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open raw charset device for reading"));
    }

    const qint64 remaining = device.size() - device.pos();
    if (remaining < 0) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Invalid stream offset in raw charset device"));
    }
    if (remaining == 0) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("Raw charset file is empty (0 bytes)"));
    }

    vchar64::ImportReport report;
    if ((remaining % 8LL) != 0LL) {
        report.warnings.append(
            QStringLiteral("Warning: raw file size (%1 bytes) is not a multiple of 8.")
                .arg(remaining));
    }
    if (remaining > State::CHAR_BUFFER_SIZE) {
        report.warnings.append(
            QStringLiteral("Warning: raw file size (%1 bytes) truncated to 2048 bytes.")
                .arg(remaining));
    }

    const qint64 bytes_to_read = std::min<qint64>(remaining, State::CHAR_BUFFER_SIZE);
    State::CharsetBuffer staged_charset = State::makeDefaultCharsetBuffer(256);
    if (!ReadExactBytes(device, staged_charset.data(), bytes_to_read)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed to read raw charset payload"));
    }

    state.setCharsetBytes(staged_charset.data(), staged_charset.size());
    // Clear stale kerning so raw and PRG charset loads start cleanly.
    state.setFontKerningDirect({ });
    report.bytesRead = bytes_to_read;
    report.container.format = QStringLiteral("raw");
    return vchar64::Result<vchar64::ImportReport>::ok(std::move(report));
}

vchar64::Result<vchar64::ImportReport> StateImport::loadRaw(
    State& state,
    const QString& filename)
{
    return OpenAndParseFile<vchar64::ImportReport>(filename, [&state](QFile& file) {
        return loadRaw(state, file);
    });
}

vchar64::Result<vchar64::ImportReport> StateImport::loadPRG(
    State& state,
    QIODevice& device,
    quint16* out_address)
{
    if (!EnsureOpenReadOnly(device)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open PRG device for reading"));
    }

    const qint64 remaining = device.size() - device.pos();
    // Requires a 2-byte load address plus at least one 8-byte glyph.
    if (remaining < 10LL) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("PRG file is smaller than minimum 10 bytes (%1 bytes)").arg(remaining));
    }

    std::array<uint8_t, 2> address_bytes { };
    if (!ReadExactBytes(device, address_bytes.data(), static_cast<qint64>(address_bytes.size()))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed to read 2-byte PRG load address"));
    }

    const quint16 decoded_address = qFromLittleEndian<quint16>(address_bytes.data());
    vchar64::Result<vchar64::ImportReport> raw_result = loadRaw(state, device);
    if (!raw_result.isOk()) {
        return raw_result;
    }

    if (out_address != nullptr) {
        *out_address = decoded_address;
    }
    raw_result.value().container.format = QStringLiteral("prg");
    raw_result.value().container.prgLoadAddress = decoded_address;
    return raw_result;
}

vchar64::Result<vchar64::ImportReport> StateImport::loadPRG(
    State& state,
    const QString& filename,
    quint16* out_address)
{
    return OpenAndParseFile<vchar64::ImportReport>(filename, [&state, out_address](QFile& file) {
        return loadPRG(state, file, out_address);
    });
}

vchar64::Result<vchar64::ImportReport> StateImport::loadCTM(State& state, QIODevice& device)
{
    if (!EnsureOpenReadOnly(device)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open CTM device for reading"));
    }

    const qint64 start_offset = device.pos();
    const qint64 remaining = device.size() - start_offset;
    if (remaining < static_cast<qint64>(sizeof(CTMHeader6))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("CTM file is smaller than minimum 10-byte header (%1 bytes)").arg(remaining));
    }

    std::array<uint8_t, 4> prefix { };
    if (!ReadExactBytes(device, prefix.data(), static_cast<qint64>(prefix.size()))
        || !device.seek(start_offset)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed to inspect CTM magic prefix"));
    }

    if (prefix[0] != 'C' || prefix[1] != 'T' || prefix[2] != 'M') {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidMagic,
            QStringLiteral("Missing 'CTM' magic header"));
    }

    const uint8_t version = prefix[3];
    vchar64::Result<vchar64::ImportReport> ctm_result = vchar64::Result<vchar64::ImportReport>::err(
        vchar64::ErrorCode::UnsupportedVersion,
        QStringLiteral("Unsupported CTM version %1").arg(version));
    if (version == 4U) {
        ctm_result = LoadCtm4(state, device);
    } else if (version == 5U) {
        ctm_result = LoadCtm5(state, device);
    } else if (version == 6U) {
        ctm_result = LoadCtm6(state, device);
    } else if (version == 7U) {
        ctm_result = LoadCtm7(state, device);
    } else if (version == 8U || version == kCtm8PrototypeVersion) {
        ctm_result = LoadCtm8(state, device);
    } else if (version == 9U) {
        ctm_result = LoadCtm9(state, device);
    }

    if (ctm_result.isOk()) {
        ctm_result.value().container.format = QStringLiteral("ctm");
        ctm_result.value().container.formatVersion = version;
    }
    return ctm_result;
}

vchar64::Result<vchar64::ImportReport> StateImport::loadCTM(
    State& state,
    const QString& filename)
{
    return OpenAndParseFile<vchar64::ImportReport>(filename, [&state](QFile& file) {
        return loadCTM(state, file);
    });
}

vchar64::Result<vchar64::ImportReport> StateImport::loadVChar64(State& state, QIODevice& device)
{
    if (!EnsureOpenReadOnly(device)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open VChar64 project device for reading"));
    }

    if (!device.isSequential()) {
        const qint64 remaining = device.size() - device.pos();
        if (remaining < static_cast<qint64>(sizeof(VChar64Header))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileTooSmall,
                QStringLiteral("VChar64 file smaller than 32-byte header (%1 bytes)").arg(remaining));
        }
    }

    VChar64Header header { };
    if (!ReadExactBytes(device, &header, static_cast<qint64>(sizeof(header)))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed to read VChar64 header"));
    }

    if (std::memcmp(header.id, "VChar", 5) != 0) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidMagic,
            QStringLiteral("Missing 'VChar' magic header"));
    }

    if (header.version < 1U || header.version > 6U) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::UnsupportedVersion,
            QStringLiteral("Unsupported VChar64 version %1").arg(header.version));
    }

    const uint8_t max_vic_res = (header.version >= 6U)
        ? static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR)
        : static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR);
    if (header.version >= 4U && header.vic_res > max_vic_res) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("Invalid VChar64 character mode %1").arg(header.vic_res));
    }

    const State::CharacterMode target_mode = (header.version >= 4U)
        ? static_cast<State::CharacterMode>(header.vic_res)
        : ((header.vic_res != 0U) ? State::CHARACTER_MODE_MULTICOLOR : State::CHARACTER_MODE_HIRES);
    const bool is_v6 = (header.version >= 6U);
    const bool is_bitmap_target = State::isBitmapMode(target_mode);

    // Legacy v1..v4 files ignore byte 31 (num_maps) and always contain 1 map.
    uint8_t num_maps = 1U;
    if (header.version >= 5U) {
        if (header.num_maps == 0U) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Invalid VChar64 map count 0 in v%1 header").arg(header.version));
        }
        num_maps = header.num_maps;
    }

    const int num_chars = static_cast<int>(qFromLittleEndian<quint16>(header.num_chars));
    const int max_chars = is_v6 ? State::maxChars(target_mode) : 256;
    if (is_v6 && num_chars < 1) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("Invalid VChar64 v6 num_chars %1").arg(num_chars));
    }
    const int effective_chars = (is_v6 && is_bitmap_target)
        ? std::clamp(num_chars, 1, max_chars)
        : 256;
    const int max_allowed_tiles = is_v6
        ? State::maxAllowedTiles(target_mode)
        : State::kMaxArbitraryTiles;

    const int tile_width = static_cast<int>(header.tile_width);
    const int tile_height = static_cast<int>(header.tile_height);
    const int interleaved = (header.char_interleaved == 0U && tile_width == 1 && tile_height == 1)
        ? 1
        : static_cast<int>(header.char_interleaved);
    if (tile_width < 1 || tile_width > State::MAX_TILE_WIDTH
        || tile_height < 1 || tile_height > State::MAX_TILE_HEIGHT
        || (tile_width * tile_height) > State::kMaxTileArea
        || interleaved < 1 || interleaved > State::kMaxInterleaved) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Invalid VChar64 tile properties %1x%2 (interleaved=%3)")
                .arg(tile_width)
                .arg(tile_height)
                .arg(header.char_interleaved));
    }

    vchar64::ImportReport report;
    qint64 bytes_consumed = static_cast<qint64>(sizeof(header));

    State::TileLayoutMode staged_layout_mode = State::TILE_LAYOUT_FORMULA;
    uint8_t v5_map_cell_width = 1U;
    uint8_t v6_tile_table_cell_width = 1U;
    bool v6_has_screen_colors = false;
    uint8_t v6_flags = 0U;
    bool v6_has_metadata_chunks = false;
    bool v6_variable_map_sizes = false;
    bool v6_per_map_screen_colors = false;
    uint16_t v6_address_screen_colors = 0x4C00U;
    int v5_num_tiles = std::max(1, effective_chars / (tile_width * tile_height));
    int v5_colors_count = State::kLegacyTileColorsCount;
    uint16_t v5_address_tiles = 0x4800U;
    State::MapExportWidth v5_map_export_width = State::MapExportWidth::kAuto;

    if (header.version >= 5U) {
        if (!HasRemainingBytes(device, static_cast<uint64_t>(sizeof(VChar64V5ExtHeader)))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileTooSmall,
                QStringLiteral("VChar64 v%1 file truncated before 16-byte extension header")
                    .arg(header.version));
        }

        VChar64V5ExtHeader ext_header { };
        if (!ReadExactBytes(device, &ext_header, static_cast<qint64>(sizeof(ext_header)))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Failed to read VChar64 v%1 extension header").arg(header.version));
        }
        bytes_consumed += static_cast<qint64>(sizeof(ext_header));

        const uint8_t max_layout_mode = (header.version >= 6U)
            ? static_cast<uint8_t>(State::TILE_LAYOUT_FORMULA_SHEET)
            : static_cast<uint8_t>(State::TILE_LAYOUT_ARBITRARY);
        if (ext_header.tile_layout_mode > max_layout_mode) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Invalid VChar64 v%1 tile_layout_mode %2")
                    .arg(header.version)
                    .arg(ext_header.tile_layout_mode));
        }
        staged_layout_mode = static_cast<State::TileLayoutMode>(ext_header.tile_layout_mode);

        if (ext_header.map_cell_width != 1U && ext_header.map_cell_width != 2U) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Invalid VChar64 v%1 map_cell_width %2")
                    .arg(header.version)
                    .arg(ext_header.map_cell_width));
        }
        v5_map_cell_width = ext_header.map_cell_width;

        v5_num_tiles = static_cast<int>(qFromLittleEndian<quint16>(ext_header.num_tiles));
        if (v5_num_tiles < 1 || v5_num_tiles > max_allowed_tiles) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Invalid VChar64 v%1 num_tiles %2")
                    .arg(header.version)
                    .arg(v5_num_tiles));
        }
        if (staged_layout_mode == State::TILE_LAYOUT_FORMULA
            || staged_layout_mode == State::TILE_LAYOUT_FORMULA_SHEET) {
            if (is_bitmap_target && staged_layout_mode == State::TILE_LAYOUT_FORMULA_SHEET) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::HeaderOutOfBounds,
                    QStringLiteral("VChar64 v%1 2D Sheet tile layout is not supported in Bitmap modes")
                        .arg(header.version));
            }
            if (staged_layout_mode == State::TILE_LAYOUT_FORMULA_SHEET && interleaved < tile_width) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::HeaderOutOfBounds,
                    QStringLiteral("Invalid VChar64 v%1 2D Sheet row stride %2 (must be >= tile width %3)")
                        .arg(header.version)
                        .arg(interleaved)
                        .arg(tile_width));
            }
            const State::TileProperties formula_properties {
                QSize(tile_width, tile_height),
                interleaved,
                staged_layout_mode,
                0
            };
            const int expected_formula_tiles = State::formulaMaxTiles(formula_properties, effective_chars);
            if (v5_num_tiles != expected_formula_tiles) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::HeaderOutOfBounds,
                    QStringLiteral("Mismatched VChar64 v%1 Formulaic num_tiles %2 (expected %3)")
                        .arg(header.version)
                        .arg(v5_num_tiles)
                        .arg(expected_formula_tiles));
            }
        } else if (interleaved != 1) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Arbitrary VChar64 v%1 layout requires char_interleaved == 1")
                    .arg(header.version));
        }
        if (v5_num_tiles > 256 && v5_map_cell_width == 1U) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("VChar64 v%1 file with %2 tiles requires 16-bit map cells")
                    .arg(header.version)
                    .arg(v5_num_tiles));
        }

        v5_colors_count = static_cast<int>(qFromLittleEndian<quint16>(ext_header.colors_count));
        if (v5_colors_count < 1 || v5_colors_count > max_allowed_tiles) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Invalid VChar64 v%1 colors_count %2")
                    .arg(header.version)
                    .arg(v5_colors_count));
        }

        v5_address_tiles = qFromLittleEndian<quint16>(ext_header.address_tiles);
        if (ext_header.map_export_width > static_cast<uint8_t>(State::MapExportWidth::k16Bit)) {
            report.warnings.append(
                QStringLiteral("Clamped unrecognized VChar64 map_export_width (%1) to Auto.")
                    .arg(ext_header.map_export_width));
            v5_map_export_width = State::MapExportWidth::kAuto;
        } else {
            v5_map_export_width = static_cast<State::MapExportWidth>(ext_header.map_export_width);
        }

        if (is_v6) {
            if (ext_header.reserved[0] != 1U && ext_header.reserved[0] != 2U) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::HeaderOutOfBounds,
                    QStringLiteral("Invalid VChar64 v6 tile_table_cell_width %1")
                        .arg(ext_header.reserved[0]));
            }
            if (ext_header.reserved[1] > 1U) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::HeaderOutOfBounds,
                    QStringLiteral("Invalid VChar64 v6 has_screen_colors flag %1")
                        .arg(ext_header.reserved[1]));
            }
            v6_tile_table_cell_width = ext_header.reserved[0];
            v6_has_screen_colors = (ext_header.reserved[1] == 1U);
            v6_address_screen_colors = qFromLittleEndian<quint16>(&ext_header.reserved[2]);
            v6_flags = ext_header.reserved[4];
            v6_has_metadata_chunks = (v6_flags & kV6FlagHasMetadataChunks) != 0U;
            v6_variable_map_sizes = (v6_flags & kV6FlagVariableMapSizes) != 0U;
            v6_per_map_screen_colors = (v6_flags & kV6FlagPerMapScreenColors) != 0U;
        }
    }

    State::CharsetBuffer staged_charset { };
    if (!ReadClampedCharset(
            device,
            num_chars,
            staged_charset,
            report,
            bytes_consumed,
            max_chars,
            is_v6 && is_bitmap_target)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated VChar64 charset payload"));
    }

    State::ForegroundColorMode staged_foreground_mode = State::FOREGROUND_COLOR_GLOBAL;
    const int color_buffer_capacity = std::max(max_allowed_tiles, v5_colors_count);
    State::TileColorsBuffer staged_colors = State::makeDefaultTileColorsBuffer(color_buffer_capacity);
    State::TileScreenColorsBuffer staged_tile_screen_colors = State::makeDefaultTileScreenColorsBuffer(color_buffer_capacity);
    QSize staged_map_size(40, 25);
    std::vector<QSize> staged_map_sizes;
    std::vector<State::MapBuffer> staged_maps;
    std::vector<State::ColorMapBuffer> staged_color_maps;
    std::vector<State::ScreenColorMapBuffer> staged_screen_color_maps;
    std::vector<uint16_t> staged_tile_table;
    // Initialize v1 maps fresh with space ($20) clamped to the tile budget so
    // high Arbitrary or out-of-range cells never leak or disagree with preview.
    const uint16_t v1_default_fill = static_cast<uint16_t>(
        std::min<int>(0x20, std::max(0, v5_num_tiles - 1)));
    staged_maps.emplace_back(State::MapBuffer(40U * 25U, v1_default_fill));

    if (header.version >= 2U) {
        const uint8_t max_color_mode = is_v6 ? 3U : ((header.version >= 5U) ? 2U : 1U);
        if (header.color_mode > max_color_mode) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Invalid VChar64 color mode %1").arg(header.color_mode));
        }
        if (header.color_mode == 3U) {
            staged_foreground_mode = State::FOREGROUND_COLOR_PER_CHAR_DEF;
        } else if (header.color_mode == 2U) {
            staged_foreground_mode = State::FOREGROUND_COLOR_PER_CHAR;
        } else if (header.color_mode == 1U) {
            staged_foreground_mode = State::FOREGROUND_COLOR_PER_TILE;
        } else {
            staged_foreground_mode = State::FOREGROUND_COLOR_GLOBAL;
        }

        const int map_width = static_cast<int>(qFromLittleEndian<quint16>(header.map_width));
        const int map_height = static_cast<int>(qFromLittleEndian<quint16>(header.map_height));
        if (map_width < 1 || map_width > State::kMaxMapDim
            || map_height < 1 || map_height > State::kMaxMapDim) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Invalid VChar64 map dimensions %1x%2")
                    .arg(map_width)
                    .arg(map_height));
        }

        const uint64_t map_cell_count = static_cast<uint64_t>(map_width) * static_cast<uint64_t>(map_height);
        if (map_cell_count > static_cast<uint64_t>(State::kMaxMapCells)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("VChar64 map cell count exceeds maximum"));
        }

        const uint64_t total_map_cells = static_cast<uint64_t>(num_maps) * map_cell_count;
        if (!v6_variable_map_sizes && total_map_cells > static_cast<uint64_t>(State::kMaxTotalMapCells)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("VChar64 aggregate map cell count exceeds maximum"));
        }

        const int colors_to_read = (header.version >= 5U)
            ? v5_colors_count
            : State::kLegacyTileColorsCount;
        if (!ReadExactBytes(device, staged_colors.data(), static_cast<qint64>(colors_to_read))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated VChar64 tile colors payload"));
        }
        bytes_consumed += static_cast<qint64>(colors_to_read);
        for (int i = 0; i < colors_to_read; ++i) {
            staged_colors[static_cast<size_t>(i)] &= 0x0FU;
        }

        const uint64_t tile_table_entries = (header.version >= 5U && staged_layout_mode == State::TILE_LAYOUT_ARBITRARY)
            ? (static_cast<uint64_t>(v5_num_tiles)
                  * static_cast<uint64_t>(tile_width)
                  * static_cast<uint64_t>(tile_height))
            : 0ULL;
        const uint64_t tile_table_bytes = tile_table_entries
            * static_cast<uint64_t>(v6_tile_table_cell_width);
        const bool read_dense_screen_color_maps = v6_has_screen_colors && !v6_per_map_screen_colors;
        const uint64_t screen_colors_bytes = v6_has_screen_colors
            ? (static_cast<uint64_t>(v5_colors_count)
                  + (read_dense_screen_color_maps ? total_map_cells : uint64_t { 0U }))
            : uint64_t { 0U };

        // Verify remaining device bytes before allocating staged_tile_table,
        // staged_maps, staged_color_maps, or staged_screen_color_maps so a
        // crafted header cannot trigger multi-gigabyte allocations. For v6
        // variable-size maps, check only the fixed tile-table and per-map
        // dimension table bytes here, then re-verify exact map and screen-color
        // bytes once the per-map dimensions have been read.
        const uint64_t required_payload_bytes = v6_variable_map_sizes
            ? (tile_table_bytes + static_cast<uint64_t>(num_maps) * 4ULL)
            : ((header.version >= 5U)
                      ? (tile_table_bytes
                            + (static_cast<uint64_t>(v5_map_cell_width) + 1ULL) * total_map_cells
                            + screen_colors_bytes)
                      : total_map_cells);
        if (!HasRemainingBytes(device, required_payload_bytes)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated VChar64 map, tile-table, or screen-color payload"));
        }

        if (tile_table_entries > 0ULL) {
            staged_tile_table.resize(static_cast<size_t>(tile_table_entries), uint16_t { 0U });
            size_t clamped_tile_chars = 0U;
            const uint16_t max_valid_char = static_cast<uint16_t>(effective_chars - 1);
            if (v6_tile_table_cell_width == 2U) {
                if (!ReadExactBytes(device, staged_tile_table.data(), static_cast<qint64>(tile_table_bytes))) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Truncated VChar64 16-bit arbitrary tile table"));
                }
                for (uint16_t& char_index : staged_tile_table) {
                    char_index = qFromLittleEndian<quint16>(char_index);
                    if (char_index > max_valid_char) {
                        char_index = max_valid_char;
                        ++clamped_tile_chars;
                    }
                }
            } else {
                std::vector<uint8_t> raw_table(static_cast<size_t>(tile_table_entries), 0U);
                if (!ReadExactBytes(device, raw_table.data(), static_cast<qint64>(tile_table_entries))) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Truncated VChar64 arbitrary tile table"));
                }
                for (size_t entry_index = 0U; entry_index < static_cast<size_t>(tile_table_entries); ++entry_index) {
                    uint16_t char_index = raw_table[entry_index];
                    if (char_index > max_valid_char) {
                        char_index = max_valid_char;
                        ++clamped_tile_chars;
                    }
                    staged_tile_table[entry_index] = char_index;
                }
            }
            bytes_consumed += static_cast<qint64>(tile_table_bytes);
            if (clamped_tile_chars > 0U) {
                report.warnings.append(
                    QStringLiteral("Clamped %1 VChar64 tile sub-char index(es) exceeding %2.")
                        .arg(clamped_tile_chars)
                        .arg(max_valid_char));
            }
        }

        staged_map_size = QSize(map_width, map_height);
        staged_map_sizes.assign(static_cast<size_t>(num_maps), staged_map_size);
        if (v6_variable_map_sizes) {
            uint64_t variable_total_cells = 0ULL;
            for (uint8_t map_index = 0U; map_index < num_maps; ++map_index) {
                std::array<uint8_t, 4> raw_dimensions { };
                if (!ReadExactBytes(device, raw_dimensions.data(), 4)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Truncated VChar64 v6 per-map dimension table"));
                }
                bytes_consumed += 4;
                const int current_map_width = static_cast<int>(qFromLittleEndian<quint16>(raw_dimensions.data()));
                const int current_map_height = static_cast<int>(qFromLittleEndian<quint16>(raw_dimensions.data() + 2));
                if (current_map_width < 1 || current_map_width > State::kMaxMapDim
                    || current_map_height < 1 || current_map_height > State::kMaxMapDim) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::InvalidDimensions,
                        QStringLiteral("Invalid VChar64 v6 per-map dimensions %1x%2")
                            .arg(current_map_width)
                            .arg(current_map_height));
                }
                const uint64_t cells = static_cast<uint64_t>(current_map_width)
                    * static_cast<uint64_t>(current_map_height);
                variable_total_cells += cells;
                if (cells > static_cast<uint64_t>(State::kMaxMapCells)
                    || variable_total_cells > static_cast<uint64_t>(State::kMaxTotalMapCells)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::InvalidDimensions,
                        QStringLiteral("VChar64 v6 variable map cell count exceeds maximum"));
                }
                staged_map_sizes[static_cast<size_t>(map_index)] = QSize(current_map_width, current_map_height);
            }
            staged_map_size = staged_map_sizes[0];
            const uint64_t variable_screen_colors_bytes = v6_has_screen_colors
                ? (static_cast<uint64_t>(v5_colors_count)
                      + (read_dense_screen_color_maps ? variable_total_cells : uint64_t { 0U }))
                : uint64_t { 0U };
            const uint64_t required_variable_payload = (static_cast<uint64_t>(v5_map_cell_width) + 1ULL)
                    * variable_total_cells
                + variable_screen_colors_bytes;
            if (!HasRemainingBytes(device, required_variable_payload)) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated VChar64 v6 variable-size map or screen-color payload"));
            }
        }

        staged_maps.clear();
        staged_maps.reserve(static_cast<size_t>(num_maps));
        const bool is_16bit_map = (header.version >= 5U && v5_map_cell_width == 2U);
        // Defer map cell clamping on all v6 files until trailing
        // `BNKS`/`MBNK`/`RBNK`/`ROOM` chunks are parsed so each cell can be
        // clamped in place against its resolved bank tile limit.
        const bool clamp_to_num_tiles = (header.version < 6U);
        size_t clamped_map_cells = 0U;

        for (uint8_t map_index = 0U; map_index < num_maps; ++map_index) {
            const QSize current_map_size = staged_map_sizes[static_cast<size_t>(map_index)];
            const size_t per_map_cells = static_cast<size_t>(current_map_size.width())
                * static_cast<size_t>(current_map_size.height());
            const qint64 per_map_byte_count = static_cast<qint64>(per_map_cells);
            if (is_16bit_map) {
                State::MapBuffer decoded_map(per_map_cells, uint16_t { 0U });
                const qint64 per_map_word_bytes = static_cast<qint64>(per_map_cells * sizeof(uint16_t));
                if (!ReadExactBytes(device, decoded_map.data(), per_map_word_bytes)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Truncated VChar64 16-bit map payload"));
                }
                for (uint16_t& tile_index : decoded_map) {
                    tile_index = qFromLittleEndian<quint16>(tile_index);
                    if (clamp_to_num_tiles && tile_index >= static_cast<uint16_t>(v5_num_tiles)) {
                        tile_index = static_cast<uint16_t>(v5_num_tiles - 1);
                        ++clamped_map_cells;
                    }
                }
                staged_maps.push_back(std::move(decoded_map));
                bytes_consumed += per_map_word_bytes;
            } else {
                std::vector<uint8_t> raw_map(per_map_cells, 0U);
                if (!ReadExactBytes(device, raw_map.data(), per_map_byte_count)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Truncated VChar64 map payload"));
                }
                State::MapBuffer decoded_map(raw_map.begin(), raw_map.end());
                if (clamp_to_num_tiles) {
                    for (uint16_t& tile_index : decoded_map) {
                        if (tile_index >= static_cast<uint16_t>(v5_num_tiles)) {
                            tile_index = static_cast<uint16_t>(v5_num_tiles - 1);
                            ++clamped_map_cells;
                        }
                    }
                }
                staged_maps.push_back(std::move(decoded_map));
                bytes_consumed += per_map_byte_count;
            }
        }
        if (clamped_map_cells > 0U) {
            report.warnings.append(
                QStringLiteral("Clamped %1 VChar64 v%2 map cell(s) exceeding tile count %3.")
                    .arg(clamped_map_cells)
                    .arg(header.version)
                    .arg(v5_num_tiles));
        }

        if (header.version >= 5U) {
            staged_color_maps.reserve(static_cast<size_t>(num_maps));
            for (uint8_t map_index = 0U; map_index < num_maps; ++map_index) {
                const QSize current_map_size = staged_map_sizes[static_cast<size_t>(map_index)];
                const size_t per_map_cells = static_cast<size_t>(current_map_size.width())
                    * static_cast<size_t>(current_map_size.height());
                const qint64 per_map_byte_count = static_cast<qint64>(per_map_cells);
                State::ColorMapBuffer color_map_buffer(per_map_cells, 0U);
                if (!ReadExactBytes(device, color_map_buffer.data(), per_map_byte_count)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Truncated VChar64 color map payload"));
                }
                for (uint8_t& color_entry : color_map_buffer) {
                    color_entry &= 0x0FU;
                }
                staged_color_maps.push_back(std::move(color_map_buffer));
                bytes_consumed += per_map_byte_count;
            }
        }

        if (v6_has_screen_colors) {
            if (!ReadExactBytes(
                    device,
                    staged_tile_screen_colors.data(),
                    static_cast<qint64>(v5_colors_count))) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated VChar64 v6 tile screen-colors payload"));
            }
            bytes_consumed += static_cast<qint64>(v5_colors_count);

            // Skip dense primary Screen RAM planes when kV6FlagPerMapScreenColors
            // is set; sparse per-map planes are reconciled later from "MSCR"
            // once "BNKS" and "MBNK" establish every map's bank mode.
            if (read_dense_screen_color_maps) {
                staged_screen_color_maps.reserve(static_cast<size_t>(num_maps));
                for (uint8_t map_index = 0U; map_index < num_maps; ++map_index) {
                    const QSize current_map_size = staged_map_sizes[static_cast<size_t>(map_index)];
                    const size_t per_map_cells = static_cast<size_t>(current_map_size.width())
                        * static_cast<size_t>(current_map_size.height());
                    const qint64 per_map_byte_count = static_cast<qint64>(per_map_cells);
                    State::ScreenColorMapBuffer screen_color_map_buffer(per_map_cells, State::kDefaultScreenColor);
                    if (!ReadExactBytes(device, screen_color_map_buffer.data(), per_map_byte_count)) {
                        return vchar64::Result<vchar64::ImportReport>::err(
                            vchar64::ErrorCode::FileReadFailed,
                            QStringLiteral("Truncated VChar64 v6 screen-color map payload"));
                    }
                    staged_screen_color_maps.push_back(std::move(screen_color_map_buffer));
                    bytes_consumed += per_map_byte_count;
                }
            }
        }
    }

    std::vector<QString> staged_map_names;
    bool has_staged_kerning_chunk = false;
    ParsedKerningChunk staged_kerning_chunk;
    bool has_staged_char_colors_chunk = false;
    ParsedCharColorsChunk staged_char_colors_chunk;
    bool has_staged_char_materials_chunk = false;
    ParsedCharMaterialsChunk staged_char_materials_chunk;
    bool has_staged_tile_tags_chunk = false;
    ParsedTileTagsChunk staged_tile_tags_chunk;
    bool has_staged_tile_names_chunk = false;
    std::vector<QString> staged_tile_names;
    bool has_staged_material_palette_chunk = false;
    vchar64::MaterialPalette staged_material_palette;
    bool has_staged_terrain_sets_chunk = false;
    std::vector<vchar64::TerrainSet> staged_terrain_sets;
    bool has_staged_entities_chunk = false;
    std::vector<vchar64::EntityType> staged_entity_types;
    std::vector<vchar64::MapEntityLayer> staged_entity_layers;
    bool has_staged_map_color_overrides_chunk = false;
    std::vector<State::MapColorOverride> staged_map_color_overrides;
    bool has_staged_room_color_overrides_chunk = false;
    std::vector<State::RoomColorMap> staged_room_color_overrides;
    bool has_staged_room_grid_chunk = false;
    State::RoomGridConfig staged_room_grid;
    bool has_staged_export_options_chunk = false;
    ParsedExtendedExportOptionsChunk staged_export_options;
    bool has_staged_animations_chunk = false;
    vchar64::AnimationSet staged_animations;
    bool has_staged_hardware_profile_chunk = false;
    vchar64::HardwarePlatform staged_hardware_platform = vchar64::HardwarePlatform::kC64VicII;
    bool has_staged_key_map_chunk = false;
    vchar64::KeyMapConfig staged_key_map;
    bool has_staged_banks_chunk = false;
    std::vector<State::CharsetBank> staged_banks;
    bool has_staged_map_banks_chunk = false;
    std::vector<int> staged_map_banks;
    bool has_staged_room_banks_chunk = false;
    std::vector<State::RoomBankMap> staged_room_banks;
    bool has_staged_mscr_chunk = false;
    ParsedMapScreenColorsChunk staged_mscr_chunk;
    if (v6_has_metadata_chunks) {
        size_t metadata_chunk_count = 0U;
        size_t unrecognized_chunk_count = 0U;
        while (!device.atEnd()) {
            ++metadata_chunk_count;
            if (metadata_chunk_count > StateImport::kMaxMetadataChunks) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::HeaderOutOfBounds,
                    QStringLiteral("VChar64 v6 metadata chunk count exceeds maximum limit (%1)")
                        .arg(StateImport::kMaxMetadataChunks));
            }
            std::array<char, 8> chunk_header { };
            if (!ReadExactBytes(device, chunk_header.data(), 8)) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated VChar64 v6 metadata chunk header"));
            }
            const std::string_view chunk_fourcc(chunk_header.data(), 4U);
            const quint32 chunk_length = qFromLittleEndian<quint32>(
                reinterpret_cast<const uchar*>(chunk_header.data() + 4));
            const uint32_t max_chunk_bytes = StateImport::maxMetadataChunkBytes(chunk_fourcc);
            if (chunk_length > max_chunk_bytes) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::HeaderOutOfBounds,
                    QStringLiteral("VChar64 v6 metadata chunk exceeds maximum size (%1 bytes)")
                        .arg(chunk_length));
            }
            if (!HasRemainingBytes(device, static_cast<uint64_t>(chunk_length))) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated VChar64 v6 metadata chunk payload"));
            }
            QByteArray chunk_payload(static_cast<qsizetype>(chunk_length), '\0');
            if (chunk_length > 0U
                && !ReadExactBytes(device, chunk_payload.data(), static_cast<qint64>(chunk_length))) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated VChar64 v6 metadata chunk payload"));
            }
            bytes_consumed += 8 + static_cast<qint64>(chunk_length);
            bool chunk_recognized = true;

            if (std::memcmp(chunk_header.data(), "MNAM", 4) == 0) {
                if (!ParseMapNamesChunk(chunk_payload, static_cast<int>(num_maps), &staged_map_names)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 MNAM metadata chunk"));
                }
            } else if (std::memcmp(chunk_header.data(), "KERN", 4) == 0) {
                // Trailing chunks may precede "BNKS", so decode KERN/TRRN/ANIM
                // using maximum cross-mode bounds and validate exact per-bank
                // maxima after "BNKS" is parsed (before mutating `state`).
                if (!ParseFontKerningChunk(
                        chunk_payload,
                        State::kMaxBitmapTiles,
                        State::MAX_TILE_WIDTH * 8,
                        &staged_kerning_chunk)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 KERN metadata chunk"));
                }
                has_staged_kerning_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "CHCL", 4) == 0) {
                if (!ParseCharColorsChunk(
                        chunk_payload,
                        effective_chars,
                        &staged_char_colors_chunk)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 CHCL metadata chunk"));
                }
                has_staged_char_colors_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "CHMT", 4) == 0) {
                if (!ParseCharMaterialsChunk(
                        chunk_payload,
                        effective_chars,
                        &staged_char_materials_chunk)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 CHMT metadata chunk"));
                }
                has_staged_char_materials_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "TLTG", 4) == 0) {
                if (!ParseTileTagsChunk(
                        chunk_payload,
                        v5_num_tiles,
                        &staged_tile_tags_chunk)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 TLTG metadata chunk"));
                }
                has_staged_tile_tags_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "TLNM", 4) == 0) {
                if (!ParseTileNamesChunk(
                        chunk_payload,
                        v5_num_tiles,
                        &staged_tile_names)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 TLNM metadata chunk"));
                }
                has_staged_tile_names_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "MTNM", 4) == 0) {
                if (!vchar64::MaterialPalette::deserializeChunk(
                        chunk_payload,
                        &staged_material_palette)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 MTNM metadata chunk"));
                }
                has_staged_material_palette_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "TRRN", 4) == 0) {
                if (!vchar64::DeserializeTerrainSetsChunk(
                        chunk_payload,
                        State::kMaxBitmapTiles,
                        &staged_terrain_sets)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 TRRN metadata chunk"));
                }
                has_staged_terrain_sets_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "ENTY", 4) == 0) {
                if (!vchar64::DeserializeEntityLayerChunk(
                        chunk_payload,
                        static_cast<size_t>(num_maps),
                        &staged_entity_types,
                        &staged_entity_layers)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 ENTY metadata chunk"));
                }
                has_staged_entities_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "MCOL", 4) == 0) {
                if (!ParseMapColorOverridesChunk(
                        chunk_payload,
                        static_cast<size_t>(num_maps),
                        &staged_map_color_overrides)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 MCOL metadata chunk"));
                }
                has_staged_map_color_overrides_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "RCOL", 4) == 0) {
                if (!ParseRoomColorOverridesChunk(
                        chunk_payload,
                        static_cast<size_t>(num_maps),
                        &staged_room_color_overrides)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 RCOL metadata chunk"));
                }
                has_staged_room_color_overrides_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "ROOM", 4) == 0) {
                if (!ParseRoomGridChunk(chunk_payload, &staged_room_grid)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 ROOM metadata chunk"));
                }
                has_staged_room_grid_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "XOPT", 4) == 0) {
                if (!ParseExtendedExportOptionsChunk(chunk_payload, &staged_export_options)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 XOPT metadata chunk"));
                }
                has_staged_export_options_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "ANIM", 4) == 0) {
                if (!vchar64::DeserializeAnimationChunk(
                        chunk_payload,
                        &staged_animations,
                        State::kMaxBitmapTiles,
                        State::kMaxBitmapChars)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 ANIM metadata chunk"));
                }
                has_staged_animations_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "HWP0", 4) == 0) {
                if (!vchar64::DeserializeHardwareProfileChunk(
                        chunk_payload,
                        &staged_hardware_platform)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 HWP0 metadata chunk"));
                }
                has_staged_hardware_profile_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "KMAP", 4) == 0) {
                if (!vchar64::DeserializeKeyMapChunk(chunk_payload, &staged_key_map)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 KMAP metadata chunk"));
                }
                has_staged_key_map_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "BNKS", 4) == 0) {
                if (!ParseCharsetBanksChunk(chunk_payload, &staged_banks)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 BNKS metadata chunk"));
                }
                has_staged_banks_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "MBNK", 4) == 0) {
                if (!ParseMapBanksChunk(
                        chunk_payload,
                        static_cast<size_t>(num_maps),
                        &staged_map_banks)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 MBNK metadata chunk"));
                }
                has_staged_map_banks_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "RBNK", 4) == 0) {
                if (!ParseRoomBanksChunk(
                        chunk_payload,
                        static_cast<size_t>(num_maps),
                        &staged_room_banks)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 RBNK metadata chunk"));
                }
                has_staged_room_banks_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "MSCR", 4) == 0) {
                if (!ParseMapScreenColorsChunk(
                        chunk_payload,
                        staged_map_sizes,
                        &staged_mscr_chunk)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 MSCR metadata chunk"));
                }
                has_staged_mscr_chunk = true;
            } else {
                chunk_recognized = false;
                ++unrecognized_chunk_count;
            }
            report.container.chunks.push_back(vchar64::MetadataChunkInfo {
                QString::fromLatin1(chunk_header.data(), 4),
                chunk_length,
                chunk_recognized,
            });
        }
        if (unrecognized_chunk_count == 1U) {
            report.warnings.append(
                QStringLiteral("Skipped unrecognized VChar64 v6 metadata chunk."));
        } else if (unrecognized_chunk_count > 1U) {
            report.warnings.append(
                QStringLiteral("Skipped %1 unrecognized VChar64 v6 metadata chunks.")
                    .arg(unrecognized_chunk_count));
        }
    }

    const int staged_bank_count = has_staged_banks_chunk
        ? static_cast<int>(staged_banks.size())
        : 1;
    const auto staged_bank_mode = [&](int bank_index) -> State::CharacterMode {
        if (bank_index <= 0 || bank_index >= staged_bank_count) {
            return target_mode;
        }
        return staged_banks[static_cast<size_t>(bank_index)].characterMode;
    };
    const auto staged_bank_fg_mode = [&](int bank_index) -> State::ForegroundColorMode {
        if (bank_index <= 0 || bank_index >= staged_bank_count) {
            return staged_foreground_mode;
        }
        return staged_banks[static_cast<size_t>(bank_index)].foregroundColorMode;
    };
    const auto staged_bank_tile_size = [&](int bank_index) -> QSize {
        if (bank_index <= 0 || bank_index >= staged_bank_count) {
            return QSize(tile_width, tile_height);
        }
        return staged_banks[static_cast<size_t>(bank_index)].tileProperties.size;
    };
    const auto staged_bank_tile_count = [&](int bank_index) -> int {
        if (bank_index <= 0 || bank_index >= staged_bank_count) {
            return v5_num_tiles;
        }
        const State::CharsetBank& bank = staged_banks[static_cast<size_t>(bank_index)];
        if (bank.tileProperties.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
            return std::clamp(
                bank.tileProperties.tileCount,
                1,
                State::maxAllowedTiles(bank.characterMode));
        }
        const int bank_chars = State::isBitmapMode(bank.characterMode)
            ? std::max(1, static_cast<int>(bank.charset.size() / 8U))
            : 256;
        return State::formulaMaxTiles(bank.tileProperties, bank_chars);
    };

    // Validate staged "KERN" glyph count and pixel width against the exact
    // maxima across all loaded banks before mutating `state` so single-bank
    // out-of-range payloads remain rejected.
    if (has_staged_kerning_chunk && staged_kerning_chunk.table.enabled) {
        int max_tiles_across_banks = v5_num_tiles;
        int max_tile_width_across_banks = tile_width;
        for (int bank_index = 1; bank_index < staged_bank_count; ++bank_index) {
            max_tiles_across_banks = std::max(
                max_tiles_across_banks,
                staged_bank_tile_count(bank_index));
            max_tile_width_across_banks = std::max(
                max_tile_width_across_banks,
                staged_bank_tile_size(bank_index).width());
        }
        if (static_cast<int>(staged_kerning_chunk.raw_glyph_count) > max_tiles_across_banks) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Malformed VChar64 v6 KERN metadata chunk"));
        }
        staged_kerning_chunk.table.normalize(
            max_tiles_across_banks,
            max_tile_width_across_banks * 8);
    }

    // Reconcile per-map Bitmap Screen RAM color planes from "MSCR" and any
    // primary-body planes against each map's resolved default bank mode so
    // non-Bitmap maps never pass non-empty screen-color planes into `State`
    // (including single-bank v6 files with no trailing metadata chunks).
    if (is_v6) {
        if (!is_bitmap_target && v6_has_screen_colors) {
            staged_tile_screen_colors.clear();
        }
        bool any_staged_bank_is_bitmap = is_bitmap_target;
        for (int bank_index = 1; bank_index < staged_bank_count; ++bank_index) {
            if (State::isBitmapMode(staged_bank_mode(bank_index))) {
                any_staged_bank_is_bitmap = true;
                break;
            }
        }
        if (v6_per_map_screen_colors
            || has_staged_mscr_chunk
            || !staged_screen_color_maps.empty()
            || (staged_bank_count > 1 && any_staged_bank_is_bitmap)) {
            std::vector<State::ScreenColorMapBuffer> reconciled_screen_maps(static_cast<size_t>(num_maps));
            size_t missing_mscr_maps = 0U;
            size_t unexpected_mscr_maps = 0U;
            size_t unexpected_dense_screen_maps = 0U;
            for (size_t map_index = 0U; map_index < static_cast<size_t>(num_maps); ++map_index) {
                const int map_bank = (staged_bank_count > 1
                                         && has_staged_map_banks_chunk
                                         && map_index < staged_map_banks.size())
                    ? std::clamp(staged_map_banks[map_index], 0, staged_bank_count - 1)
                    : 0;
                const bool map_is_bitmap = State::isBitmapMode(staged_bank_mode(map_bank));
                const QSize map_dim = staged_map_sizes[map_index];
                const size_t expected_cells = static_cast<size_t>(map_dim.width())
                    * static_cast<size_t>(map_dim.height());
                const bool has_mscr_entry = has_staged_mscr_chunk
                    && map_index < staged_mscr_chunk.has_entry.size()
                    && staged_mscr_chunk.has_entry[map_index];
                const bool has_dense_plane = map_index < staged_screen_color_maps.size()
                    && !staged_screen_color_maps[map_index].empty();
                if (map_is_bitmap) {
                    if (has_mscr_entry) {
                        reconciled_screen_maps[map_index] = std::move(staged_mscr_chunk.planes[map_index]);
                    } else if (has_dense_plane
                        && staged_screen_color_maps[map_index].size() == expected_cells) {
                        reconciled_screen_maps[map_index] = std::move(staged_screen_color_maps[map_index]);
                    } else {
                        reconciled_screen_maps[map_index].assign(expected_cells, State::kDefaultScreenColor);
                        ++missing_mscr_maps;
                    }
                } else {
                    if (has_mscr_entry) {
                        ++unexpected_mscr_maps;
                    }
                    if (has_dense_plane) {
                        ++unexpected_dense_screen_maps;
                    }
                }
            }
            if (missing_mscr_maps > 0U) {
                report.warnings.append(
                    QStringLiteral("Default-filled %1 Bitmap map(s) missing from VChar64 v6 MSCR chunk.")
                        .arg(missing_mscr_maps));
            }
            if (unexpected_mscr_maps > 0U) {
                report.warnings.append(
                    QStringLiteral("Ignored %1 non-Bitmap map entry(ies) in VChar64 v6 MSCR chunk.")
                        .arg(unexpected_mscr_maps));
            }
            if (unexpected_dense_screen_maps > 0U) {
                report.warnings.append(
                    QStringLiteral("Ignored %1 unexpected screen-color map plane(s) on non-Bitmap map(s).")
                        .arg(unexpected_dense_screen_maps));
            }
            staged_screen_color_maps = std::move(reconciled_screen_maps);
        }
    }

    // Discard and warn on any RBNK room override whose target bank does not
    // match the map's default bank (characterMode, foregroundColorMode,
    // tileProperties.size), normalizing kept bank IDs to [0, staged_bank_count - 1].
    if (has_staged_room_banks_chunk) {
        size_t incompatible_rbnk_count = 0U;
        for (size_t map_index = 0U; map_index < staged_room_banks.size(); ++map_index) {
            const int map_bank = (staged_bank_count > 1
                                     && has_staged_map_banks_chunk
                                     && map_index < staged_map_banks.size())
                ? std::clamp(staged_map_banks[map_index], 0, staged_bank_count - 1)
                : 0;
            const State::CharacterMode map_mode = staged_bank_mode(map_bank);
            const State::ForegroundColorMode map_fg_mode = staged_bank_fg_mode(map_bank);
            const QSize map_tile_size = staged_bank_tile_size(map_bank);
            State::RoomBankMap& room_map = staged_room_banks[map_index];
            for (auto it = room_map.begin(); it != room_map.end();) {
                const int clamped_bank = std::clamp(it->second, 0, staged_bank_count - 1);
                const bool compatible = (staged_bank_mode(clamped_bank) == map_mode)
                    && (staged_bank_fg_mode(clamped_bank) == map_fg_mode)
                    && (staged_bank_tile_size(clamped_bank) == map_tile_size);
                if (!compatible) {
                    it = room_map.erase(it);
                    ++incompatible_rbnk_count;
                } else {
                    it->second = clamped_bank;
                    ++it;
                }
            }
        }
        if (incompatible_rbnk_count > 0U) {
            report.warnings.append(
                QStringLiteral("Ignored %1 incompatible VChar64 v6 RBNK room bank override(s).")
                    .arg(incompatible_rbnk_count));
        }
    }

    State::ExportProperties staged_export_properties { };
    State::KeyboardMapping staged_keyboard_mapping = State::KEYBOARD_MAPPING_C64;

    if (header.version >= 3U) {
        if (header.export_format > static_cast<uint8_t>(State::EXPORT_FORMAT_C)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Invalid VChar64 export format %1").arg(header.export_format));
        }

        staged_export_properties.addresses[0] = qFromLittleEndian<quint16>(header.address_charset);
        staged_export_properties.addresses[1] = qFromLittleEndian<quint16>(header.address_map);
        staged_export_properties.addresses[2] = qFromLittleEndian<quint16>(header.address_attribs);
        staged_export_properties.addresses[3] = (header.version >= 5U) ? v5_address_tiles : uint16_t { 0x4800U };
        staged_export_properties.addresses[4] = is_v6 ? v6_address_screen_colors : uint16_t { 0x4C00U };
        staged_export_properties.format = static_cast<State::ExportFormat>(header.export_format);
        staged_export_properties.mapWidth = (header.version >= 5U)
            ? v5_map_export_width
            : State::MapExportWidth::kAuto;
        uint8_t valid_feature_mask = static_cast<uint8_t>(State::EXPORT_FEATURE_ALL);
        if (is_v6) {
            valid_feature_mask = static_cast<uint8_t>(State::EXPORT_FEATURE_V6_VALID_MASK);
        } else if (header.version == 5U) {
            valid_feature_mask = static_cast<uint8_t>(State::EXPORT_FEATURE_V5_VALID_MASK);
        } else if (header.version == 4U) {
            valid_feature_mask = static_cast<uint8_t>(State::EXPORT_FEATURE_V4_VALID_MASK);
        }
        staged_export_properties.features = static_cast<uint8_t>(
            header.export_features & valid_feature_mask);

        if (header.keyboard_mapping > static_cast<uint8_t>(State::KEYBOARD_MAPPING_ATARI8)) {
            report.warnings.append(
                QStringLiteral("Clamped unrecognized VChar64 keyboard_mapping (%1) to C64.")
                    .arg(header.keyboard_mapping));
            staged_keyboard_mapping = State::KEYBOARD_MAPPING_C64;
        } else {
            staged_keyboard_mapping = static_cast<State::KeyboardMapping>(header.keyboard_mapping);
        }
    }

    // Merge staged "KERN", "CHMT", and "TLTG" export preferences after
    // VChar64Header populates `staged_export_properties` so header decoding
    // cannot overwrite bits 8..10 or addresses[5..7].
    if (has_staged_kerning_chunk) {
        staged_export_properties.addresses[5] = staged_kerning_chunk.address_kerning;
        if (staged_kerning_chunk.export_kerning_checked) {
            staged_export_properties.features = static_cast<uint16_t>(
                staged_export_properties.features | State::EXPORT_FEATURE_KERNING);
        }
    }
    if (has_staged_char_materials_chunk) {
        staged_export_properties.addresses[6] = staged_char_materials_chunk.address_materials;
        if (staged_char_materials_chunk.export_enabled) {
            staged_export_properties.features = static_cast<uint16_t>(
                staged_export_properties.features | State::EXPORT_FEATURE_CHAR_MATERIALS);
        }
    }
    if (has_staged_tile_tags_chunk) {
        staged_export_properties.addresses[7] = staged_tile_tags_chunk.address_tile_tags;
        if (staged_tile_tags_chunk.export_enabled) {
            staged_export_properties.features = static_cast<uint16_t>(
                staged_export_properties.features | State::EXPORT_FEATURE_TILE_TAGS);
        }
    }
    if (has_staged_export_options_chunk) {
        staged_export_properties.features = static_cast<uint16_t>(
            staged_export_properties.features
            | (staged_export_options.features_high_mask & State::EXPORT_FEATURE_ENTITIES));
        staged_export_properties.entitiesAddress = staged_export_options.entities_address;
        staged_export_properties.asmDialect = staged_export_options.asm_dialect;
        staged_export_properties.mapExportOrder = staged_export_options.map_export_order;
        staged_export_properties.rleCompressMap = staged_export_options.rle_compress_map;
        staged_export_properties.bundleSingleFile = staged_export_options.bundle_single_file;
        staged_export_properties.entitySortOrder = staged_export_options.entity_sort_order;
    }

    // Clamp v6 map cells in place against each cell's resolved bank tile limit
    // before moving `staged_maps` into `State`, avoiding a deep copy while
    // preserving larger-bank tiles and reporting clamped cells in `report.warnings`.
    if (header.version >= 6U) {
        size_t deferred_clamped = 0U;
        if (staged_bank_count <= 1) {
            const uint16_t max_tile = static_cast<uint16_t>(std::max(1, v5_num_tiles) - 1);
            for (State::MapBuffer& map_buffer : staged_maps) {
                for (uint16_t& tile_index : map_buffer) {
                    if (tile_index > max_tile) {
                        tile_index = max_tile;
                        ++deferred_clamped;
                    }
                }
            }
        } else {
            const bool room_grid_enabled = has_staged_room_grid_chunk && staged_room_grid.enabled;
            const int room_width = std::max(1, staged_room_grid.roomSize.width());
            const int room_height = std::max(1, staged_room_grid.roomSize.height());
            for (size_t map_index = 0U; map_index < staged_maps.size(); ++map_index) {
                State::MapBuffer& map_buffer = staged_maps[map_index];
                const int map_bank = (has_staged_map_banks_chunk && map_index < staged_map_banks.size())
                    ? std::clamp(staged_map_banks[map_index], 0, staged_bank_count - 1)
                    : 0;
                const bool has_room_overrides = room_grid_enabled
                    && has_staged_room_banks_chunk
                    && map_index < staged_room_banks.size()
                    && !staged_room_banks[map_index].empty();
                if (!has_room_overrides) {
                    const uint16_t max_tile = static_cast<uint16_t>(
                        std::max(1, staged_bank_tile_count(map_bank)) - 1);
                    for (uint16_t& tile_index : map_buffer) {
                        if (tile_index > max_tile) {
                            tile_index = max_tile;
                            ++deferred_clamped;
                        }
                    }
                } else {
                    const State::RoomBankMap& room_map = staged_room_banks[map_index];
                    const QSize map_dim = staged_map_sizes[map_index];
                    const int map_width = std::max(1, map_dim.width());
                    const int map_height = std::max(1, map_dim.height());
                    const int rooms_x = std::max(1, (map_width + room_width - 1) / room_width);
                    for (int cell_y = 0; cell_y < map_height; ++cell_y) {
                        const int room_row_base = (cell_y / room_height) * rooms_x;
                        const size_t row_base = static_cast<size_t>(cell_y)
                            * static_cast<size_t>(map_width);
                        for (int cell_x = 0; cell_x < map_width; ++cell_x) {
                            const size_t offset = row_base + static_cast<size_t>(cell_x);
                            if (offset >= map_buffer.size()) {
                                continue;
                            }
                            const int room_index = room_row_base + (cell_x / room_width);
                            const State::RoomBankMap::const_iterator room_it = room_map.find(room_index);
                            const int cell_bank = (room_it != room_map.end())
                                ? std::clamp(room_it->second, 0, staged_bank_count - 1)
                                : map_bank;
                            const uint16_t max_tile = static_cast<uint16_t>(
                                std::max(1, staged_bank_tile_count(cell_bank)) - 1);
                            if (map_buffer[offset] > max_tile) {
                                map_buffer[offset] = max_tile;
                                ++deferred_clamped;
                            }
                        }
                    }
                }
            }
        }
        if (deferred_clamped > 0U) {
            if (staged_bank_count > 1) {
                report.warnings.append(
                    QStringLiteral("Clamped %1 VChar64 v%2 map cell(s) exceeding bank tile limits.")
                        .arg(deferred_clamped)
                        .arg(header.version));
            } else {
                report.warnings.append(
                    QStringLiteral("Clamped %1 VChar64 v%2 map cell(s) exceeding tile count %3.")
                        .arg(deferred_clamped)
                        .arg(header.version)
                        .arg(v5_num_tiles));
            }
        }
    }

    const State::TileProperties tile_properties = (header.version >= 5U && staged_layout_mode == State::TILE_LAYOUT_ARBITRARY)
        ? State::TileProperties { QSize(tile_width, tile_height), 1, State::TILE_LAYOUT_ARBITRARY, v5_num_tiles }
        : State::TileProperties {
              QSize(tile_width, tile_height),
              interleaved,
              (header.version >= 5U) ? staged_layout_mode : State::TILE_LAYOUT_FORMULA,
              0
          };
    const bool assigned = v6_variable_map_sizes
        ? state.assignImportedBuffersVariableMaps(
              staged_charset,
              staged_colors,
              std::move(staged_map_sizes),
              std::move(staged_maps),
              std::move(staged_color_maps),
              tile_properties,
              std::move(staged_tile_table),
              target_mode,
              std::move(staged_tile_screen_colors),
              std::move(staged_screen_color_maps))
        : state.assignImportedBuffers(
              staged_charset,
              staged_colors,
              staged_map_size,
              std::move(staged_maps),
              std::move(staged_color_maps),
              tile_properties,
              std::move(staged_tile_table),
              target_mode,
              std::move(staged_tile_screen_colors),
              std::move(staged_screen_color_maps));
    if (!assigned) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Failed to commit VChar64 buffers into State"));
    }

    for (int pen = 0; pen < 4; ++pen) {
        state.setPenColorDirect(pen, static_cast<uint8_t>(header.colors[pen] & 0x0FU));
    }
    if (header.version >= 4U) {
        state.setPenColorDirect(
            State::PEN_BACKGROUND3,
            static_cast<uint8_t>(header.bg_color_3 & 0x0FU));
    } else {
        state.setPenColorDirect(State::PEN_BACKGROUND3, 6U);
    }
    state.setForegroundColorModeDirect(staged_foreground_mode);
    state.setExportPropertiesDirect(staged_export_properties);
    state.setKeyboardMappingDirect(staged_keyboard_mapping);
    for (size_t map_index = 0U; map_index < staged_map_names.size(); ++map_index) {
        state.setMapNameDirect(static_cast<int>(map_index), staged_map_names[map_index]);
    }
    // Commit Bank 0 metadata while Bank 0 is active, before
    // `setCharsetBanksDirect()` populates additional banks and potentially
    // switches the active bank for the loaded map/room context.
    if (has_staged_char_colors_chunk) {
        state.setCharColorsDirect(
            staged_char_colors_chunk.char_colors.data(),
            staged_char_colors_chunk.char_colors.size());
        if (is_bitmap_target && staged_char_colors_chunk.has_screen_colors) {
            state.setCharScreenColorsDirect(
                staged_char_colors_chunk.char_screen_colors.data(),
                staged_char_colors_chunk.char_screen_colors.size());
        }
    }
    if (has_staged_char_materials_chunk && !staged_char_materials_chunk.materials.empty()) {
        state.setCharMaterialsDirect(
            staged_char_materials_chunk.materials.data(),
            staged_char_materials_chunk.materials.size());
    }
    if (has_staged_tile_tags_chunk && !staged_tile_tags_chunk.tags.empty()) {
        state.setTileTagsDirect(
            staged_tile_tags_chunk.tags.data(),
            staged_tile_tags_chunk.tags.size());
    }
    if (has_staged_tile_names_chunk) {
        state.setTileNamesDirect(staged_tile_names);
    }
    if (has_staged_material_palette_chunk) {
        state.setMaterialPaletteDirect(staged_material_palette);
    }
    if (has_staged_map_color_overrides_chunk) {
        for (size_t map_index = 0U; map_index < staged_map_color_overrides.size(); ++map_index) {
            state.setMapColorOverrideDirect(
                static_cast<int>(map_index),
                staged_map_color_overrides[map_index]);
        }
    }
    if (has_staged_room_color_overrides_chunk) {
        for (size_t map_index = 0U; map_index < staged_room_color_overrides.size(); ++map_index) {
            for (const auto& [room_id, room_override] : staged_room_color_overrides[map_index]) {
                state.setRoomColorOverrideDirect(static_cast<int>(map_index), room_id, room_override);
            }
        }
    }
    if (has_staged_room_grid_chunk) {
        state.setRoomGridDirect(staged_room_grid);
    }
    if (has_staged_entities_chunk) {
        state.setEntityDataDirect(std::move(staged_entity_types), std::move(staged_entity_layers));
    }
    if (has_staged_hardware_profile_chunk) {
        state.setHardwarePlatformDirect(staged_hardware_platform);
    }
    if (has_staged_key_map_chunk) {
        state.setKeyMapConfigDirect(staged_key_map);
    }
    // Commit charset banks AFTER Bank 0 metadata and `ROOM` (needed to resolve
    // per-room bank cell limits) and BEFORE bank-dependent metadata (`TRRN`,
    // `KERN`, `ANIM`) so every bank's tile count and mode are known before
    // clamping. Pass `&state.maps()` as a zero-copy in-place backstop (cells
    // were already clamped in place above for warning reporting).
    if (has_staged_banks_chunk || has_staged_map_banks_chunk || has_staged_room_banks_chunk) {
        if (staged_banks.empty()) {
            staged_banks.resize(1U);
        }
        state.setCharsetBanksDirect(
            std::move(staged_banks),
            std::move(staged_map_banks),
            std::move(staged_room_banks),
            &state.maps());
    }
    if (has_staged_terrain_sets_chunk) {
        state.setTerrainSetsDirect(staged_terrain_sets);
    }
    if (has_staged_kerning_chunk) {
        state.setFontKerningDirect(staged_kerning_chunk.table);
    }
    if (has_staged_animations_chunk) {
        state.setAnimationSetDirect(std::move(staged_animations));
    }

    report.bytesRead = bytes_consumed;
    report.container.format = QStringLiteral("vchar64proj");
    report.container.formatVersion = header.version;
    report.container.hasVChar64Header = true;
    report.container.mapCellWidth = v5_map_cell_width;
    report.container.tileTableCellWidth = v6_tile_table_cell_width;
    report.container.colorsCount = (header.version >= 2U)
        ? static_cast<uint16_t>(v5_colors_count)
        : uint16_t { 0U };
    report.container.hasScreenColors = v6_has_screen_colors;
    report.container.v6Flags = v6_flags;
    report.container.variableMapSizes = v6_variable_map_sizes;
    report.container.perMapScreenColors = v6_per_map_screen_colors;
    return vchar64::Result<vchar64::ImportReport>::ok(std::move(report));
}

vchar64::Result<vchar64::ImportReport> StateImport::loadVChar64(
    State& state,
    const QString& filename)
{
    return OpenAndParseFile<vchar64::ImportReport>(filename, [&state](QFile& file) {
        return loadVChar64(state, file);
    });
}

vchar64::Result<KoalaBitmapData> StateImport::loadKoala(QIODevice& device)
{
    if (!EnsureOpenReadOnly(device)) {
        return vchar64::Result<KoalaBitmapData>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open Koala device for reading"));
    }

    const qint64 remaining = device.size() - device.pos();
    if (remaining < KoalaBitmapData::kMinFileSize) {
        return vchar64::Result<KoalaBitmapData>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("Koala file smaller than 10,002 bytes (%1 bytes)").arg(remaining));
    }
    if (remaining > KoalaBitmapData::kMaxFileSize) {
        return vchar64::Result<KoalaBitmapData>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("Koala file exceeds 10,003 bytes (%1 bytes)").arg(remaining));
    }

    KoalaBitmapData data { };
    std::array<uint8_t, 2> address_bytes { };
    if (!ReadExactBytes(device, address_bytes.data(), static_cast<qint64>(address_bytes.size()))
        || !ReadExactBytes(device, data.bitmap.data(), static_cast<qint64>(data.bitmap.size()))
        || !ReadExactBytes(device, data.screenRam.data(), static_cast<qint64>(data.screenRam.size()))
        || !ReadExactBytes(device, data.colorRam.data(), static_cast<qint64>(data.colorRam.size()))) {
        return vchar64::Result<KoalaBitmapData>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed to read Koala payload segments"));
    }

    data.loadAddress = qFromLittleEndian<quint16>(address_bytes.data());
    for (uint8_t& color_entry : data.colorRam) {
        color_entry &= 0x0FU;
    }

    if (remaining == KoalaBitmapData::kMaxFileSize) {
        uint8_t raw_background_color = 0U;
        if (!ReadExactBytes(device, &raw_background_color, 1)) {
            return vchar64::Result<KoalaBitmapData>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Failed to read trailing Koala background byte"));
        }
        data.backgroundColor = static_cast<uint8_t>(raw_background_color & 0x0FU);
    } else {
        data.backgroundColor = 0U;
    }

    return vchar64::Result<KoalaBitmapData>::ok(data);
}

vchar64::Result<KoalaBitmapData> StateImport::loadKoala(const QString& filename)
{
    return OpenAndParseFile<KoalaBitmapData>(filename, [](QFile& file) {
        return loadKoala(file);
    });
}
