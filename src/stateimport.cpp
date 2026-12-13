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
//   can declare up to 65,536 characters or tiles. ReadClampedCharset() and
//   ReadClampedTileColors() store at most 256 chars (2,048 B) and 1,024 tiles
//   in Text/ECM modes, or up to 4,096 chars (32,768 B) and 4,096 tiles in
//   Bitmap CTM v9 / VChar64 v6 files, and seek() past excess records so
//   subsequent map blocks remain stream-aligned without buffer overflow.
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
#include <unordered_map>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QFile>
#include <QIODevice>
#include <QSize>
#include <QString>
#include <QtEndian>

#include "core/fontkerning.h"
#include "core/result.h"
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

// Selects the dominant 4-bit Color RAM nibble among non-blank sub-characters
// of a multi-character CTM v9 tile (falling back to the top-left sub-char when
// all sub-chars are blank). Sets `had_mixed_colors` if more than one distinct
// sub-char color appears in the tile.
[[nodiscard]] uint8_t ResolveDominantTileColor(
    int tile_index,
    size_t tile_area,
    bool is_ecm,
    const std::vector<uint16_t>& tile_table,
    const State::CharsetBuffer& charset,
    const State::TileColorsBuffer& char_colors,
    bool& had_mixed_colors)
{
    const size_t base_offset = static_cast<size_t>(tile_index) * tile_area;
    const uint16_t top_left_code = tile_table[base_offset];
    const uint8_t fallback_color = (static_cast<size_t>(top_left_code) < char_colors.size())
        ? static_cast<uint8_t>(char_colors[static_cast<size_t>(top_left_code)] & 0x0FU)
        : State::TILE_COLORS_DEFAULT;

    std::array<size_t, 16> non_blank_hist { };
    bool has_non_blank = false;

    for (size_t cell = 0U; cell < tile_area; ++cell) {
        const uint16_t screen_code = tile_table[base_offset + cell];
        const uint8_t cell_color = (static_cast<size_t>(screen_code) < char_colors.size())
            ? static_cast<uint8_t>(char_colors[static_cast<size_t>(screen_code)] & 0x0FU)
            : fallback_color;
        if (cell_color != fallback_color) {
            had_mixed_colors = true;
        }

        // In ECM mode, bits 6..7 select the background bank while bits 0..5
        // address the 64 physical character glyphs.
        const size_t glyph_index = static_cast<size_t>(
            is_ecm ? static_cast<uint16_t>(screen_code & 0x3FU) : screen_code);
        const size_t glyph_offset = glyph_index * 8U;
        bool is_non_blank = false;
        if (glyph_offset + 8U <= charset.size()) {
            for (size_t row = 0U; row < 8U; ++row) {
                if (charset[glyph_offset + row] != 0U) {
                    is_non_blank = true;
                    break;
                }
            }
        }
        if (is_non_blank) {
            ++non_blank_hist[static_cast<size_t>(cell_color)];
            has_non_blank = true;
        }
    }

    if (!has_non_blank) {
        return fallback_color;
    }

    size_t best_count = 0U;
    uint8_t best_color = fallback_color;
    for (size_t color_index = 0U; color_index < non_blank_hist.size(); ++color_index) {
        if (non_blank_hist[color_index] > best_count) {
            best_count = non_blank_hist[color_index];
            best_color = static_cast<uint8_t>(color_index);
        }
    }
    return best_color;
}

