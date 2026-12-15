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
// - Bounded clamping with stream seeks: CharPad CTM v4/v5/v9 and VChar64 files
//   can declare up to 65,536 characters or tiles. ReadClampedCharset(),
//   ReadClampedTileColors(), and metadata readers (CTM v4/v5 char_attribs,
//   CTM v9 CHARMATRS / TILETAGS / TILENAMES, and VChar64 v6 FourCC chunks
//   "MNAM", "KERN", "CHCL", "CHMT", "TLTG", and "TLNM") store at most 256
//   chars (2,048 B) and 1,024 tiles in Text/ECM modes, or up to 4,096 chars
//   (32,768 B) and 4,096 tiles in Bitmap CTM v9 / VChar64 v6 files, and seek()
//   past excess records so subsequent blocks remain stream-aligned without
//   buffer overflow.
// - Separate CTM header structs: loadCTM() peeks only the 4-byte "CTM" +
//   version prefix before reading CTMHeader4 (24 B), CTMHeader5 (20 B), or
//   CTMHeader9 (19 B) separately, avoiding cross-struct pointer aliasing UB.
// - Hardened VICE .vsf parsing: Enforces moduleLength >= 22 to prevent infinite
//   zero-length module loops, heap-allocates 64 KiB / 256 KiB RAM structs, and
//   accepts both 35-byte CIA2 v1.0 and 39-byte CIA2 v1.1 $DD00 VIC bank
//   payloads.

#include "stateimport.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QFile>
#include <QIODevice>
#include <QSize>
#include <QString>
#include <QtEndian>

#include "core/animation.h"
#include "core/fontkerning.h"
#include "core/hardwareprofile.h"
#include "core/keymap.h"
#include "core/result.h"
#include "core/spritebank.h"
#include "state.h"

namespace {

constexpr std::array<char, 19> kViceHeaderMagic = {
    'V', 'I', 'C', 'E', ' ', 'S', 'n', 'a', 'p', 's', 'h', 'o', 't', ' ', 'F', 'i', 'l', 'e', '\032'
};
constexpr std::array<char, 13> kViceVersionMagic = {
    'V', 'I', 'C', 'E', ' ', 'V', 'e', 'r', 's', 'i', 'o', 'n', '\032'
};
constexpr char kViceC64Mem[] = "C64MEM";
constexpr char kViceC128Mem[] = "C128MEM";
constexpr char kViceVicII[] = "VIC-II";
constexpr char kViceCia2[] = "CIA2";
constexpr char kSeuckSignature[] = "PRESS FIRE TO COMMENCE SUPADEATH";

// CIA2 v1.0 snapshots omit the trailing 4-byte v1.1 tastate/tbstate fields.
constexpr qint64 kMinCia2PayloadSize = static_cast<qint64>(
    sizeof(StateImport::VICESnapshotCIA2) - 4U);

// CharPad CTM v9 block markers use the 2-byte sequence $DA, ($B0 | block_index).
constexpr uint8_t kCtm9BlockMagic = 0xDAU;
constexpr uint8_t kCtm9BlockTagMask = 0xB0U;

// Upper bound (1 MiB) for any single trailing v6 metadata chunk payload.
constexpr uint32_t kMaxMetadataChunkBytes = 1024U * 1024U;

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

    for (quint16 i = 0U; i < entry_count; ++i) {
        if (offset + 2 > payload.size()) {
            return false;
        }
        const quint16 byte_len = qFromLittleEndian<quint16>(
            reinterpret_cast<const uchar*>(payload.constData() + offset));
        offset += 2;
        if (offset + static_cast<qsizetype>(byte_len) > payload.size()) {
            return false;
        }
        if (static_cast<int>(i) < map_count && byte_len > 0U) {
            (*out_names)[static_cast<size_t>(i)] = QString::fromUtf8(
                payload.constData() + offset,
                static_cast<qsizetype>(byte_len))
                                                       .trimmed()
                                                       .left(State::kMaxMapNameLength);
        }
        offset += static_cast<qsizetype>(byte_len);
    }
    return true;
}

constexpr uint8_t kKernChunkVersion = 1U;
constexpr uint8_t kKernFlagEnabled = 0x01U;
constexpr uint8_t kKernFlagExportChecked = 0x02U;
constexpr uint8_t kKernValidFlagsMask = kKernFlagEnabled | kKernFlagExportChecked;

// Holds staged kerning metrics and export settings decoded from a v6 "KERN" chunk.
struct ParsedKerningChunk {
    bool export_kerning_checked = false;
    uint16_t address_kerning = 0x5000U;
    vchar64::FontKerningTable table;
};

// Parses and validates a v6 "KERN" metadata chunk payload into out_chunk.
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

    if (chunk_version != kKernChunkVersion || (flags & static_cast<uint8_t>(~kKernValidFlagsMask)) != 0U) {
        return false;
    }

    const bool kerning_enabled = (flags & kKernFlagEnabled) != 0U;
    const bool export_kerning_checked = (flags & kKernFlagExportChecked) != 0U;

    if (!kerning_enabled) {
        if (glyph_count != 0U || pair_count != 0U) {
            return false;
        }
    } else {
        if (glyph_count == 0U || static_cast<int>(glyph_count) > max_tiles) {
            return false;
        }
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
    parsed.table.enabled = kerning_enabled;
    parsed.table.defaultTrackingPx = static_cast<uint8_t>(
        std::min<int>(static_cast<int>(default_tracking_px), vchar64::FontKerningTable::kMaxTrackingPx));

    if (kerning_enabled) {
        parsed.table.glyphs.reserve(static_cast<size_t>(glyph_count));
        size_t offset = 10U;
        for (uint16_t i = 0U; i < glyph_count; ++i) {
            const int16_t left_margin = static_cast<int16_t>(
                qFromLittleEndian<quint16>(bytes + offset));
            const uint16_t advance_width = qFromLittleEndian<quint16>(bytes + offset + 2U);
            const uint32_t raw_cp = qFromLittleEndian<quint32>(bytes + offset + 4U);
            const char32_t sanitized_cp = (raw_cp <= 0x10FFFFU
                                              && (raw_cp < 0xD800U || raw_cp > 0xDFFFU))
                ? static_cast<char32_t>(raw_cp)
                : char32_t { 0U };
            parsed.table.glyphs.push_back(vchar64::GlyphSpacingMetric {
                left_margin,
                advance_width,
                sanitized_cp });
            offset += 8U;
        }

        parsed.table.pairs.reserve(static_cast<size_t>(pair_count));
        for (uint16_t i = 0U; i < pair_count; ++i) {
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

        parsed.table.normalize(max_tiles, tile_pixel_width);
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

// Parses and validates a v6 "CHCL" metadata chunk payload into out_chunk.
// Format: uint16 LE count (1..effective_chars), count * (color & 0x0F),
// uint8 has_screen_colors (0|1), optional count * screen_color.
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

// Parses and validates a v6 "CHMT" metadata chunk payload into out_chunk.
// Format: uint8 export_enabled (0|1), uint16 LE address_materials,
// uint16 LE count (0..effective_chars), count * (material & 0x0F).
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
        for (size_t i = 0U; i < static_cast<size_t>(count); ++i) {
            const uint8_t material = static_cast<uint8_t>(bytes[5U + i] & State::kMaxCharMaterial);
            parsed.materials[i] = material;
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

// Parses and validates a v6 "TLTG" metadata chunk payload into out_chunk.
// Format: uint8 export_enabled (0|1), uint16 LE address_tile_tags,
// uint16 LE count (0..num_tiles), count * tile_tag.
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
        for (size_t i = 0U; i < static_cast<size_t>(count); ++i) {
            parsed.tags[i] = bytes[5U + i];
            if (parsed.tags[i] != 0U) {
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

// Parses and validates a v6 "TLNM" metadata chunk payload into out_names.
// Format: uint16 LE count (<= num_tiles), count * (uint16 LE byte_len + bytes).
// Enforces exact byte-length matching and sanitizes each name to <= 32 ASCII.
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
    for (quint16 i = 0U; i < entry_count; ++i) {
        if (offset + 2 > payload.size()) {
            return false;
        }
        const quint16 byte_len = qFromLittleEndian<quint16>(
            reinterpret_cast<const uchar*>(payload.constData() + offset));
        offset += 2;
        if (offset + static_cast<qsizetype>(byte_len) > payload.size()) {
            return false;
        }
        if (byte_len > 0U) {
            parsed[static_cast<size_t>(i)] = State::sanitizeTileName(
                QString::fromUtf8(
                    payload.constData() + offset,
                    static_cast<qsizetype>(byte_len)));
        }
        offset += static_cast<qsizetype>(byte_len);
    }

    if (offset != payload.size()) {
        return false;
    }

    *out_names = std::move(parsed);
    return true;
}

// CharPad CTM v9 header display_mode field values.
enum class Ctm9DisplayMode : uint8_t {
    kTextHr = 0U,
    kTextMc = 1U,
    kTextEc = 2U,
    kBitmapHr = 3U,
    kBitmapMc = 4U,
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

// Ensures `device` is open for reading without reopening already-open QBuffer
// streams.
[[nodiscard]] bool EnsureOpenReadOnly(QIODevice& device)
{
    if (device.isOpen()) {
        return device.isReadable();
    }
    return device.open(QIODevice::ReadOnly);
}

// Reads exactly `byte_count` bytes into `dst`, returning false on EOF or short
// reads.
[[nodiscard]] bool ReadExactBytes(QIODevice& device, void* dst, qint64 byte_count)
{
    if (byte_count < 0) {
        return false;
    }
    if (byte_count == 0) {
        return true;
    }
    return device.read(static_cast<char*>(dst), byte_count) == byte_count;
}

// Advances `device` by `byte_count` bytes with overflow and EOF bounds
// validation.
[[nodiscard]] bool SkipExactBytes(QIODevice& device, qint64 byte_count)
{
    if (byte_count < 0) {
        return false;
    }
    if (byte_count == 0) {
        return true;
    }
    const qint64 target_pos = device.pos() + byte_count;
    if (target_pos < device.pos() || target_pos > device.size()) {
        return false;
    }
    return device.seek(target_pos);
}

// Reads up to `max_chars` 8-byte glyphs into `dst_charset` and seeks past any
// excess characters (> `max_chars`), recording a non-fatal warning on truncation.
// When `preserve_exact_count` is false (Text/ECM), `dst_charset` is always
// allocated to `max_chars * 8` bytes (2,048 B); when true (Bitmap), it is sized
// to `max(1, min(num_chars_in_file, max_chars)) * 8` bytes.
[[nodiscard]] bool ReadClampedCharset(
    QIODevice& device,
    int num_chars_in_file,
    State::CharsetBuffer& dst_charset,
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
    dst_charset = State::makeDefaultCharsetBuffer(buffer_chars);
    const qint64 bytes_to_read = static_cast<qint64>(chars_stored) * 8LL;
    if (!ReadExactBytes(device, dst_charset.data(), bytes_to_read)) {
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

// Reads up to `max_stored` 4-bit Color RAM nibbles into `dst_colors` and seeks
// past any excess entries, recording a non-fatal warning on truncation.
[[nodiscard]] bool ReadClampedTileColors(
    QIODevice& device,
    int count_in_file,
    State::TileColorsBuffer& dst_colors,
    vchar64::ImportReport& report,
    const QString& label,
    qint64& total_bytes_consumed,
    int max_stored = State::kLegacyTileColorsCount)
{
    if (count_in_file < 0 || max_stored < 0
        || static_cast<size_t>(max_stored) > dst_colors.size()) {
        return false;
    }

    const int stored = std::min(count_in_file, max_stored);
    std::vector<uint8_t> raw_attrs(static_cast<size_t>(stored), 0U);
    if (!ReadExactBytes(device, raw_attrs.data(), static_cast<qint64>(stored))) {
        return false;
    }
    total_bytes_consumed += static_cast<qint64>(stored);

    for (int i = 0; i < stored; ++i) {
        const size_t idx = static_cast<size_t>(i);
        dst_colors[idx] = static_cast<uint8_t>(raw_attrs[idx] & 0x0FU);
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

// Reads up to `max_stored` CTM v9 Bitmap color tuples (`stride == 2` for
// `Bitmap_HR`: `[VmxLo, VmxHi]`; `stride == 3` for `Bitmap_MC`:
// `[CmxLo, VmxLo, VmxHi]`) into `dst_colors` (`CmxLo`) and `dst_screen_colors`
// (`(VmxHi << 4) | VmxLo`), seeking past any excess entries with a warning.
[[nodiscard]] bool ReadClampedCtm9BitmapColors(
    QIODevice& device,
    int count_in_file,
    int stride,
    State::TileColorsBuffer& dst_colors,
    State::TileScreenColorsBuffer& dst_screen_colors,
    vchar64::ImportReport& report,
    const QString& label,
    qint64& total_bytes_consumed,
    int max_stored)
{
    if (count_in_file < 0 || (stride != 2 && stride != 3) || max_stored < 0
        || static_cast<size_t>(max_stored) > dst_colors.size()
        || static_cast<size_t>(max_stored) > dst_screen_colors.size()) {
        return false;
    }

    const uint64_t total_required_bytes = static_cast<uint64_t>(count_in_file)
        * static_cast<uint64_t>(stride);
    if (!device.isSequential()) {
        const qint64 available = device.size() - device.pos();
        if (available < 0 || static_cast<uint64_t>(available) < total_required_bytes) {
            return false;
        }
    }

    const int stored = std::min(count_in_file, max_stored);
    const size_t stored_bytes = static_cast<size_t>(stored) * static_cast<size_t>(stride);
    std::vector<uint8_t> raw_attrs(stored_bytes, 0U);
    if (!ReadExactBytes(device, raw_attrs.data(), static_cast<qint64>(stored_bytes))) {
        return false;
    }
    total_bytes_consumed += static_cast<qint64>(stored_bytes);

    for (int i = 0; i < stored; ++i) {
        const size_t idx = static_cast<size_t>(i);
        const size_t base = idx * static_cast<size_t>(stride);
        if (stride == 2) {
            const uint8_t vmx_lo = static_cast<uint8_t>(raw_attrs[base] & 0x0FU);
            const uint8_t vmx_hi = static_cast<uint8_t>(raw_attrs[base + 1U] & 0x0FU);
            dst_screen_colors[idx] = static_cast<uint8_t>((vmx_hi << 4U) | vmx_lo);
        } else {
            const uint8_t cmx_lo = static_cast<uint8_t>(raw_attrs[base] & 0x0FU);
            const uint8_t vmx_lo = static_cast<uint8_t>(raw_attrs[base + 1U] & 0x0FU);
            const uint8_t vmx_hi = static_cast<uint8_t>(raw_attrs[base + 2U] & 0x0FU);
            dst_colors[idx] = cmx_lo;
            dst_screen_colors[idx] = static_cast<uint8_t>((vmx_hi << 4U) | vmx_lo);
        }
    }

    if (count_in_file > stored) {
        const qint64 excess_bytes = static_cast<qint64>(count_in_file - stored)
            * static_cast<qint64>(stride);
        if (!SkipExactBytes(device, excess_bytes)) {
            return false;
        }
        total_bytes_consumed += excess_bytes;
        report.warnings.append(
            QStringLiteral("Clamped %1 block from %2 entries to %3 entries.")
                .arg(label)
                .arg(count_in_file)
                .arg(stored));
    }

    return true;
}

// Reads and validates the next sequential 2-byte CTM v9 block marker
// ($DA, $B0 | next_block_index), advancing next_block_index and bytes_consumed
// on success. Returns FileReadFailed on a short read or InvalidMagic if the
// marker bytes do not match or next_block_index exceeds the 4-bit tag limit.
[[nodiscard]] vchar64::Result<void> ReadCtm9BlockMarker(
    QIODevice& device,
    uint8_t& next_block_index,
    qint64& bytes_consumed)
{
    if (next_block_index > 0x0FU) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidMagic,
            QStringLiteral("CTM v9 block index %1 exceeds 4-bit tag limit")
                .arg(next_block_index));
    }

    std::array<uint8_t, 2> marker { };
    if (!ReadExactBytes(device, marker.data(), static_cast<qint64>(marker.size()))) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v9 block marker at block %1").arg(next_block_index));
    }

    const uint8_t expected_tag = static_cast<uint8_t>(kCtm9BlockTagMask | next_block_index);
    if (marker[0] != kCtm9BlockMagic || marker[1] != expected_tag) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidMagic,
            QStringLiteral("Unexpected CTM v9 block marker 0x%1 0x%2 (expected 0xDA 0x%3)")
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
[[nodiscard]] bool SkipCtm9TileNames(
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
        const qint64 chunk_start_pos = device.pos();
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
                    if (!device.seek(chunk_start_pos + consumed_in_chunk)) {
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

// Reads up to `max_stored` CTM v4/v5 char_attribs bytes, optionally storing
// the low nybble (`& 0x0F`) into `out_colors` and always extracting the high
// nybble (`(byte >> 4) & 0x0F`) into `out_materials` (lazy-empty if all zero).
// Skips any excess bytes beyond `max_stored` to preserve stream alignment.
[[nodiscard]] bool ReadClampedCtmCharAttribs(
    QIODevice& device,
    int count_in_file,
    State::TileColorsBuffer* out_colors,
    std::vector<uint8_t>* out_materials,
    vchar64::ImportReport& report,
    const QString& label,
    qint64& total_bytes_consumed,
    int max_stored = State::kLegacyTileColorsCount)
{
    if (count_in_file < 0 || max_stored < 0
        || (out_colors != nullptr && static_cast<size_t>(max_stored) > out_colors->size())) {
        return false;
    }

    const int stored = std::min(count_in_file, max_stored);
    std::vector<uint8_t> raw_attrs(static_cast<size_t>(stored), 0U);
    if (!ReadExactBytes(device, raw_attrs.data(), static_cast<qint64>(stored))) {
        return false;
    }
    total_bytes_consumed += static_cast<qint64>(stored);

    if (out_colors != nullptr) {
        for (int i = 0; i < stored; ++i) {
            const size_t idx = static_cast<size_t>(i);
            (*out_colors)[idx] = static_cast<uint8_t>(raw_attrs[idx] & 0x0FU);
        }
    }

    if (out_materials != nullptr) {
        bool any_non_zero = false;
        std::vector<uint8_t> materials(static_cast<size_t>(stored), 0U);
        for (int i = 0; i < stored; ++i) {
            const size_t idx = static_cast<size_t>(i);
            const uint8_t mat = static_cast<uint8_t>((raw_attrs[idx] >> 4U) & State::kMaxCharMaterial);
            materials[idx] = mat;
            if (mat != 0U) {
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
        total_bytes_consumed += excess;
        if (out_colors != nullptr) {
            report.warnings.append(
                QStringLiteral("Clamped %1 block from %2 entries to %3 entries.")
                    .arg(label)
                    .arg(count_in_file)
                    .arg(stored));
        }
    }

    return true;
}

// Reads up to `max_stored` bytes from a CTM v9 single-byte metadata block
// (`CHARMATRS` with `byte_mask = 0x0F`, or `TILETAGS` with `byte_mask = 0xFF`),
// skipping any excess entries. Leaves `out_values` empty when all read entries
// are zero.
[[nodiscard]] bool ReadClampedCtm9ByteMetadata(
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
    std::vector<uint8_t> raw_bytes(static_cast<size_t>(stored), 0U);
    if (!ReadExactBytes(device, raw_bytes.data(), static_cast<qint64>(stored))) {
        return false;
    }
    total_bytes_consumed += static_cast<qint64>(stored);

    bool any_non_zero = false;
    for (int i = 0; i < stored; ++i) {
        const size_t idx = static_cast<size_t>(i);
        raw_bytes[idx] = static_cast<uint8_t>(raw_bytes[idx] & byte_mask);
        if (raw_bytes[idx] != 0U) {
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
// excess `num_tiles - effective_tiles` names via SkipCtm9TileNames(). Leaves
// `out_names` empty when all stored tile names are empty.
[[nodiscard]] bool ReadCtm9TileNames(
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
        const qint64 chunk_start_pos = device.pos();
        const qint64 bytes_read = device.read(
            scan_buffer.data(),
            static_cast<qint64>(scan_buffer.size()));
        if (bytes_read <= 0) {
            return false;
        }

        for (qint64 offset = 0; offset < bytes_read; ++offset) {
            const char ch = scan_buffer[static_cast<size_t>(offset)];
            if (ch == '\0') {
                const QString sanitized = State::sanitizeTileName(QString::fromLatin1(current_raw));
                if (!sanitized.isEmpty()) {
                    any_non_empty = true;
                }
                staged[static_cast<size_t>(names_read)] = sanitized;
                current_raw.clear();
                ++names_read;
                if (names_read == effective_tiles) {
                    const qint64 consumed_in_chunk = offset + 1LL;
                    if (!device.seek(chunk_start_pos + consumed_in_chunk)) {
                        return false;
                    }
                    bytes_consumed += consumed_in_chunk;
                    break;
                }
            } else if (static_cast<size_t>(current_raw.size()) < kMaxRawNameBytes) {
                current_raw.append(ch);
            }
        }
        if (names_read < effective_tiles) {
            bytes_consumed += bytes_read;
        }
    }

    if (num_tiles > effective_tiles) {
        if (!SkipCtm9TileNames(device, num_tiles - effective_tiles, bytes_consumed)) {
            return false;
        }
    }

    if (any_non_empty) {
        out_names = std::move(staged);
    }
    return true;
}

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
    for (quint16 i = 0U; i < count; ++i) {
        const qsizetype base = 3 + static_cast<qsizetype>(i) * 6;
        if (data[base] > 1U) {
            return false;
        }
        if (static_cast<size_t>(i) < parsed.size()) {
            State::MapColorOverride ov;
            ov.enabled = (data[base] == 1U);
            for (int p = 0; p < State::PEN_MAX; ++p) {
                ov.penColors[static_cast<size_t>(p)] = static_cast<uint8_t>(data[base + 1 + p] & 0x0FU);
            }
            parsed[static_cast<size_t>(i)] = ov;
        }
    }
    *out_overrides = std::move(parsed);
    return true;
}

[[nodiscard]] bool ParseFlexiGridChunk(
    const QByteArray& payload,
    State::FlexiGridConfig* out_config)
{
    if (out_config == nullptr || payload.size() != 7) {
        return false;
    }
    const uchar* const data = reinterpret_cast<const uchar*>(payload.constData());
    if (data[0] != 1U || data[1] > 1U || data[6] > 1U) {
        return false;
    }
    const int room_w = static_cast<int>(qFromLittleEndian<quint16>(data + 2));
    const int room_h = static_cast<int>(qFromLittleEndian<quint16>(data + 4));
    if (room_w < 1 || room_w > State::kMaxMapDim || room_h < 1 || room_h > State::kMaxMapDim) {
        return false;
    }
    out_config->enabled = (data[1] == 1U);
    out_config->roomSize = QSize(room_w, room_h);
    out_config->showRoomIndices = (data[6] == 1U);
    return true;
}

struct ParsedExtendedExportOptionsChunk {
    uint16_t features_high_mask = 0U;
    uint16_t entities_address = 0x5C00U;
    vchar64::AsmDialect asm_dialect = vchar64::AsmDialect::k64tass;
    vchar64::MapExportOrder map_export_order = vchar64::MapExportOrder::kRowMajor;
    bool rle_compress_map = false;
    bool bundle_single_file = false;
    vchar64::EntitySortOrder entity_sort_order = vchar64::EntitySortOrder::kNone;
};

[[nodiscard]] bool ParseExtendedExportOptionsChunk(
    const QByteArray& payload,
    ParsedExtendedExportOptionsChunk* out_opts)
{
    if (out_opts == nullptr || payload.size() != 9) {
        return false;
    }
    const uchar* const data = reinterpret_cast<const uchar*>(payload.constData());
    if (data[0] != 1U
        || data[5] > static_cast<uint8_t>(vchar64::AsmDialect::kDasm)
        || data[6] > static_cast<uint8_t>(vchar64::MapExportOrder::kRoomSliced)
        || data[8] > static_cast<uint8_t>(vchar64::EntitySortOrder::kByRoom)) {
        return false;
    }
    out_opts->features_high_mask = qFromLittleEndian<quint16>(data + 1);
    out_opts->entities_address = qFromLittleEndian<quint16>(data + 3);
    out_opts->asm_dialect = static_cast<vchar64::AsmDialect>(data[5]);
    out_opts->map_export_order = static_cast<vchar64::MapExportOrder>(data[6]);
    out_opts->rle_compress_map = (data[7] & 0x01U) != 0U;
    out_opts->bundle_single_file = (data[7] & 0x02U) != 0U;
    out_opts->entity_sort_order = static_cast<vchar64::EntitySortOrder>(data[8]);
    return true;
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
    if (remaining < 10LL) { // 2-byte load address + at least one 8-byte glyph
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("PRG file is smaller than minimum 10 bytes (%1 bytes)").arg(remaining));
    }

    std::array<uint8_t, 2> addr_bytes { };
    if (!ReadExactBytes(device, addr_bytes.data(), static_cast<qint64>(addr_bytes.size()))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed to read 2-byte PRG load address"));
    }

    const quint16 decoded_address = qFromLittleEndian<quint16>(addr_bytes.data());
    vchar64::Result<vchar64::ImportReport> raw_result = loadRaw(state, device);
    if (!raw_result.isOk()) {
        return raw_result;
    }

    if (out_address != nullptr) {
        *out_address = decoded_address;
    }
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

    const qint64 start_pos = device.pos();
    const qint64 remaining = device.size() - start_pos;
    if (remaining < static_cast<qint64>(sizeof(CTMHeader9))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("CTM file is smaller than minimum 19-byte header (%1 bytes)").arg(remaining));
    }

    std::array<uint8_t, 4> prefix { };
    if (!ReadExactBytes(device, prefix.data(), static_cast<qint64>(prefix.size()))
        || !device.seek(start_pos)) {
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
    if (version == 4U) {
        return loadCTM4(state, device);
    }
    if (version == 5U) {
        return loadCTM5(state, device);
    }
    if (version == 9U) {
        return loadCTM9(state, device);
    }

    return vchar64::Result<vchar64::ImportReport>::err(
        vchar64::ErrorCode::UnsupportedVersion,
        QStringLiteral("Unsupported CTM version %1").arg(version));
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
    bool v6_has_metadata_chunks = false;
    bool v6_variable_map_sizes = false;
    uint16_t v6_address_screen_colors = 0x4C00U;
    int v5_num_tiles = std::max(1, effective_chars / (tile_width * tile_height));
    int v5_colors_count = State::kLegacyTileColorsCount;
    uint16_t v5_address_tiles = 0x4800U;
    State::MapExportWidth v5_map_export_width = State::MapExportWidth::kAuto;

    if (header.version >= 5U) {
        if (!device.isSequential()) {
            const qint64 remaining = device.size() - device.pos();
            if (remaining < static_cast<qint64>(sizeof(VChar64V5ExtHeader))) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileTooSmall,
                    QStringLiteral("VChar64 v%1 file truncated before 16-byte extension header")
                        .arg(header.version));
            }
        }

        VChar64V5ExtHeader ext_header { };
        if (!ReadExactBytes(device, &ext_header, static_cast<qint64>(sizeof(ext_header)))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Failed to read VChar64 v%1 extension header").arg(header.version));
        }
        bytes_consumed += static_cast<qint64>(sizeof(ext_header));

        if (ext_header.tile_layout_mode > static_cast<uint8_t>(State::TILE_LAYOUT_ARBITRARY)) {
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
        if (staged_layout_mode == State::TILE_LAYOUT_FORMULA) {
            const int expected_formula_tiles = std::max(1, effective_chars / (tile_width * tile_height));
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
            v6_has_metadata_chunks = (ext_header.reserved[4] & kV6FlagHasMetadataChunks) != 0U;
            v6_variable_map_sizes = (ext_header.reserved[4] & kV6FlagVariableMapSizes) != 0U;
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

    State::ForegroundColorMode staged_fg_mode = State::FOREGROUND_COLOR_GLOBAL;
    const int color_buffer_capacity = std::max(max_allowed_tiles, v5_colors_count);
    State::TileColorsBuffer staged_colors = State::makeDefaultTileColorsBuffer(color_buffer_capacity);
    State::TileScreenColorsBuffer staged_tile_screen_colors = State::makeDefaultTileScreenColorsBuffer(color_buffer_capacity);
    QSize staged_map_size(40, 25);
    std::vector<QSize> staged_map_sizes;
    std::vector<State::MapBuffer> staged_maps;
    std::vector<State::ColorMapBuffer> staged_color_maps;
    std::vector<State::ScreenColorMapBuffer> staged_screen_color_maps;
    std::vector<uint16_t> staged_tile_table;
    // Initialize v1 maps fresh with space ($20) so high Arbitrary cells never leak
    // from a previously open document.
    staged_maps.emplace_back(State::MapBuffer(40U * 25U, uint16_t { 0x20U }));

    if (header.version >= 2U) {
        const uint8_t max_color_mode = is_v6 ? 3U : ((header.version >= 5U) ? 2U : 1U);
        if (header.color_mode > max_color_mode) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Invalid VChar64 color mode %1").arg(header.color_mode));
        }
        if (header.color_mode == 3U) {
            staged_fg_mode = State::FOREGROUND_COLOR_PER_CHAR_DEF;
        } else if (header.color_mode == 2U) {
            staged_fg_mode = State::FOREGROUND_COLOR_PER_CHAR;
        } else if (header.color_mode == 1U) {
            staged_fg_mode = State::FOREGROUND_COLOR_PER_TILE;
        } else {
            staged_fg_mode = State::FOREGROUND_COLOR_GLOBAL;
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
        if (total_map_cells > static_cast<uint64_t>(State::kMaxTotalMapCells)) {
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
        const uint64_t screen_colors_bytes = v6_has_screen_colors
            ? (static_cast<uint64_t>(v5_colors_count) + total_map_cells)
            : 0ULL;

        // Verify remaining device bytes before allocating staged_tile_table,
        // staged_maps, staged_color_maps, or staged_screen_color_maps so a
        // crafted header cannot trigger multi-gigabyte allocations.
        const uint64_t required_payload_bytes = (header.version >= 5U)
            ? (tile_table_bytes
                  + (static_cast<uint64_t>(v5_map_cell_width) + 1ULL) * total_map_cells
                  + screen_colors_bytes)
            : total_map_cells;
        if (!device.isSequential()) {
            const qint64 map_bytes_available = device.size() - device.pos();
            if (map_bytes_available < 0
                || static_cast<uint64_t>(map_bytes_available) < required_payload_bytes) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated VChar64 map, tile-table, or screen-color payload"));
            }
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
                for (uint16_t& char_idx : staged_tile_table) {
                    char_idx = qFromLittleEndian<quint16>(char_idx);
                    if (char_idx > max_valid_char) {
                        char_idx = max_valid_char;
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
                for (size_t i = 0U; i < static_cast<size_t>(tile_table_entries); ++i) {
                    uint16_t char_idx = raw_table[i];
                    if (char_idx > max_valid_char) {
                        char_idx = max_valid_char;
                        ++clamped_tile_chars;
                    }
                    staged_tile_table[i] = char_idx;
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
            for (uint8_t map_idx = 0U; map_idx < num_maps; ++map_idx) {
                std::array<uint8_t, 4> dims_raw { };
                if (!ReadExactBytes(device, dims_raw.data(), 4)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Truncated VChar64 v6 per-map dimension table"));
                }
                bytes_consumed += 4;
                const int w = static_cast<int>(qFromLittleEndian<quint16>(dims_raw.data()));
                const int h = static_cast<int>(qFromLittleEndian<quint16>(dims_raw.data() + 2));
                if (w < 1 || w > State::kMaxMapDim || h < 1 || h > State::kMaxMapDim) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::InvalidDimensions,
                        QStringLiteral("Invalid VChar64 v6 per-map dimensions %1x%2").arg(w).arg(h));
                }
                const uint64_t cells = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
                variable_total_cells += cells;
                if (cells > static_cast<uint64_t>(State::kMaxMapCells)
                    || variable_total_cells > static_cast<uint64_t>(State::kMaxTotalMapCells)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::InvalidDimensions,
                        QStringLiteral("VChar64 v6 variable map cell count exceeds maximum"));
                }
                staged_map_sizes[static_cast<size_t>(map_idx)] = QSize(w, h);
            }
            staged_map_size = staged_map_sizes[0];
        }

        staged_maps.clear();
        staged_maps.reserve(static_cast<size_t>(num_maps));
        const bool is_16bit_map = (header.version >= 5U && v5_map_cell_width == 2U);
        const bool clamp_to_num_tiles = (header.version >= 5U)
            && (staged_layout_mode == State::TILE_LAYOUT_ARBITRARY || is_v6);
        size_t clamped_map_cells = 0U;

        for (uint8_t map_idx = 0U; map_idx < num_maps; ++map_idx) {
            const QSize cur_size = staged_map_sizes[static_cast<size_t>(map_idx)];
            const size_t per_map_cells = static_cast<size_t>(cur_size.width()) * static_cast<size_t>(cur_size.height());
            const qint64 per_map_qint64 = static_cast<qint64>(per_map_cells);
            if (is_16bit_map) {
                State::MapBuffer decoded_map(per_map_cells, uint16_t { 0U });
                const qint64 per_map_le_bytes = static_cast<qint64>(per_map_cells * sizeof(uint16_t));
                if (!ReadExactBytes(device, decoded_map.data(), per_map_le_bytes)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Truncated VChar64 16-bit map payload"));
                }
                for (uint16_t& tile_idx : decoded_map) {
                    tile_idx = qFromLittleEndian<quint16>(tile_idx);
                    if (clamp_to_num_tiles && tile_idx >= static_cast<uint16_t>(v5_num_tiles)) {
                        tile_idx = static_cast<uint16_t>(v5_num_tiles - 1);
                        ++clamped_map_cells;
                    }
                }
                staged_maps.push_back(std::move(decoded_map));
                bytes_consumed += per_map_le_bytes;
            } else {
                std::vector<uint8_t> raw_map(per_map_cells, 0U);
                if (!ReadExactBytes(device, raw_map.data(), per_map_qint64)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Truncated VChar64 map payload"));
                }
                State::MapBuffer decoded_map(raw_map.begin(), raw_map.end());
                if (clamp_to_num_tiles) {
                    for (uint16_t& tile_idx : decoded_map) {
                        if (tile_idx >= static_cast<uint16_t>(v5_num_tiles)) {
                            tile_idx = static_cast<uint16_t>(v5_num_tiles - 1);
                            ++clamped_map_cells;
                        }
                    }
                }
                staged_maps.push_back(std::move(decoded_map));
                bytes_consumed += per_map_qint64;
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
            for (uint8_t map_idx = 0U; map_idx < num_maps; ++map_idx) {
                const QSize cur_size = staged_map_sizes[static_cast<size_t>(map_idx)];
                const size_t per_map_cells = static_cast<size_t>(cur_size.width()) * static_cast<size_t>(cur_size.height());
                const qint64 per_map_qint64 = static_cast<qint64>(per_map_cells);
                State::ColorMapBuffer color_map_buf(per_map_cells, 0U);
                if (!ReadExactBytes(device, color_map_buf.data(), per_map_qint64)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Truncated VChar64 color map payload"));
                }
                for (uint8_t& color_entry : color_map_buf) {
                    color_entry &= 0x0FU;
                }
                staged_color_maps.push_back(std::move(color_map_buf));
                bytes_consumed += per_map_qint64;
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

            staged_screen_color_maps.reserve(static_cast<size_t>(num_maps));
            for (uint8_t map_idx = 0U; map_idx < num_maps; ++map_idx) {
                const QSize cur_size = staged_map_sizes[static_cast<size_t>(map_idx)];
                const size_t per_map_cells = static_cast<size_t>(cur_size.width()) * static_cast<size_t>(cur_size.height());
                const qint64 per_map_qint64 = static_cast<qint64>(per_map_cells);
                State::ScreenColorMapBuffer screen_map_buf(per_map_cells, State::kDefaultScreenColor);
                if (!ReadExactBytes(device, screen_map_buf.data(), per_map_qint64)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Truncated VChar64 v6 screen-color map payload"));
                }
                staged_screen_color_maps.push_back(std::move(screen_map_buf));
                bytes_consumed += per_map_qint64;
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
    bool has_staged_flexi_grid_chunk = false;
    State::FlexiGridConfig staged_flexi_grid;
    bool has_staged_xopt_chunk = false;
    ParsedExtendedExportOptionsChunk staged_xopt;
    bool has_staged_anim_chunk = false;
    vchar64::AnimationSet staged_animations;
    bool has_staged_sprt_chunk = false;
    vchar64::SpriteBank staged_sprites;
    bool has_staged_hwp0_chunk = false;
    vchar64::HardwarePlatform staged_hardware_platform = vchar64::HardwarePlatform::kC64VicII;
    bool has_staged_kmap_chunk = false;
    vchar64::KeyMapConfig staged_key_map;
    if (v6_has_metadata_chunks) {
        while (!device.atEnd()) {
            std::array<char, 8> chunk_header { };
            if (!ReadExactBytes(device, chunk_header.data(), 8)) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated VChar64 v6 metadata chunk header"));
            }
            const quint32 chunk_len = qFromLittleEndian<quint32>(
                reinterpret_cast<const uchar*>(chunk_header.data() + 4));
            if (chunk_len > kMaxMetadataChunkBytes) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::HeaderOutOfBounds,
                    QStringLiteral("VChar64 v6 metadata chunk exceeds maximum size (%1 bytes)")
                        .arg(chunk_len));
            }
            if (!HasRemainingBytes(device, static_cast<uint64_t>(chunk_len))) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated VChar64 v6 metadata chunk payload"));
            }
            QByteArray chunk_payload(static_cast<qsizetype>(chunk_len), '\0');
            if (chunk_len > 0U
                && !ReadExactBytes(device, chunk_payload.data(), static_cast<qint64>(chunk_len))) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated VChar64 v6 metadata chunk payload"));
            }
            bytes_consumed += 8 + static_cast<qint64>(chunk_len);

            if (std::memcmp(chunk_header.data(), "MNAM", 4) == 0) {
                if (!ParseMapNamesChunk(chunk_payload, static_cast<int>(num_maps), &staged_map_names)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 MNAM metadata chunk"));
                }
            } else if (std::memcmp(chunk_header.data(), "KERN", 4) == 0) {
                if (!ParseFontKerningChunk(
                        chunk_payload,
                        v5_num_tiles,
                        tile_width * 8,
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
                        v5_num_tiles,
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
            } else if (std::memcmp(chunk_header.data(), "FGRD", 4) == 0) {
                if (!ParseFlexiGridChunk(chunk_payload, &staged_flexi_grid)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 FGRD metadata chunk"));
                }
                has_staged_flexi_grid_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "XOPT", 4) == 0) {
                if (!ParseExtendedExportOptionsChunk(chunk_payload, &staged_xopt)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 XOPT metadata chunk"));
                }
                has_staged_xopt_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "ANIM", 4) == 0) {
                if (!vchar64::DeserializeAnimationChunk(chunk_payload, &staged_animations)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 ANIM metadata chunk"));
                }
                has_staged_anim_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "SPRT", 4) == 0) {
                if (!vchar64::DeserializeSpriteBankChunk(chunk_payload, &staged_sprites)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 SPRT metadata chunk"));
                }
                has_staged_sprt_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "HWP0", 4) == 0) {
                if (!vchar64::DeserializeHardwareProfileChunk(
                        chunk_payload,
                        &staged_hardware_platform)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 HWP0 metadata chunk"));
                }
                has_staged_hwp0_chunk = true;
            } else if (std::memcmp(chunk_header.data(), "KMAP", 4) == 0) {
                if (!vchar64::DeserializeKeyMapChunk(chunk_payload, &staged_key_map)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Malformed VChar64 v6 KMAP metadata chunk"));
                }
                has_staged_kmap_chunk = true;
            } else {
                report.warnings.append(
                    QStringLiteral("Skipped unrecognized VChar64 v6 metadata chunk."));
            }
        }
    }

    State::ExportProperties staged_export_props { };
    State::KeyboardMapping staged_keyboard_mapping = State::KEYBOARD_MAPPING_C64;

    if (header.version >= 3U) {
        if (header.export_format > static_cast<uint8_t>(State::EXPORT_FORMAT_C)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Invalid VChar64 export format %1").arg(header.export_format));
        }

        staged_export_props.addresses[0] = qFromLittleEndian<quint16>(header.address_charset);
        staged_export_props.addresses[1] = qFromLittleEndian<quint16>(header.address_map);
        staged_export_props.addresses[2] = qFromLittleEndian<quint16>(header.address_attribs);
        staged_export_props.addresses[3] = (header.version >= 5U) ? v5_address_tiles : uint16_t { 0x4800U };
        staged_export_props.addresses[4] = is_v6 ? v6_address_screen_colors : uint16_t { 0x4C00U };
        staged_export_props.format = static_cast<State::ExportFormat>(header.export_format);
        staged_export_props.mapWidth = (header.version >= 5U)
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
        staged_export_props.features = static_cast<uint8_t>(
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
    // VChar64Header populates staged_export_props so header decoding cannot
    // overwrite bits 8..10 or addresses[5..7].
    if (has_staged_kerning_chunk) {
        staged_export_props.addresses[5] = staged_kerning_chunk.address_kerning;
        if (staged_kerning_chunk.export_kerning_checked) {
            staged_export_props.features = static_cast<uint16_t>(
                staged_export_props.features | State::EXPORT_FEATURE_KERNING);
        }
    }
    if (has_staged_char_materials_chunk) {
        staged_export_props.addresses[6] = staged_char_materials_chunk.address_materials;
        if (staged_char_materials_chunk.export_enabled) {
            staged_export_props.features = static_cast<uint16_t>(
                staged_export_props.features | State::EXPORT_FEATURE_CHAR_MATERIALS);
        }
    }
    if (has_staged_tile_tags_chunk) {
        staged_export_props.addresses[7] = staged_tile_tags_chunk.address_tile_tags;
        if (staged_tile_tags_chunk.export_enabled) {
            staged_export_props.features = static_cast<uint16_t>(
                staged_export_props.features | State::EXPORT_FEATURE_TILE_TAGS);
        }
    }
    if (has_staged_xopt_chunk) {
        staged_export_props.features = static_cast<uint16_t>(
            staged_export_props.features | (staged_xopt.features_high_mask & State::EXPORT_FEATURE_ENTITIES));
        staged_export_props.entitiesAddress = staged_xopt.entities_address;
        staged_export_props.asmDialect = staged_xopt.asm_dialect;
        staged_export_props.mapExportOrder = staged_xopt.map_export_order;
        staged_export_props.rleCompressMap = staged_xopt.rle_compress_map;
        staged_export_props.bundleSingleFile = staged_xopt.bundle_single_file;
        staged_export_props.entitySortOrder = staged_xopt.entity_sort_order;
    }

    const State::TileProperties tile_props = (header.version >= 5U && staged_layout_mode == State::TILE_LAYOUT_ARBITRARY)
        ? State::TileProperties { QSize(tile_width, tile_height), 1, State::TILE_LAYOUT_ARBITRARY, v5_num_tiles }
        : State::TileProperties { QSize(tile_width, tile_height), interleaved, State::TILE_LAYOUT_FORMULA, 0 };
    const bool assigned = v6_variable_map_sizes
        ? state.assignImportedBuffersVariableMaps(
              staged_charset,
              staged_colors,
              std::move(staged_map_sizes),
              std::move(staged_maps),
              std::move(staged_color_maps),
              tile_props,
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
              tile_props,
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
    state.setForegroundColorModeDirect(staged_fg_mode);
    state.setExportPropertiesDirect(staged_export_props);
    state.setKeyboardMappingDirect(staged_keyboard_mapping);
    for (size_t i = 0U; i < staged_map_names.size(); ++i) {
        state.setMapNameDirect(static_cast<int>(i), staged_map_names[i]);
    }
    // Commit staged metadata after assignImportedBuffers(), which clears prior
    // kerning, per-char colors, materials, tile tags, and tile names as part of
    // its atomic buffer reset.
    if (has_staged_kerning_chunk) {
        state.setFontKerningDirect(staged_kerning_chunk.table);
    }
    if (has_staged_char_colors_chunk) {
        state.setCharColorsDirect(
            staged_char_colors_chunk.char_colors.data(),
            staged_char_colors_chunk.char_colors.size());
        if (staged_char_colors_chunk.has_screen_colors) {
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
    if (has_staged_terrain_sets_chunk) {
        state.setTerrainSetsDirect(staged_terrain_sets);
    }
    if (has_staged_map_color_overrides_chunk) {
        for (size_t i = 0U; i < staged_map_color_overrides.size(); ++i) {
            state.setMapColorOverrideDirect(static_cast<int>(i), staged_map_color_overrides[i]);
        }
    }
    if (has_staged_flexi_grid_chunk) {
        state.setFlexiGridDirect(staged_flexi_grid);
    }
    if (has_staged_entities_chunk) {
        state.setEntityDataDirect(std::move(staged_entity_types), std::move(staged_entity_layers));
    }
    if (has_staged_anim_chunk) {
        state.setAnimationSetDirect(std::move(staged_animations));
    }
    if (has_staged_sprt_chunk) {
        state.setSpriteBankDirect(std::move(staged_sprites));
    }
    if (has_staged_hwp0_chunk) {
        state.setHardwarePlatformDirect(staged_hardware_platform);
    }
    if (has_staged_kmap_chunk) {
        state.setKeyMapConfigDirect(staged_key_map);
    }

    report.bytesRead = bytes_consumed;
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
    std::array<uint8_t, 2> addr_bytes { };
    if (!ReadExactBytes(device, addr_bytes.data(), static_cast<qint64>(addr_bytes.size()))
        || !ReadExactBytes(device, data.bitmap.data(), static_cast<qint64>(data.bitmap.size()))
        || !ReadExactBytes(device, data.screenRam.data(), static_cast<qint64>(data.screenRam.size()))
        || !ReadExactBytes(device, data.colorRam.data(), static_cast<qint64>(data.colorRam.size()))) {
        return vchar64::Result<KoalaBitmapData>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed to read Koala payload segments"));
    }

    data.loadAddress = qFromLittleEndian<quint16>(addr_bytes.data());
    for (uint8_t& color_entry : data.colorRam) {
        color_entry &= 0x0FU;
    }

    if (remaining == KoalaBitmapData::kMaxFileSize) {
        uint8_t raw_bg = 0U;
        if (!ReadExactBytes(device, &raw_bg, 1)) {
            return vchar64::Result<KoalaBitmapData>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Failed to read trailing Koala background byte"));
        }
        data.backgroundColor = static_cast<uint8_t>(raw_bg & 0x0FU);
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

vchar64::Result<vchar64::ImportReport> StateImport::parseVICESnapshot(
    QIODevice& device,
    uint8_t* buffer_64k,
    uint16_t* out_charset_address,
    uint16_t* out_screen_ram_address,
    uint8_t* out_color_ram_buf,
    uint8_t* out_vic_registers_buf)
{
    if (buffer_64k == nullptr
        || out_charset_address == nullptr
        || out_screen_ram_address == nullptr
        || out_color_ram_buf == nullptr
        || out_vic_registers_buf == nullptr) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Null output buffer passed to parseVICESnapshot"));
    }

    if (!EnsureOpenReadOnly(device)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open VICE snapshot device for reading"));
    }

    const qint64 file_size = device.size();
    if (file_size < static_cast<qint64>(sizeof(VICESnapshotHeader))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("VICE snapshot smaller than 37-byte header"));
    }

    if (!device.seek(0)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed to seek to beginning of VICE snapshot"));
    }

    VICESnapshotHeader header { };
    if (!ReadExactBytes(device, &header, static_cast<qint64>(sizeof(header)))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed to read VICE snapshot header"));
    }

    if (std::memcmp(header.id, kViceHeaderMagic.data(), kViceHeaderMagic.size()) != 0) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidMagic,
            QStringLiteral("Invalid VICE snapshot header magic"));
    }

    // Optional 21-byte VICE Version block immediately following the main header.
    const qint64 pos_after_header = device.pos();
    if (file_size - pos_after_header >= static_cast<qint64>(sizeof(VICESnapshotVersion))) {
        VICESnapshotVersion version { };
        if (!ReadExactBytes(device, &version, static_cast<qint64>(sizeof(version)))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to inspect VICE version header"));
        }
        if (std::memcmp(version.id, kViceVersionMagic.data(), kViceVersionMagic.size()) != 0) {
            if (!device.seek(pos_after_header)) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Failed to rewind after optional VICE version check"));
            }
        }
    }

    qint64 module_start_offset = device.pos();
    qint64 c64mem_offset = -1;
    qint64 c64mem_payload_size = 0;
    qint64 c128mem_offset = -1;
    qint64 c128mem_payload_size = 0;
    qint64 cia2_offset = -1;
    qint64 cia2_payload_size = 0;
    qint64 vic2_offset = -1;
    qint64 vic2_payload_size = 0;

    while (module_start_offset < file_size) {
        if (file_size - module_start_offset < static_cast<qint64>(sizeof(VICESnapshotModule))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Truncated VICE module header at offset %1").arg(module_start_offset));
        }

        VICESnapshotModule module { };
        if (!ReadExactBytes(device, &module, static_cast<qint64>(sizeof(module)))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to read VICE module header"));
        }

        const uint32_t module_length = qFromLittleEndian<quint32>(module.length);
        if (module_length < sizeof(VICESnapshotModule)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Corrupt VICE module length (%1 < %2)")
                    .arg(module_length)
                    .arg(sizeof(VICESnapshotModule)));
        }

        const qint64 next_module_offset = module_start_offset + static_cast<qint64>(module_length);
        if (next_module_offset > file_size) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Truncated VICE module payload extends past EOF"));
        }

        const qint64 payload_offset = device.pos();
        const qint64 payload_size = next_module_offset - payload_offset;

        if (c64mem_offset == -1
            && std::memcmp(module.moduleName, kViceC64Mem, sizeof(kViceC64Mem)) == 0) {
            c64mem_offset = payload_offset;
            c64mem_payload_size = payload_size;
        } else if (c128mem_offset == -1
            && std::memcmp(module.moduleName, kViceC128Mem, sizeof(kViceC128Mem)) == 0) {
            c128mem_offset = payload_offset;
            c128mem_payload_size = payload_size;
        } else if (cia2_offset == -1
            && std::memcmp(module.moduleName, kViceCia2, sizeof(kViceCia2)) == 0) {
            cia2_offset = payload_offset;
            cia2_payload_size = payload_size;
        } else if (vic2_offset == -1
            && std::memcmp(module.moduleName, kViceVicII, sizeof(kViceVicII)) == 0) {
            vic2_offset = payload_offset;
            vic2_payload_size = payload_size;
        }

        module_start_offset = next_module_offset;
        if (module_start_offset < file_size && !device.seek(module_start_offset)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to seek to next VICE module"));
        }
    }

    if ((c64mem_offset == -1 && c128mem_offset == -1) || cia2_offset == -1 || vic2_offset == -1) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Missing required VICE C64MEM/C128MEM, CIA2, or VIC-II module"));
    }

    // Validate all required module sizes before reading or touching caller output buffers.
    if (c64mem_offset != -1) {
        if (c64mem_payload_size < static_cast<qint64>(sizeof(VICESnapshotC64Mem))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Truncated VICE C64MEM module"));
        }
    } else if (c128mem_payload_size < static_cast<qint64>(sizeof(VICESnapshotC128Mem))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Truncated VICE C128MEM module"));
    }
    if (cia2_payload_size < kMinCia2PayloadSize) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Truncated VICE CIA2 module"));
    }
    if (vic2_payload_size < static_cast<qint64>(sizeof(VICESnapshotVICII))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Truncated VICE VIC-II module"));
    }

    // Read small CIA2 and VIC-II payloads first before heap-allocating 64 KB / 256 KB RAM.
    if (!device.seek(cia2_offset)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Failed to seek to VICE CIA2 module"));
    }
    VICESnapshotCIA2 cia2 { };
    const qint64 cia2_bytes_to_read = std::min<qint64>(
        cia2_payload_size,
        static_cast<qint64>(sizeof(VICESnapshotCIA2)));
    if (!ReadExactBytes(device, &cia2, cia2_bytes_to_read)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Failed to read VICE CIA2 payload"));
    }

    if (!device.seek(vic2_offset)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Failed to seek to VICE VIC-II module"));
    }
    VICESnapshotVICII vic2 { };
    if (!ReadExactBytes(device, &vic2, static_cast<qint64>(sizeof(VICESnapshotVICII)))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Failed to read VICE VIC-II payload"));
    }

    // Stage 64 KB RAM into a heap struct so caller buffers stay untouched on read failure.
    std::unique_ptr<VICESnapshotC64Mem> c64mem;
    std::unique_ptr<VICESnapshotC128Mem> c128mem;
    const uint8_t* staged_ram = nullptr;
    if (c64mem_offset != -1) {
        if (!device.seek(c64mem_offset)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to seek to VICE C64MEM module"));
        }
        c64mem = std::make_unique<VICESnapshotC64Mem>();
        if (!ReadExactBytes(device, c64mem.get(), static_cast<qint64>(sizeof(VICESnapshotC64Mem)))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to read VICE C64MEM payload"));
        }
        staged_ram = c64mem->ram;
    } else {
        if (!device.seek(c128mem_offset)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to seek to VICE C128MEM module"));
        }
        c128mem = std::make_unique<VICESnapshotC128Mem>();
        if (!ReadExactBytes(device, c128mem.get(), static_cast<qint64>(sizeof(VICESnapshotC128Mem)))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to read VICE C128MEM payload"));
        }
        staged_ram = c128mem->ram;
    }

    // All required modules read cleanly: commit all caller output buffers atomically.
    std::memcpy(buffer_64k, staged_ram, 65536U);
    const uint16_t bank_addr = static_cast<uint16_t>((3U - (cia2.ora & 0x03U)) * 16384U);

    if (std::memcmp(kSeuckSignature, &buffer_64k[0x3FDC], sizeof(kSeuckSignature) - 1U) == 0) {
        *out_charset_address = 0xF800U;
        *out_screen_ram_address = 0xEC00U;
    } else {
        const uint16_t charset_offset = static_cast<uint16_t>(
            ((vic2.registers[0x18] & 0x0EU) >> 1U) * 2048U);
        *out_charset_address = static_cast<uint16_t>(bank_addr + charset_offset);

        const uint16_t screen_offset = static_cast<uint16_t>((vic2.registers[0x18] >> 4U) * 1024U);
        *out_screen_ram_address = static_cast<uint16_t>(bank_addr + screen_offset);
    }

    for (size_t i = 0; i < sizeof(vic2.color_ram); ++i) {
        out_color_ram_buf[i] = static_cast<uint8_t>(vic2.color_ram[i] & 0x0FU);
    }
    std::memcpy(out_vic_registers_buf, vic2.registers, sizeof(vic2.registers));

    vchar64::ImportReport report;
    report.bytesRead = file_size;
    return vchar64::Result<vchar64::ImportReport>::ok(std::move(report));
}

vchar64::Result<vchar64::ImportReport> StateImport::parseVICESnapshot(
    const QString& filename,
    uint8_t* buffer_64k,
    uint16_t* out_charset_address,
    uint16_t* out_screen_ram_address,
    uint8_t* out_color_ram_buf,
    uint8_t* out_vic_registers_buf)
{
    return OpenAndParseFile<vchar64::ImportReport>(
        filename,
        [buffer_64k,
            out_charset_address,
            out_screen_ram_address,
            out_color_ram_buf,
            out_vic_registers_buf](QFile& file) {
            return parseVICESnapshot(
                file,
                buffer_64k,
                out_charset_address,
                out_screen_ram_address,
                out_color_ram_buf,
                out_vic_registers_buf);
        });
}

vchar64::Result<vchar64::ImportReport> StateImport::loadCTM4(State& state, QIODevice& device)
{
    const qint64 remaining = device.size() - device.pos();
    if (remaining < static_cast<qint64>(sizeof(CTMHeader4))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("CTM v4 file smaller than 24-byte header"));
    }

    CTMHeader4 header { };
    if (!ReadExactBytes(device, &header, static_cast<qint64>(sizeof(header)))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed to read CTM v4 header"));
    }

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

    const qint64 cell_attribs_size = static_cast<qint64>(num_tiles)
        * static_cast<qint64>(tile_width)
        * static_cast<qint64>(tile_height);

    if (header.color_mode == 0U) {
        if (!ReadClampedCtmCharAttribs(
                device,
                num_chars,
                nullptr,
                &staged_char_materials,
                report,
                QStringLiteral("CTM v4 char attribute"),
                bytes_consumed)
            || !SkipExactBytes(device, cell_attribs_size)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v4 attribute blocks"));
        }
        bytes_consumed += cell_attribs_size;
    } else if (header.color_mode == 1U) {
        if (!ReadClampedCtmCharAttribs(
                device,
                num_chars,
                nullptr,
                &staged_char_materials,
                report,
                QStringLiteral("CTM v4 char attribute"),
                bytes_consumed)
            || !SkipExactBytes(device, cell_attribs_size)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v4 char/cell attribute blocks"));
        }
        bytes_consumed += cell_attribs_size;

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
                &staged_char_colors,
                &staged_char_materials,
                report,
                QStringLiteral("CTM v4 char attribute"),
                bytes_consumed)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v4 char attribute block"));
        }
        if (!SkipExactBytes(device, cell_attribs_size)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v4 cell attribute block"));
        }
        bytes_consumed += cell_attribs_size;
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

    const State::CharacterMode target_mode = (header.vic_res != 0U)
        ? State::CHARACTER_MODE_MULTICOLOR
        : State::CHARACTER_MODE_HIRES;
    const State::TileProperties tile_props { QSize(tile_width, tile_height), 1 };
    if (!state.assignImportedBuffers(
            staged_charset,
            staged_colors,
            QSize(map_width, map_height),
            { std::move(staged_map) },
            { },
            tile_props,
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
    State::ForegroundColorMode target_fg_mode = State::FOREGROUND_COLOR_GLOBAL;
    if (header.color_mode == 1U) {
        target_fg_mode = State::FOREGROUND_COLOR_PER_TILE;
    } else if (header.color_mode == 2U) {
        target_fg_mode = State::FOREGROUND_COLOR_PER_CHAR_DEF;
    }
    state.setForegroundColorModeDirect(target_fg_mode);
    if (header.color_mode == 2U) {
        state.setCharColorsDirect(staged_char_colors.data(), staged_char_colors.size());
    }
    if (!staged_char_materials.empty()) {
        state.setCharMaterialsDirect(staged_char_materials.data(), staged_char_materials.size());
    }

    report.bytesRead = bytes_consumed;
    return vchar64::Result<vchar64::ImportReport>::ok(std::move(report));
}

vchar64::Result<vchar64::ImportReport> StateImport::loadCTM5(State& state, QIODevice& device)
{
    const qint64 remaining = device.size() - device.pos();
    if (remaining < static_cast<qint64>(sizeof(CTMHeader5))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("CTM v5 file smaller than 20-byte header"));
    }

    CTMHeader5 header { };
    if (!ReadExactBytes(device, &header, static_cast<qint64>(sizeof(header)))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed to read CTM v5 header"));
    }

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
    State::CharColorsBuffer* const char_attribs_colors = (header.color_mode == 2U)
        ? &staged_char_colors
        : nullptr;
    if (!ReadClampedCtmCharAttribs(
            device,
            num_chars,
            char_attribs_colors,
            &staged_char_materials,
            report,
            QStringLiteral("CTM v5 char attribute"),
            bytes_consumed,
            State::kLegacyTileColorsCount)) {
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
        for (size_t i = 0U; i < tile_table_cells; ++i) {
            const uint16_t raw_char = qFromLittleEndian<quint16>(raw_tile_data[i]);
            if (raw_char > 255U) {
                ++clamped_tile_chars;
                staged_tile_table[i] = uint8_t { 255U };
            } else {
                staged_tile_table[i] = static_cast<uint8_t>(raw_char);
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
        for (uint16_t& tile_index : staged_map) {
            tile_index = qFromLittleEndian<quint16>(tile_index);
            if (tile_index > 255U) {
                ++clamped_map_cells;
            }
            tile_index = static_cast<uint16_t>(tile_index & 0xFFU);
        }
        if (clamped_map_cells > 0U) {
            report.warnings.append(
                QStringLiteral("Clamped %1 CTM v5 map cell(s) exceeding tile index 255.")
                    .arg(clamped_map_cells));
        }
    }

    const State::CharacterMode target_mode = ((header.flags & 0x04U) != 0U)
        ? State::CHARACTER_MODE_MULTICOLOR
        : State::CHARACTER_MODE_HIRES;
    const State::TileProperties tile_props = is_unexpanded_tiles
        ? State::TileProperties { QSize(tile_width, tile_height), 1, State::TILE_LAYOUT_ARBITRARY, effective_tiles }
        : State::TileProperties { QSize(tile_width, tile_height), 1 };
    if (!state.assignImportedBuffers(
            staged_charset,
            staged_colors,
            QSize(map_width, map_height),
            { std::move(staged_map) },
            { },
            tile_props,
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
    State::ForegroundColorMode target_fg_mode = State::FOREGROUND_COLOR_GLOBAL;
    if (header.color_mode == 1U) {
        target_fg_mode = State::FOREGROUND_COLOR_PER_TILE;
    } else if (header.color_mode == 2U) {
        target_fg_mode = State::FOREGROUND_COLOR_PER_CHAR_DEF;
    }
    state.setForegroundColorModeDirect(target_fg_mode);
    if (header.color_mode == 2U) {
        state.setCharColorsDirect(staged_char_colors.data(), staged_char_colors.size());
    }
    if (!staged_char_materials.empty()) {
        state.setCharMaterialsDirect(staged_char_materials.data(), staged_char_materials.size());
    }

    report.bytesRead = bytes_consumed;
    return vchar64::Result<vchar64::ImportReport>::ok(std::move(report));
}

vchar64::Result<vchar64::ImportReport> StateImport::loadCTM9(State& state, QIODevice& device)
{
    if (!device.isSequential()) {
        const qint64 remaining = device.size() - device.pos();
        if (remaining < static_cast<qint64>(sizeof(CTMHeader9))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileTooSmall,
                QStringLiteral("CTM v9 file smaller than 19-byte header"));
        }
    }

    CTMHeader9 header { };
    if (!ReadExactBytes(device, &header, static_cast<qint64>(sizeof(header)))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed to read CTM v9 header"));
    }

    if (header.display_mode > static_cast<uint8_t>(Ctm9DisplayMode::kBitmapMc)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("Unsupported CTM v9 display mode %1").arg(header.display_mode));
    }

    const Ctm9DisplayMode display_mode = static_cast<Ctm9DisplayMode>(header.display_mode);
    const bool is_bitmap_hires = (display_mode == Ctm9DisplayMode::kBitmapHr);
    const bool is_bitmap_mc = (display_mode == Ctm9DisplayMode::kBitmapMc);
    const bool is_bitmap = is_bitmap_hires || is_bitmap_mc;
    const int bitmap_color_stride = is_bitmap_hires ? 2 : 3;
    const int max_chars = is_bitmap ? State::kMaxBitmapChars : 256;
    const int max_allowed_tiles = is_bitmap ? State::kMaxBitmapTiles : State::kMaxArbitraryTiles;
    const bool has_tile_system = (header.keymap_and_flags & 0x01U) != 0U;

    if (header.color_method > 2U) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("Unsupported CTM v9 color method %1").arg(header.color_method));
    }
    if (header.color_method == 1U && !has_tile_system) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("CTM v9 per-tile color method requires Tile System to be enabled"));
    }

    vchar64::ImportReport report;
    qint64 bytes_consumed = static_cast<qint64>(sizeof(header));
    uint8_t next_block_index = 0U;

    // Block 0: Charset data ($DA $B0, 16-bit LE count - 1, 8 * num_chars bytes).
    const vchar64::Result<void> charset_marker = ReadCtm9BlockMarker(
        device,
        next_block_index,
        bytes_consumed);
    if (!charset_marker.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            charset_marker.error().code,
            charset_marker.error().detail);
    }

    std::array<uint8_t, 2> raw_char_count { };
    if (!ReadExactBytes(device, raw_char_count.data(), static_cast<qint64>(raw_char_count.size()))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v9 charset count"));
    }
    bytes_consumed += static_cast<qint64>(raw_char_count.size());
    const int num_chars = static_cast<int>(qFromLittleEndian<quint16>(raw_char_count.data())) + 1;
    const int effective_chars = is_bitmap ? std::clamp(num_chars, 1, max_chars) : 256;

    State::CharsetBuffer staged_charset { };
    if (!ReadClampedCharset(
            device,
            num_chars,
            staged_charset,
            report,
            bytes_consumed,
            max_chars,
            is_bitmap)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v9 charset payload"));
    }

    // Block 1: Charset materials ($DA $B1, num_chars bytes, 4-bit masked).
    const vchar64::Result<void> materials_marker = ReadCtm9BlockMarker(
        device,
        next_block_index,
        bytes_consumed);
    if (!materials_marker.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            materials_marker.error().code,
            materials_marker.error().detail);
    }
    std::vector<uint8_t> staged_char_materials;
    if (!ReadClampedCtm9ByteMetadata(
            device,
            num_chars,
            effective_chars,
            State::kMaxCharMaterial,
            staged_char_materials,
            bytes_consumed)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v9 charset materials block"));
    }

    State::TileColorsBuffer staged_colors = State::makeDefaultTileColorsBuffer(max_allowed_tiles);
    State::TileScreenColorsBuffer staged_screen_colors = State::makeDefaultTileScreenColorsBuffer(max_allowed_tiles);
    State::CharColorsBuffer staged_char_colors = State::makeDefaultCharColorsBuffer(effective_chars);
    State::CharScreenColorsBuffer staged_char_screen_colors = is_bitmap
        ? State::makeDefaultCharScreenColorsBuffer(effective_chars)
        : State::CharScreenColorsBuffer { };

    // Optional Block: Charset colours (present only when color_method == 2).
    if (header.color_method == 2U) {
        const vchar64::Result<void> char_colors_marker = ReadCtm9BlockMarker(
            device,
            next_block_index,
            bytes_consumed);
        if (!char_colors_marker.isOk()) {
            return vchar64::Result<vchar64::ImportReport>::err(
                char_colors_marker.error().code,
                char_colors_marker.error().detail);
        }

        if (is_bitmap) {
            if (!ReadClampedCtm9BitmapColors(
                    device,
                    num_chars,
                    bitmap_color_stride,
                    staged_char_colors,
                    staged_char_screen_colors,
                    report,
                    QStringLiteral("CTM v9 charset color"),
                    bytes_consumed,
                    effective_chars)) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated CTM v9 charset color block"));
            }
        } else if (!ReadClampedTileColors(
                       device,
                       num_chars,
                       staged_char_colors,
                       report,
                       QStringLiteral("CTM v9 charset color"),
                       bytes_consumed,
                       effective_chars)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v9 charset color block"));
        }
    }

    int tile_width = 1;
    int tile_height = 1;
    int effective_tiles = 0;
    std::vector<uint16_t> staged_tile_table;
    std::vector<uint8_t> staged_tile_tags;
    std::vector<QString> staged_tile_names;

    // Optional Tile System blocks: tile data, optional tile colours, tile tags,
    // and NUL-terminated tile names.
    if (has_tile_system) {
        const vchar64::Result<void> tile_data_marker = ReadCtm9BlockMarker(
            device,
            next_block_index,
            bytes_consumed);
        if (!tile_data_marker.isOk()) {
            return vchar64::Result<vchar64::ImportReport>::err(
                tile_data_marker.error().code,
                tile_data_marker.error().detail);
        }

        std::array<uint8_t, 4> tile_header { };
        if (!ReadExactBytes(device, tile_header.data(), static_cast<qint64>(tile_header.size()))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v9 tile block header"));
        }
        bytes_consumed += static_cast<qint64>(tile_header.size());

        const int num_tiles = static_cast<int>(qFromLittleEndian<quint16>(tile_header.data())) + 1;
        tile_width = static_cast<int>(tile_header[2]);
        tile_height = static_cast<int>(tile_header[3]);
        if (tile_width < 1 || tile_width > State::MAX_TILE_WIDTH
            || tile_height < 1 || tile_height > State::MAX_TILE_HEIGHT
            || (tile_width * tile_height) > State::kMaxTileArea) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Invalid CTM v9 tile dimensions %1x%2")
                    .arg(tile_width)
                    .arg(tile_height));
        }

        effective_tiles = std::min(num_tiles, max_allowed_tiles);
        if (num_tiles > max_allowed_tiles) {
            report.warnings.append(
                QStringLiteral("Clamped CTM v9 tile count from %1 to %2.")
                    .arg(num_tiles)
                    .arg(max_allowed_tiles));
        }

        const uint64_t total_tile_bytes = static_cast<uint64_t>(num_tiles)
            * static_cast<uint64_t>(tile_width)
            * static_cast<uint64_t>(tile_height)
            * static_cast<uint64_t>(sizeof(uint16_t));
        if (!device.isSequential()) {
            const qint64 tile_bytes_available = device.size() - device.pos();
            if (tile_bytes_available < 0
                || static_cast<uint64_t>(tile_bytes_available) < total_tile_bytes) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated CTM v9 tile composition table"));
            }
        }

        const size_t tile_table_cells = static_cast<size_t>(effective_tiles)
            * static_cast<size_t>(tile_width)
            * static_cast<size_t>(tile_height);
        std::vector<uint16_t> raw_tile_data(tile_table_cells, uint16_t { 0U });
        const qint64 tile_data_bytes = static_cast<qint64>(tile_table_cells * sizeof(uint16_t));
        if (!ReadExactBytes(device, raw_tile_data.data(), tile_data_bytes)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v9 tile composition table"));
        }
        bytes_consumed += tile_data_bytes;

        staged_tile_table.resize(tile_table_cells, uint16_t { 0U });
        const uint16_t max_valid_char = static_cast<uint16_t>(effective_chars - 1);
        size_t clamped_tile_chars = 0U;
        for (size_t cell_offset = 0U; cell_offset < tile_table_cells; ++cell_offset) {
            const uint16_t raw_char = qFromLittleEndian<quint16>(raw_tile_data[cell_offset]);
            if (raw_char > max_valid_char) {
                ++clamped_tile_chars;
                staged_tile_table[cell_offset] = max_valid_char;
            } else {
                staged_tile_table[cell_offset] = raw_char;
            }
        }
        if (clamped_tile_chars > 0U) {
            report.warnings.append(
                QStringLiteral("Clamped %1 CTM v9 tile sub-char index(es) exceeding %2.")
                    .arg(clamped_tile_chars)
                    .arg(max_valid_char));
        }

        if (num_tiles > effective_tiles) {
            const qint64 excess_tile_bytes = static_cast<qint64>(num_tiles - effective_tiles)
                * static_cast<qint64>(tile_width)
                * static_cast<qint64>(tile_height)
                * static_cast<qint64>(sizeof(uint16_t));
            if (!SkipExactBytes(device, excess_tile_bytes)) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated CTM v9 excess tile composition table"));
            }
            bytes_consumed += excess_tile_bytes;
        }

        // Optional tile colours block (present only when color_method == 1).
        if (header.color_method == 1U) {
            const vchar64::Result<void> tile_colors_marker = ReadCtm9BlockMarker(
                device,
                next_block_index,
                bytes_consumed);
            if (!tile_colors_marker.isOk()) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    tile_colors_marker.error().code,
                    tile_colors_marker.error().detail);
            }

            if (is_bitmap) {
                if (!ReadClampedCtm9BitmapColors(
                        device,
                        num_tiles,
                        bitmap_color_stride,
                        staged_colors,
                        staged_screen_colors,
                        report,
                        QStringLiteral("CTM v9 tile color"),
                        bytes_consumed,
                        max_allowed_tiles)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Truncated CTM v9 tile color block"));
                }
            } else if (!ReadClampedTileColors(
                           device,
                           num_tiles,
                           staged_colors,
                           report,
                           QStringLiteral("CTM v9 tile color"),
                           bytes_consumed,
                           State::kMaxArbitraryTiles)) {
                return vchar64::Result<vchar64::ImportReport>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Truncated CTM v9 tile color block"));
            }
        }

        // Tile tags block (num_tiles bytes, clamped to effective_tiles).
        const vchar64::Result<void> tile_tags_marker = ReadCtm9BlockMarker(
            device,
            next_block_index,
            bytes_consumed);
        if (!tile_tags_marker.isOk()) {
            return vchar64::Result<vchar64::ImportReport>::err(
                tile_tags_marker.error().code,
                tile_tags_marker.error().detail);
        }
        if (!ReadClampedCtm9ByteMetadata(
                device,
                num_tiles,
                effective_tiles,
                0xFFU,
                staged_tile_tags,
                bytes_consumed)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v9 tile tags block"));
        }

        // Tile names block (num_tiles NUL-terminated ASCII strings, clamped to effective_tiles).
        const vchar64::Result<void> tile_names_marker = ReadCtm9BlockMarker(
            device,
            next_block_index,
            bytes_consumed);
        if (!tile_names_marker.isOk()) {
            return vchar64::Result<vchar64::ImportReport>::err(
                tile_names_marker.error().code,
                tile_names_marker.error().detail);
        }
        if (!ReadCtm9TileNames(
                device,
                num_tiles,
                effective_tiles,
                staged_tile_names,
                bytes_consumed)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated or unterminated CTM v9 tile names block"));
        }
    }

    // Final Block: Map data (16-bit LE width, 16-bit LE height, 16-bit LE cells).
    const vchar64::Result<void> map_marker = ReadCtm9BlockMarker(
        device,
        next_block_index,
        bytes_consumed);
    if (!map_marker.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            map_marker.error().code,
            map_marker.error().detail);
    }

    std::array<uint8_t, 4> map_header { };
    if (!ReadExactBytes(device, map_header.data(), static_cast<qint64>(map_header.size()))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v9 map block header"));
    }
    bytes_consumed += static_cast<qint64>(map_header.size());

    const int map_width = static_cast<int>(qFromLittleEndian<quint16>(map_header.data()));
    const int map_height = static_cast<int>(qFromLittleEndian<quint16>(map_header.data() + 2));
    if (map_width < 1 || map_width > State::kMaxMapDim
        || map_height < 1 || map_height > State::kMaxMapDim) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Invalid CTM v9 map dimensions %1x%2")
                .arg(map_width)
                .arg(map_height));
    }

    const uint64_t map_cell_count = static_cast<uint64_t>(map_width)
        * static_cast<uint64_t>(map_height);
    if (map_cell_count > static_cast<uint64_t>(State::kMaxMapCells)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("CTM v9 map cell count exceeds maximum"));
    }

    const uint64_t required_map_bytes = map_cell_count * static_cast<uint64_t>(sizeof(uint16_t));
    if (!device.isSequential()) {
        const qint64 map_bytes_available = device.size() - device.pos();
        if (map_bytes_available < 0
            || static_cast<uint64_t>(map_bytes_available) < required_map_bytes) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v9 16-bit map payload"));
        }
    }

    State::MapBuffer staged_map(static_cast<size_t>(map_cell_count), uint16_t { 0U });
    if (!ReadExactBytes(device, staged_map.data(), static_cast<qint64>(required_map_bytes))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v9 16-bit map payload"));
    }
    bytes_consumed += static_cast<qint64>(required_map_bytes);

    const uint16_t max_valid_index = static_cast<uint16_t>(
        has_tile_system ? effective_tiles : effective_chars);
    size_t clamped_map_cells = 0U;
    for (uint16_t& cell : staged_map) {
        uint16_t decoded_index = qFromLittleEndian<quint16>(cell);
        if (decoded_index >= max_valid_index) {
            decoded_index = static_cast<uint16_t>(max_valid_index - 1U);
            ++clamped_map_cells;
        }
        cell = decoded_index;
    }
    if (clamped_map_cells > 0U) {
        report.warnings.append(
            QStringLiteral("Clamped %1 CTM v9 map cell(s) exceeding valid index limit %2.")
                .arg(clamped_map_cells)
                .arg(max_valid_index));
    }

    State::CharacterMode target_character_mode = State::CHARACTER_MODE_HIRES;
    switch (display_mode) {
    case Ctm9DisplayMode::kTextHr:
        target_character_mode = State::CHARACTER_MODE_HIRES;
        break;
    case Ctm9DisplayMode::kTextMc:
        target_character_mode = State::CHARACTER_MODE_MULTICOLOR;
        break;
    case Ctm9DisplayMode::kTextEc:
        target_character_mode = State::CHARACTER_MODE_EXTENDED_COLOR;
        break;
    case Ctm9DisplayMode::kBitmapHr:
        target_character_mode = State::CHARACTER_MODE_BITMAP_HIRES;
        break;
    case Ctm9DisplayMode::kBitmapMc:
        target_character_mode = State::CHARACTER_MODE_BITMAP_MULTICOLOR;
        break;
    }

    const State::TileProperties tile_props = has_tile_system
        ? State::TileProperties { QSize(tile_width, tile_height), 1, State::TILE_LAYOUT_ARBITRARY, effective_tiles }
        : State::TileProperties { QSize(1, 1), 1 };
    if (!state.assignImportedBuffers(
            staged_charset,
            staged_colors,
            QSize(map_width, map_height),
            { std::move(staged_map) },
            { },
            tile_props,
            std::move(staged_tile_table),
            target_character_mode,
            std::move(staged_screen_colors),
            { })) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Failed to commit CTM v9 buffers into State"));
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

    State::ForegroundColorMode target_fg_mode = State::FOREGROUND_COLOR_GLOBAL;
    if (header.color_method == 1U) {
        target_fg_mode = State::FOREGROUND_COLOR_PER_TILE;
    } else if (header.color_method == 2U) {
        target_fg_mode = State::FOREGROUND_COLOR_PER_CHAR_DEF;
    }
    state.setForegroundColorModeDirect(target_fg_mode);
    if (header.color_method == 2U) {
        state.setCharColorsDirect(staged_char_colors.data(), staged_char_colors.size());
        if (is_bitmap) {
            state.setCharScreenColorsDirect(
                staged_char_screen_colors.data(),
                staged_char_screen_colors.size());
        }
    }
    if (!staged_char_materials.empty()) {
        state.setCharMaterialsDirect(staged_char_materials.data(), staged_char_materials.size());
    }
    if (!staged_tile_tags.empty()) {
        state.setTileTagsDirect(staged_tile_tags.data(), staged_tile_tags.size());
    }
    if (!staged_tile_names.empty()) {
        state.setTileNamesDirect(staged_tile_names);
    }
    state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_C64);
    const int fg_w = static_cast<int>(qFromLittleEndian<quint16>(header.flexi_grid_width));
    const int fg_h = static_cast<int>(qFromLittleEndian<quint16>(header.flexi_grid_height));
    if (fg_w >= 1 && fg_w <= State::kMaxMapDim && fg_h >= 1 && fg_h <= State::kMaxMapDim) {
        State::FlexiGridConfig fg_cfg;
        fg_cfg.enabled = (header.flexi_grid_config & 0x80U) != 0U;
        fg_cfg.roomSize = QSize(fg_w, fg_h);
        fg_cfg.showRoomIndices = true;
        state.setFlexiGridDirect(fg_cfg);
    }

    report.bytesRead = bytes_consumed;
    return vchar64::Result<vchar64::ImportReport>::ok(std::move(report));
}