// Selects the dominant `(CmxLo, (VmxHi << 4) | VmxLo)` color tuple among
// non-blank sub-characters of a CTM v9 Bitmap tile, breaking ties by lowest key.
// Uses an unbounded map so 32x32 tiles with > 64 distinct colors count accurately,
// and falls back to the top-left sub-character when all sub-characters are blank.
[[nodiscard]] std::pair<uint8_t, uint8_t> ResolveDominantBitmapTileColor(
    int tile_index,
    size_t tile_area,
    bool is_bitmap_hires,
    const std::vector<uint16_t>& tile_table,
    const State::CharsetBuffer& charset,
    const State::TileColorsBuffer& char_colors,
    const State::TileScreenColorsBuffer& char_screen_colors,
    bool& had_mixed_colors)
{
    const size_t base_offset = static_cast<size_t>(tile_index) * tile_area;
    const uint16_t top_left_code = tile_table[base_offset];
    const uint8_t fallback_cmx = (static_cast<size_t>(top_left_code) < char_colors.size())
        ? static_cast<uint8_t>(char_colors[static_cast<size_t>(top_left_code)] & 0x0FU)
        : State::TILE_COLORS_DEFAULT;
    const uint8_t fallback_scr = (static_cast<size_t>(top_left_code) < char_screen_colors.size())
        ? char_screen_colors[static_cast<size_t>(top_left_code)]
        : State::kDefaultScreenColor;
    const uint16_t fallback_key = is_bitmap_hires
        ? static_cast<uint16_t>(fallback_scr)
        : static_cast<uint16_t>((static_cast<uint16_t>(fallback_cmx) << 8U) | fallback_scr);

    std::unordered_map<uint16_t, size_t> counts;
    bool has_non_blank = false;

    for (size_t cell = 0U; cell < tile_area; ++cell) {
        const uint16_t screen_code = tile_table[base_offset + cell];
        const uint8_t cell_cmx = (static_cast<size_t>(screen_code) < char_colors.size())
            ? static_cast<uint8_t>(char_colors[static_cast<size_t>(screen_code)] & 0x0FU)
            : fallback_cmx;
        const uint8_t cell_scr = (static_cast<size_t>(screen_code) < char_screen_colors.size())
            ? char_screen_colors[static_cast<size_t>(screen_code)]
            : fallback_scr;
        const uint16_t cell_key = is_bitmap_hires
            ? static_cast<uint16_t>(cell_scr)
            : static_cast<uint16_t>((static_cast<uint16_t>(cell_cmx) << 8U) | cell_scr);
        if (cell_key != fallback_key) {
            had_mixed_colors = true;
        }

        const size_t glyph_offset = static_cast<size_t>(screen_code) * 8U;
        bool is_non_blank = false;
        if (glyph_offset + 8U <= charset.size()) {
            for (size_t row = 0U; row < 8U; ++row) {
                if (charset[glyph_offset + row] != 0U) {
                    is_non_blank = true;
                    break;
                }
            }
        }
        if (is_non_blank) {
            has_non_blank = true;
            ++counts[cell_key];
        }
    }

    if (!has_non_blank || counts.empty()) {
        return { fallback_cmx, fallback_scr };
    }

    size_t best_count = 0U;
    uint16_t best_key = fallback_key;
    for (const auto& [cell_key, count] : counts) {
        if (count > best_count || (count == best_count && cell_key < best_key)) {
            best_count = count;
            best_key = cell_key;
        }
    }
    const uint8_t best_cmx = is_bitmap_hires
        ? fallback_cmx
        : static_cast<uint8_t>((best_key >> 8U) & 0x0FU);
    const uint8_t best_scr = static_cast<uint8_t>(best_key & 0xFFU);
    return { best_cmx, best_scr };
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
    std::vector<State::MapBuffer> staged_maps;
    std::vector<State::ColorMapBuffer> staged_color_maps;
    std::vector<State::ScreenColorMapBuffer> staged_screen_color_maps;
    std::vector<uint16_t> staged_tile_table;
    // Initialize v1 maps fresh with space ($20) so high Arbitrary cells never leak
    // from a previously open document.
    staged_maps.emplace_back(State::MapBuffer(40U * 25U, uint16_t { 0x20U }));

    if (header.version >= 2U) {
        const uint8_t max_color_mode = (header.version >= 5U) ? 2U : 1U;
        if (header.color_mode > max_color_mode) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Invalid VChar64 color mode %1").arg(header.color_mode));
        }
        if (header.color_mode == 2U) {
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
                std::vector<uint8_t> raw_le_table(static_cast<size_t>(tile_table_bytes), 0U);
                if (!ReadExactBytes(device, raw_le_table.data(), static_cast<qint64>(tile_table_bytes))) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Truncated VChar64 16-bit arbitrary tile table"));
                }
                for (size_t i = 0U; i < static_cast<size_t>(tile_table_entries); ++i) {
                    uint16_t char_idx = qFromLittleEndian<quint16>(raw_le_table.data() + i * 2U);
                    if (char_idx > max_valid_char) {
                        char_idx = max_valid_char;
                        ++clamped_tile_chars;
                    }
                    staged_tile_table[i] = char_idx;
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
        staged_maps.clear();
        staged_maps.reserve(static_cast<size_t>(num_maps));
        const size_t per_map_cells = static_cast<size_t>(map_cell_count);
        const qint64 per_map_qint64 = static_cast<qint64>(map_cell_count);
        const bool is_16bit_map = (header.version >= 5U && v5_map_cell_width == 2U);
        const bool clamp_to_num_tiles = (header.version >= 5U)
            && (staged_layout_mode == State::TILE_LAYOUT_ARBITRARY || is_v6);
        size_t clamped_map_cells = 0U;

        for (uint8_t map_idx = 0U; map_idx < num_maps; ++map_idx) {
            if (is_16bit_map) {
                std::vector<uint8_t> raw_le_map(per_map_cells * 2U, 0U);
                const qint64 per_map_le_bytes = static_cast<qint64>(raw_le_map.size());
                if (!ReadExactBytes(device, raw_le_map.data(), per_map_le_bytes)) {
                    return vchar64::Result<vchar64::ImportReport>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Truncated VChar64 16-bit map payload"));
                }
                State::MapBuffer decoded_map(per_map_cells, uint16_t { 0U });
                for (size_t cell = 0U; cell < per_map_cells; ++cell) {
                    uint16_t tile_idx = qFromLittleEndian<quint16>(raw_le_map.data() + cell * 2U);
                    if (clamp_to_num_tiles && tile_idx >= static_cast<uint16_t>(v5_num_tiles)) {
                        tile_idx = static_cast<uint16_t>(v5_num_tiles - 1);
                        ++clamped_map_cells;
                    }
                    decoded_map[cell] = tile_idx;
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

    // Merge staged "KERN" export preferences after VChar64Header populates
    // staged_export_props so header decoding cannot overwrite bit 8 or addresses[5].
    if (has_staged_kerning_chunk) {
        staged_export_props.addresses[5] = staged_kerning_chunk.address_kerning;
        if (staged_kerning_chunk.export_kerning_checked) {
            staged_export_props.features = static_cast<uint16_t>(
                staged_export_props.features | State::EXPORT_FEATURE_KERNING);
        }
    }

    const State::TileProperties tile_props = (header.version >= 5U && staged_layout_mode == State::TILE_LAYOUT_ARBITRARY)
        ? State::TileProperties { QSize(tile_width, tile_height), 1, State::TILE_LAYOUT_ARBITRARY, v5_num_tiles }
        : State::TileProperties { QSize(tile_width, tile_height), interleaved, State::TILE_LAYOUT_FORMULA, 0 };
    if (!state.assignImportedBuffers(
            staged_charset,
            staged_colors,
            staged_map_size,
            std::move(staged_maps),
            std::move(staged_color_maps),
            tile_props,
            std::move(staged_tile_table),
            target_mode,
            std::move(staged_tile_screen_colors),
            std::move(staged_screen_color_maps))) {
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
    // Commit staged kerning after assignImportedBuffers(), which clears prior
    // kerning as part of its atomic buffer reset.
    if (has_staged_kerning_chunk) {
        state.setFontKerningDirect(staged_kerning_chunk.table);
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

    *out_charset_address = 0U;
    *out_screen_ram_address = 0x0400U;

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

    // Heap-allocate the 64 KB / 256 KB RAM buffers only when needed so
    // parseVICESnapshot never places 320 KB on the call stack.
    if (c64mem_offset != -1) {
        if (c64mem_payload_size < static_cast<qint64>(sizeof(VICESnapshotC64Mem))
            || !device.seek(c64mem_offset)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Truncated VICE C64MEM module"));
        }
        auto c64mem = std::make_unique<VICESnapshotC64Mem>();
        if (!ReadExactBytes(device, c64mem.get(), static_cast<qint64>(sizeof(VICESnapshotC64Mem)))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to read VICE C64MEM payload"));
        }
        std::memcpy(buffer_64k, c64mem->ram, sizeof(c64mem->ram));
    } else {
        if (c128mem_payload_size < static_cast<qint64>(sizeof(VICESnapshotC128Mem))
            || !device.seek(c128mem_offset)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Truncated VICE C128MEM module"));
        }
        auto c128mem = std::make_unique<VICESnapshotC128Mem>();
        if (!ReadExactBytes(device, c128mem.get(), static_cast<qint64>(sizeof(VICESnapshotC128Mem)))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::CorruptViceSnapshot,
                QStringLiteral("Failed to read VICE C128MEM payload"));
        }
        std::memcpy(buffer_64k, c128mem->ram, 65536U);
    }

    // CIA2 port A (`ora`, byte 0 of CIA2 payload) controls the active 16 KB
    // VIC-II bank ($DD00). Require at least the 35-byte v1.0 prefix.
    if (cia2_payload_size < kMinCia2PayloadSize || !device.seek(cia2_offset)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Truncated VICE CIA2 module"));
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
    const uint16_t bank_addr = static_cast<uint16_t>((3U - (cia2.ora & 0x03U)) * 16384U);

    if (vic2_payload_size < static_cast<qint64>(sizeof(VICESnapshotVICII))
        || !device.seek(vic2_offset)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Truncated VICE VIC-II module"));
    }
    VICESnapshotVICII vic2 { };
    if (!ReadExactBytes(device, &vic2, static_cast<qint64>(sizeof(VICESnapshotVICII)))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::CorruptViceSnapshot,
            QStringLiteral("Failed to read VICE VIC-II payload"));
    }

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

    const qint64 cell_attribs_size = static_cast<qint64>(num_tiles)
        * static_cast<qint64>(tile_width)
        * static_cast<qint64>(tile_height);

    if (header.color_mode == 0U) {
        if (!SkipExactBytes(device, static_cast<qint64>(num_chars))
            || !SkipExactBytes(device, cell_attribs_size)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v4 attribute blocks"));
        }
        bytes_consumed += static_cast<qint64>(num_chars) + cell_attribs_size;
    } else if (header.color_mode == 1U) {
        if (!SkipExactBytes(device, static_cast<qint64>(num_chars))
            || !SkipExactBytes(device, cell_attribs_size)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v4 char/cell attribute blocks"));
        }
        bytes_consumed += static_cast<qint64>(num_chars) + cell_attribs_size;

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
        if (!ReadClampedTileColors(
                device,
                num_chars,
                staged_colors,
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
    state.setForegroundColorModeDirect(
        header.color_mode != 0U ? State::FOREGROUND_COLOR_PER_TILE : State::FOREGROUND_COLOR_GLOBAL);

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
    State::TileColorsBuffer staged_char_attribs = State::makeDefaultTileColorsBuffer();

    // Read or skip char_attribs (num_chars bytes) before tile_data / tile_colors.
    if (header.color_mode == 2U) {
        State::TileColorsBuffer& attribs_target = is_unexpanded_tiles
            ? staged_char_attribs
            : staged_colors;
        if (!ReadClampedTileColors(
                device,
                num_chars,
                attribs_target,
                report,
                QStringLiteral("CTM v5 char attribute"),
                bytes_consumed,
                State::kLegacyTileColorsCount)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v5 char attribute block"));
        }
    } else {
        if (!SkipExactBytes(device, static_cast<qint64>(num_chars))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v5 char attribute block"));
        }
        bytes_consumed += static_cast<qint64>(num_chars);
    }

    std::vector<uint8_t> staged_tile_table;
    if (is_unexpanded_tiles) {
        const size_t tile_table_cells = static_cast<size_t>(effective_tiles)
            * static_cast<size_t>(tile_width)
            * static_cast<size_t>(tile_height);
        std::vector<uint16_t> raw_tile_data(tile_table_cells, 0U);
        const qint64 tile_data_bytes = static_cast<qint64>(tile_table_cells * sizeof(uint16_t));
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
        } else if (header.color_mode == 2U) {
            const size_t tile_area = static_cast<size_t>(tile_width) * static_cast<size_t>(tile_height);
            for (int tile_idx = 0; tile_idx < effective_tiles; ++tile_idx) {
                const uint8_t lead_char = staged_tile_table[static_cast<size_t>(tile_idx) * tile_area];
                staged_colors[static_cast<size_t>(tile_idx)] = staged_char_attribs[static_cast<size_t>(lead_char)];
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

    std::vector<uint16_t> raw_map(map_cell_count, 0U);
    const qint64 map_byte_count = static_cast<qint64>(map_cell_count * sizeof(uint16_t));
    if (!ReadExactBytes(device, raw_map.data(), map_byte_count)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v5 16-bit map data"));
    }
    bytes_consumed += map_byte_count;

    State::MapBuffer staged_map(map_cell_count, uint16_t { 0U });
    size_t clamped_map_cells = 0U;
    if (is_unexpanded_tiles) {
        for (size_t i = 0U; i < map_cell_count; ++i) {
            const uint16_t tile_index = qFromLittleEndian<quint16>(raw_map[i]);
            if (tile_index >= static_cast<uint16_t>(effective_tiles)) {
                ++clamped_map_cells;
                staged_map[i] = static_cast<uint16_t>(effective_tiles - 1);
            } else {
                staged_map[i] = tile_index;
            }
        }
        if (clamped_map_cells > 0U) {
            report.warnings.append(
                QStringLiteral("Clamped %1 CTM v5 map cell(s) exceeding tile count %2.")
                    .arg(clamped_map_cells)
                    .arg(effective_tiles));
        }
    } else {
        for (size_t i = 0U; i < map_cell_count; ++i) {
            const uint16_t tile_index = qFromLittleEndian<quint16>(raw_map[i]);
            if (tile_index > 255U) {
                ++clamped_map_cells;
            }
            staged_map[i] = static_cast<uint16_t>(tile_index & 0xFFU);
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
    state.setForegroundColorModeDirect(
        header.color_mode != 0U ? State::FOREGROUND_COLOR_PER_TILE : State::FOREGROUND_COLOR_GLOBAL);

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

    // Block 1: Charset materials ($DA $B1, num_chars bytes, skipped).
    const vchar64::Result<void> materials_marker = ReadCtm9BlockMarker(
        device,
        next_block_index,
        bytes_consumed);
    if (!materials_marker.isOk()) {
        return vchar64::Result<vchar64::ImportReport>::err(
            materials_marker.error().code,
            materials_marker.error().detail);
    }
    if (!SkipExactBytes(device, static_cast<qint64>(num_chars))) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Truncated CTM v9 charset materials block"));
    }
    bytes_consumed += static_cast<qint64>(num_chars);

    State::TileColorsBuffer staged_colors = State::makeDefaultTileColorsBuffer(max_allowed_tiles);
    State::TileColorsBuffer staged_char_colors = State::makeDefaultTileColorsBuffer(max_allowed_tiles);
    State::TileScreenColorsBuffer staged_screen_colors = State::makeDefaultTileScreenColorsBuffer(max_allowed_tiles);
    State::TileScreenColorsBuffer staged_char_screen_colors = State::makeDefaultTileScreenColorsBuffer(max_allowed_tiles);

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

        State::TileColorsBuffer& char_colors_target = has_tile_system
            ? staged_char_colors
            : staged_colors;
        if (is_bitmap) {
            State::TileScreenColorsBuffer& char_screen_target = has_tile_system
                ? staged_char_screen_colors
                : staged_screen_colors;
            if (!ReadClampedCtm9BitmapColors(
                    device,
                    num_chars,
                    bitmap_color_stride,
                    char_colors_target,
                    char_screen_target,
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
                       char_colors_target,
                       report,
                       QStringLiteral("CTM v9 charset color"),
                       bytes_consumed,
                       State::kLegacyTileColorsCount)) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v9 charset color block"));
        }
    }

    int tile_width = 1;
    int tile_height = 1;
    int effective_tiles = 0;
    std::vector<uint16_t> staged_tile_table;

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

        // Tile tags block (num_tiles bytes, skipped).
        const vchar64::Result<void> tile_tags_marker = ReadCtm9BlockMarker(
            device,
            next_block_index,
            bytes_consumed);
        if (!tile_tags_marker.isOk()) {
            return vchar64::Result<vchar64::ImportReport>::err(
                tile_tags_marker.error().code,
                tile_tags_marker.error().detail);
        }
        if (!SkipExactBytes(device, static_cast<qint64>(num_tiles))) {
            return vchar64::Result<vchar64::ImportReport>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Truncated CTM v9 tile tags block"));
        }
        bytes_consumed += static_cast<qint64>(num_tiles);

        // Tile names block (num_tiles NUL-terminated ASCII strings, skipped).
        const vchar64::Result<void> tile_names_marker = ReadCtm9BlockMarker(
            device,
            next_block_index,
            bytes_consumed);
        if (!tile_names_marker.isOk()) {
            return vchar64::Result<vchar64::ImportReport>::err(
                tile_names_marker.error().code,
                tile_names_marker.error().detail);
        }
        if (!SkipCtm9TileNames(device, num_tiles, bytes_consumed)) {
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

    // VChar64 stores one color entry per tile in FOREGROUND_COLOR_PER_TILE
    // mode, so collapse per-character colors on multi-character tiles to each
    // tile's dominant non-blank sub-character color.
    if (has_tile_system && header.color_method == 2U) {
        const size_t tile_area = static_cast<size_t>(tile_width)
            * static_cast<size_t>(tile_height);
        bool had_mixed_tile_colors = false;
        if (is_bitmap) {
            for (int tile_index = 0; tile_index < effective_tiles; ++tile_index) {
                const auto [dominant_cmx, dominant_scr] = ResolveDominantBitmapTileColor(
                    tile_index,
                    tile_area,
                    is_bitmap_hires,
                    staged_tile_table,
                    staged_charset,
                    staged_char_colors,
                    staged_char_screen_colors,
                    had_mixed_tile_colors);
                staged_colors[static_cast<size_t>(tile_index)] = dominant_cmx;
                staged_screen_colors[static_cast<size_t>(tile_index)] = dominant_scr;
            }
        } else {
            const bool is_ecm = (display_mode == Ctm9DisplayMode::kTextEc);
            for (int tile_index = 0; tile_index < effective_tiles; ++tile_index) {
                staged_colors[static_cast<size_t>(tile_index)] = ResolveDominantTileColor(
                    tile_index,
                    tile_area,
                    is_ecm,
                    staged_tile_table,
                    staged_charset,
                    staged_char_colors,
                    had_mixed_tile_colors);
            }
        }
        if (had_mixed_tile_colors) {
            report.warnings.append(
                QStringLiteral("Collapsed mixed per-character colors inside multi-character tiles "
                               "to each tile's dominant non-blank sub-character color."));
        }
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

    state.setForegroundColorModeDirect(
        header.color_method == 0U
            ? State::FOREGROUND_COLOR_GLOBAL
            : State::FOREGROUND_COLOR_PER_TILE);
    state.setKeyboardMappingDirect(State::KEYBOARD_MAPPING_C64);

    report.bytesRead = bytes_consumed;
    return vchar64::Result<vchar64::ImportReport>::ok(std::move(report));
}