vchar64::Result<ArtStudioImageData> StateImport::loadArtStudio(QIODevice& device)
{
    if (!EnsureOpenReadOnly(device)) {
        return vchar64::Result<ArtStudioImageData>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open OCP Art Studio device for reading"));
    }

    const QByteArray raw = device.read(ArtStudioImageData::kAdvancedMcSize + 1);
    const qint64 len = raw.size();
    if (len != ArtStudioImageData::kHiResMinSize
        && len != ArtStudioImageData::kHiResFullSize
        && len != ArtStudioImageData::kAdvancedMcSize) {
        return vchar64::Result<ArtStudioImageData>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("Invalid OCP Art Studio file size (%1 bytes; expected 9002, 9009, or 10018)").arg(len));
    }

    const uchar* const bytes = reinterpret_cast<const uchar*>(raw.constData());
    ArtStudioImageData out;
    out.loadAddress = qFromLittleEndian<quint16>(bytes);
    std::copy_n(bytes + 2, ArtStudioImageData::kBitmapSize, out.bitmap.data());
    std::copy_n(bytes + 2 + ArtStudioImageData::kBitmapSize, ArtStudioImageData::kScreenRamSize, out.screenRam.data());

    if (len == ArtStudioImageData::kAdvancedMcSize) {
        out.multicolor = true;
        out.borderColor = static_cast<uint8_t>(bytes[2 + 8000 + 1000] & 0x0FU);
        out.backgroundColor = static_cast<uint8_t>(bytes[2 + 8000 + 1000 + 1] & 0x0FU);
        std::copy_n(bytes + 2 + 8000 + 1000 + 16, ArtStudioImageData::kColorRamSize, out.colorRam.data());
        for (uint8_t& c : out.colorRam) {
            c &= 0x0FU;
        }
    } else {
        out.multicolor = false;
        if (len == ArtStudioImageData::kHiResFullSize) {
            out.borderColor = static_cast<uint8_t>(bytes[2 + 8000 + 1000] & 0x0FU);
            out.backgroundColor = static_cast<uint8_t>(bytes[2 + 8000 + 1000 + 1] & 0x0FU);
        }
    }

    return vchar64::Result<ArtStudioImageData>::ok(std::move(out));
}

vchar64::Result<ArtStudioImageData> StateImport::loadArtStudio(const QString& filename)
{
    return OpenAndParseFile<ArtStudioImageData>(filename, [](QFile& file) {
        return loadArtStudio(file);
    });
}

vchar64::Result<vchar64::ImportReport> StateImport::importArtStudioIntoState(
    State& state,
    const ArtStudioImageData& image)
{
    constexpr int kScreenCells = 1000;
    State::CharsetBuffer charset(static_cast<size_t>(kScreenCells) * 8U, 0U);
    std::copy_n(image.bitmap.data(), ArtStudioImageData::kBitmapSize, charset.data());

    State::TileColorsBuffer tile_colors(static_cast<size_t>(kScreenCells), State::TILE_COLORS_DEFAULT);
    State::TileScreenColorsBuffer tile_screen_colors(static_cast<size_t>(kScreenCells), State::kDefaultScreenColor);
    for (int i = 0; i < kScreenCells; ++i) {
        tile_screen_colors[static_cast<size_t>(i)] = image.screenRam[static_cast<size_t>(i)];
        tile_colors[static_cast<size_t>(i)] = image.multicolor
            ? static_cast<uint8_t>(image.colorRam[static_cast<size_t>(i)] & 0x0FU)
            : static_cast<uint8_t>((image.screenRam[static_cast<size_t>(i)] >> 4U) & 0x0FU);
    }

    State::MapBuffer map_cells(static_cast<size_t>(kScreenCells), 0U);
    State::ColorMapBuffer color_cells(static_cast<size_t>(kScreenCells), 0U);
    State::ScreenColorMapBuffer screen_cells(static_cast<size_t>(kScreenCells), 0U);
    std::vector<uint16_t> tile_table(static_cast<size_t>(kScreenCells), 0U);
    for (int i = 0; i < kScreenCells; ++i) {
        map_cells[static_cast<size_t>(i)] = static_cast<uint16_t>(i);
        tile_table[static_cast<size_t>(i)] = static_cast<uint16_t>(i);
        color_cells[static_cast<size_t>(i)] = tile_colors[static_cast<size_t>(i)];
        screen_cells[static_cast<size_t>(i)] = image.screenRam[static_cast<size_t>(i)];
    }

    const State::CharacterMode target_mode = image.multicolor
        ? State::CHARACTER_MODE_BITMAP_MULTICOLOR
        : State::CHARACTER_MODE_BITMAP_HIRES;
    const State::TileProperties tile_props {
        QSize(1, 1),
        1,
        State::TILE_LAYOUT_ARBITRARY,
        kScreenCells
    };
    if (!state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(40, 25),
            std::vector<State::MapBuffer> { std::move(map_cells) },
            std::vector<State::ColorMapBuffer> { std::move(color_cells) },
            tile_props,
            std::move(tile_table),
            target_mode,
            std::move(tile_screen_colors),
            std::vector<State::ScreenColorMapBuffer> { std::move(screen_cells) })) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Failed to commit OCP Art Studio image into State"));
    }

    state.setPenColorDirect(State::PEN_BACKGROUND, static_cast<uint8_t>(image.backgroundColor & 0x0FU));
    state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
    state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_C64);

    vchar64::ImportReport report;
    report.bytesRead = image.multicolor ? ArtStudioImageData::kAdvancedMcSize : ArtStudioImageData::kHiResFullSize;
    return vchar64::Result<vchar64::ImportReport>::ok(std::move(report));
}

vchar64::Result<vchar64::ImportReport> StateImport::ripFromViceSnapshot(
    State& state,
    const uint8_t* buffer_64k,
    const uint8_t* color_ram_1024,
    const uint8_t* vic_registers_64,
    const ViceRipConfig& config)
{
    if (buffer_64k == nullptr || color_ram_1024 == nullptr || vic_registers_64 == nullptr) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Null snapshot buffer passed to ripFromViceSnapshot"));
    }

    const auto read_ram = [buffer_64k](uint32_t address) -> uint8_t {
        return buffer_64k[address & 0xFFFFU];
    };
    const auto read_color = [buffer_64k, color_ram_1024, &config](size_t index) -> uint8_t {
        if (config.colorRamAddress >= 0) {
            const uint32_t addr = static_cast<uint32_t>(config.colorRamAddress)
                + static_cast<uint32_t>(index);
            return static_cast<uint8_t>(buffer_64k[addr & 0xFFFFU] & 0x0FU);
        }
        if (index < 1024U) {
            return static_cast<uint8_t>(color_ram_1024[index] & 0x0FU);
        }
        return State::TILE_COLORS_DEFAULT;
    };

    const uint8_t bg0 = static_cast<uint8_t>(vic_registers_64[0x21] & 0x0FU);
    const uint8_t bg1 = static_cast<uint8_t>(vic_registers_64[0x22] & 0x0FU);
    const uint8_t bg2 = static_cast<uint8_t>(vic_registers_64[0x23] & 0x0FU);
    const uint8_t bg3 = static_cast<uint8_t>(vic_registers_64[0x24] & 0x0FU);

    if (config.pictureRipMode) {
        constexpr int kScreenCells = 1000;
        const bool is_mc = (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR))
            || (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
        State::CharsetBuffer bitmap_chars(static_cast<size_t>(kScreenCells) * 8U, 0U);
        for (size_t i = 0U; i < bitmap_chars.size(); ++i) {
            bitmap_chars[i] = read_ram(static_cast<uint32_t>(config.charsetOrBitmapAddress) + static_cast<uint32_t>(i));
        }

        State::TileColorsBuffer tile_colors(static_cast<size_t>(kScreenCells), State::TILE_COLORS_DEFAULT);
        State::TileScreenColorsBuffer tile_screen_colors(static_cast<size_t>(kScreenCells), State::kDefaultScreenColor);
        State::MapBuffer map_cells(static_cast<size_t>(kScreenCells), 0U);
        State::ColorMapBuffer color_cells(static_cast<size_t>(kScreenCells), 0U);
        State::ScreenColorMapBuffer screen_cells(static_cast<size_t>(kScreenCells), 0U);
        std::vector<uint16_t> tile_table(static_cast<size_t>(kScreenCells), 0U);

        for (int i = 0; i < kScreenCells; ++i) {
            const size_t idx = static_cast<size_t>(i);
            const uint8_t screen_byte = read_ram(static_cast<uint32_t>(config.screenRamAddress) + static_cast<uint32_t>(i));
            const uint8_t color_byte = read_color(idx);
            tile_screen_colors[idx] = screen_byte;
            tile_colors[idx] = is_mc
                ? color_byte
                : static_cast<uint8_t>((screen_byte >> 4U) & 0x0FU);
            map_cells[idx] = static_cast<uint16_t>(i);
            tile_table[idx] = static_cast<uint16_t>(i);
            color_cells[idx] = tile_colors[idx];
            screen_cells[idx] = screen_byte;
        }

        const State::CharacterMode target_mode = is_mc
            ? State::CHARACTER_MODE_BITMAP_MULTICOLOR
            : State::CHARACTER_MODE_BITMAP_HIRES;
        const State::TileProperties tile_props {
            QSize(1, 1),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            kScreenCells
        };
        if (!state.assignImportedBuffers(
                bitmap_chars,
                tile_colors,
                QSize(40, 25),
                std::vector<State::MapBuffer> { std::move(map_cells) },
                std::vector<State::ColorMapBuffer> { std::move(color_cells) },
                tile_props,
                std::move(tile_table),
                target_mode,
                std::move(tile_screen_colors),
                std::vector<State::ScreenColorMapBuffer> { std::move(screen_cells) })) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Failed to commit VICE Picture Rip bitmap into State"));
        }

        state.setPenColorDirect(State::PEN_BACKGROUND, bg0);
        state.setPenColorDirect(State::PEN_MULTICOLOR1, bg1);
        state.setPenColorDirect(State::PEN_MULTICOLOR2, bg2);
        state.setPenColorDirect(State::PEN_BACKGROUND3, bg3);
        state.setForegroundColorModeDirect(State::FOREGROUND_COLOR_PER_CHAR);
        state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_C64);

        std::vector<vchar64::EntityType> ripped_types;
        vchar64::MapEntityLayer ripped_layer;
        vchar64::SpriteBank ripped_sprites = ripSpritesFromViceSnapshot(
            buffer_64k,
            vic_registers_64,
            config,
            config.placeActiveSpritesAsEntities ? &ripped_types : nullptr,
            config.placeActiveSpritesAsEntities ? &ripped_layer : nullptr);
        state.setSpriteBankDirect(std::move(ripped_sprites));
        if (config.placeActiveSpritesAsEntities && !ripped_types.empty()) {
            state.setEntityDataDirect(
                std::move(ripped_types),
                std::vector<vchar64::MapEntityLayer> { std::move(ripped_layer) });
        } else {
            state.setEntityDataDirect({ }, { });
        }

        vchar64::ImportReport report;
        report.bytesRead = 8000 + 1000 + (is_mc ? 1000 : 0)
            + static_cast<qint64>(state.spriteBank().sprites.size() * vchar64::HardwareSprite::kAlignedBytes);
        return vchar64::Result<vchar64::ImportReport>::ok(std::move(report));
    }

    State::CharsetBuffer charset(static_cast<size_t>(State::CHAR_BUFFER_SIZE), 0U);
    for (size_t i = 0U; i < charset.size(); ++i) {
        charset[i] = read_ram(static_cast<uint32_t>(config.charsetOrBitmapAddress) + static_cast<uint32_t>(i));
    }

    const int map_w = std::clamp(config.mapSize.width(), 1, State::kMaxMapDim);
    const int map_h = std::clamp(config.mapSize.height(), 1, State::kMaxMapDim);
    const size_t map_cells_count = static_cast<size_t>(map_w) * static_cast<size_t>(map_h);

    State::CharacterMode target_mode = State::CHARACTER_MODE_HIRES;
    if (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR)) {
        target_mode = State::CHARACTER_MODE_MULTICOLOR;
    } else if (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR)) {
        target_mode = State::CHARACTER_MODE_EXTENDED_COLOR;
    }

    State::ForegroundColorMode fg_mode = State::FOREGROUND_COLOR_PER_CHAR;
    if (config.foregroundColorMode <= static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR_DEF)) {
        fg_mode = static_cast<State::ForegroundColorMode>(config.foregroundColorMode);
    }

    State::MapBuffer map_cells(map_cells_count, 0U);
    State::ColorMapBuffer color_cells(map_cells_count, State::TILE_COLORS_DEFAULT);
    std::vector<uint16_t> tile_table;
    State::TileProperties tile_props { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
    State::TileColorsBuffer tile_colors(State::kLegacyTileColorsCount, State::TILE_COLORS_DEFAULT);

    if (config.useTileTable) {
        const int tw = std::clamp(config.tileSize.width(), 1, 4);
        const int th = std::clamp(config.tileSize.height(), 1, 4);
        const int num_tiles = std::clamp(config.tileCount, 1, 256);
        const size_t entries = static_cast<size_t>(num_tiles) * static_cast<size_t>(tw) * static_cast<size_t>(th);
        tile_table.resize(entries, 0U);
        for (size_t i = 0U; i < entries; ++i) {
            tile_table[i] = read_ram(static_cast<uint32_t>(config.tileTableAddress) + static_cast<uint32_t>(i));
        }
        tile_colors.assign(static_cast<size_t>(num_tiles), State::TILE_COLORS_DEFAULT);
        tile_props = State::TileProperties {
            QSize(tw, th),
            1,
            State::TILE_LAYOUT_ARBITRARY,
            num_tiles
        };
        for (size_t i = 0U; i < map_cells_count; ++i) {
            const uint8_t raw_tile = read_ram(static_cast<uint32_t>(config.screenRamAddress) + static_cast<uint32_t>(i));
            map_cells[i] = (static_cast<int>(raw_tile) < num_tiles)
                ? static_cast<uint16_t>(raw_tile)
                : uint16_t { 0U };
            color_cells[i] = read_color(i);
        }
    } else {
        for (size_t i = 0U; i < map_cells_count; ++i) {
            map_cells[i] = read_ram(static_cast<uint32_t>(config.screenRamAddress) + static_cast<uint32_t>(i));
            color_cells[i] = read_color(i);
        }
    }

    if (!state.assignImportedBuffers(
            charset,
            tile_colors,
            QSize(map_w, map_h),
            std::vector<State::MapBuffer> { std::move(map_cells) },
            std::vector<State::ColorMapBuffer> { std::move(color_cells) },
            tile_props,
            std::move(tile_table),
            target_mode)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Failed to commit VICE snapshot rip into State"));
    }

    state.setPenColorDirect(State::PEN_BACKGROUND, bg0);
    state.setPenColorDirect(State::PEN_MULTICOLOR1, bg1);
    state.setPenColorDirect(State::PEN_MULTICOLOR2, bg2);
    state.setPenColorDirect(State::PEN_BACKGROUND3, bg3);
    state.setForegroundColorModeDirect(fg_mode);
    state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_C64);

    std::vector<vchar64::EntityType> ripped_types;
    vchar64::MapEntityLayer ripped_layer;
    vchar64::SpriteBank ripped_sprites = ripSpritesFromViceSnapshot(
        buffer_64k,
        vic_registers_64,
        config,
        config.placeActiveSpritesAsEntities ? &ripped_types : nullptr,
        config.placeActiveSpritesAsEntities ? &ripped_layer : nullptr);
    state.setSpriteBankDirect(std::move(ripped_sprites));
    if (config.placeActiveSpritesAsEntities && !ripped_types.empty()) {
        state.setEntityDataDirect(
            std::move(ripped_types),
            std::vector<vchar64::MapEntityLayer> { std::move(ripped_layer) });
    } else {
        state.setEntityDataDirect({ }, { });
    }

    vchar64::ImportReport report;
    report.bytesRead = static_cast<qint64>(
        charset.size()
        + map_cells_count
        + state.spriteBank().sprites.size() * vchar64::HardwareSprite::kAlignedBytes);
    return vchar64::Result<vchar64::ImportReport>::ok(std::move(report));
}

vchar64::SpriteBank StateImport::ripSpritesFromViceSnapshot(
    const uint8_t* buffer_64k,
    const uint8_t* vic_registers_64,
    const ViceRipConfig& config,
    std::vector<vchar64::EntityType>* out_entity_types,
    vchar64::MapEntityLayer* out_entity_layer)
{
    vchar64::SpriteBank bank;
    if (out_entity_types != nullptr) {
        out_entity_types->clear();
    }
    if (out_entity_layer != nullptr) {
        out_entity_layer->entities.clear();
        out_entity_layer->zones.clear();
    }
    if (buffer_64k == nullptr || vic_registers_64 == nullptr
        || config.spriteMode == ViceSpriteRipMode::kNone) {
        return bank;
    }

    bank.multicolor0 = static_cast<uint8_t>(vic_registers_64[0x25U] & 0x0FU);
    bank.multicolor1 = static_cast<uint8_t>(vic_registers_64[0x26U] & 0x0FU);

    if (config.spriteMode == ViceSpriteRipMode::kActiveVicSprites) {
        const uint8_t enable_mask = vic_registers_64[0x15U];
        const uint8_t mc_mask = vic_registers_64[0x1CU];
        const uint8_t x_msb_mask = vic_registers_64[0x10U];
        const uint32_t vic_bank_base = static_cast<uint32_t>(config.screenRamAddress) & 0xC000U;

        struct ActiveVicSpriteMeta {
            int hw_index = 0;
            int x = 0;
            int y = 0;
            bool multicolor = false;
        };
        std::vector<ActiveVicSpriteMeta> metas;
        metas.reserve(8U);

        for (int hw = 0; hw < 8; ++hw) {
            if ((enable_mask & static_cast<uint8_t>(1U << static_cast<unsigned int>(hw))) == 0U) {
                continue;
            }
            const uint32_t ptr_addr = (static_cast<uint32_t>(config.screenRamAddress)
                                          + 0x03F8U + static_cast<uint32_t>(hw))
                & 0xFFFFU;
            const uint8_t ptr = buffer_64k[ptr_addr];
            const uint32_t sprite_addr = (vic_bank_base + static_cast<uint32_t>(ptr) * 64U) & 0xFFFFU;

            vchar64::HardwareSprite sp;
            for (size_t b = 0U; b < vchar64::HardwareSprite::kPixelBytes; ++b) {
                sp.pixels[b] = buffer_64k[(sprite_addr + static_cast<uint32_t>(b)) & 0xFFFFU];
            }
            sp.multicolor = (mc_mask & static_cast<uint8_t>(1U << static_cast<unsigned int>(hw))) != 0U;
            sp.color = static_cast<uint8_t>(vic_registers_64[0x27U + static_cast<size_t>(hw)] & 0x0FU);
            sp.name = QStringLiteral("VIC Spr %1 ($%2)")
                          .arg(hw)
                          .arg(sprite_addr, 4, 16, QLatin1Char('0'));

            const int spr_x = static_cast<int>(vic_registers_64[static_cast<size_t>(hw) * 2U])
                | (((x_msb_mask >> static_cast<unsigned int>(hw)) & 0x01U) != 0U ? 256 : 0);
            const int spr_y = static_cast<int>(vic_registers_64[static_cast<size_t>(hw) * 2U + 1U]);

            bank.sprites.push_back(std::move(sp));
            metas.push_back(ActiveVicSpriteMeta { hw, spr_x, spr_y, bank.sprites.back().multicolor });
        }

        // Pair overlapping Hi-Res outline sprites onto Multicolor fill sprites at identical (X, Y).
        std::vector<bool> is_overlay_partner(bank.sprites.size(), false);
        for (size_t a = 0U; a < bank.sprites.size(); ++a) {
            if (!metas[a].multicolor || (metas[a].x == 0 && metas[a].y == 0)) {
                continue;
            }
            for (size_t b = 0U; b < bank.sprites.size(); ++b) {
                if (a == b || metas[b].multicolor || is_overlay_partner[b]) {
                    continue;
                }
                if (metas[a].x == metas[b].x && metas[a].y == metas[b].y) {
                    bank.sprites[a].overlaySpriteIndex = static_cast<int16_t>(b);
                    is_overlay_partner[b] = true;
                    break;
                }
            }
        }

        if (config.placeActiveSpritesAsEntities
            && out_entity_types != nullptr
            && out_entity_layer != nullptr) {
            const int tile_px_w = (!config.pictureRipMode && config.useTileTable)
                ? (std::clamp(config.tileSize.width(), 1, 4) * 8)
                : 8;
            const int tile_px_h = (!config.pictureRipMode && config.useTileTable)
                ? (std::clamp(config.tileSize.height(), 1, 4) * 8)
                : 8;
            const int map_w = config.pictureRipMode
                ? 40
                : std::clamp(config.mapSize.width(), 1, State::kMaxMapDim);
            const int map_h = config.pictureRipMode
                ? 25
                : std::clamp(config.mapSize.height(), 1, State::kMaxMapDim);

            for (size_t idx = 0U; idx < bank.sprites.size(); ++idx) {
                if (is_overlay_partner[idx]) {
                    continue;
                }
                const ActiveVicSpriteMeta& meta = metas[idx];
                vchar64::EntityType et;
                et.typeId = static_cast<uint8_t>(out_entity_types->size());
                et.name = QStringLiteral("VicSprite%1").arg(meta.hw_index);
                et.color = vchar64::EntityType::defaultColor(et.typeId);
                et.spriteIndex = static_cast<int16_t>(idx);
                et.paramCount = 0U;
                out_entity_types->push_back(et);

                // Place visible sprites at their character/tile cell (C64 border origin: X=24, Y=50).
                if (meta.x >= 12 && meta.x < 344 && meta.y >= 30 && meta.y < 250) {
                    const int cell_x = std::clamp((meta.x - 24 + 12) / tile_px_w, 0, map_w - 1);
                    const int cell_y = std::clamp((meta.y - 50 + 10) / tile_px_h, 0, map_h - 1);
                    vchar64::MapEntity ent;
                    ent.x = static_cast<uint16_t>(cell_x);
                    ent.y = static_cast<uint16_t>(cell_y);
                    ent.typeId = et.typeId;
                    out_entity_layer->entities.push_back(ent);
                }
            }
        }
        return bank;
    }

    // ViceSpriteRipMode::kRamBank: rip N contiguous 64-byte aligned blocks from `spriteBankAddress`.
    const int count = std::clamp(config.spriteCount, 1, static_cast<int>(vchar64::SpriteBank::kMaxSprites));
    const uint8_t bg_color = static_cast<uint8_t>(vic_registers_64[0x21U] & 0x0FU);
    uint8_t default_color = static_cast<uint8_t>(vic_registers_64[0x27U] & 0x0FU);
    if (default_color == bg_color) {
        default_color = (bg_color == 1U) ? 14U : 1U;
    }

    bank.sprites.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        const uint32_t addr = (static_cast<uint32_t>(config.spriteBankAddress)
                                  + static_cast<uint32_t>(i) * 64U)
            & 0xFFFFU;
        vchar64::HardwareSprite sp;
        for (size_t b = 0U; b < vchar64::HardwareSprite::kPixelBytes; ++b) {
            sp.pixels[b] = buffer_64k[(addr + static_cast<uint32_t>(b)) & 0xFFFFU];
        }
        sp.multicolor = config.spriteBankMulticolor;
        sp.color = default_color;
        sp.name = QStringLiteral("Spr %1 ($%2)")
                      .arg(i)
                      .arg(addr, 4, 16, QLatin1Char('0'));
        bank.sprites.push_back(std::move(sp));
    }
    return bank;
}
