/****************************************************************************
Copyright 2026 Ricardo Quesada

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

// Implements the "VC64CLIP" v5 (with v2/v3/v4 read compatibility) little-endian clipboard wire format.
//
// Wire layout (all integers little-endian QDataStream::Qt_6_0):
// - Bytes [0..7]:   ASCII magic "VC64CLIP" (8 bytes).
// - Bytes [8..11]:  uint32_t format version (2, 3, 4, or 5).
// - Bytes [12..47]: Nine int32_t geometry fields (type, offset, blockSize,
//                   skip, count, sourceRowWidth, tw, th, interleaved).
// - Bytes [48..55]: v4+: uint8_t layoutMode, uint8_t flags (v5: bit 0 = hasScreenColors,
//                   CHARS-only bit 1 = hasCharColors, bit 2 = hasCharScreenColors,
//                   bit 3 = hasCharMaterials), uint8_t reserved[2], uint32_t tileCount.
// - Bytes [56..59]: v5+: uint32_t charsetBytes (0 for MAP; 8..32,768 multiple of 8 for CHARS/TILES).
// - Next 4 bytes:   uint32_t payload byte_count.
// - Payload:        For CHARS: charsetBytes B charset + charCount B tileColors +
//                   optional charCount B tileScreenColors (flags & 1) +
//                   optional charCount B charColors (flags & 2) +
//                   optional charCount B charScreenColors (flags & 4) +
//                   optional charCount B charMaterials (flags & 8);
//                   for TILES: charsetBytes B charset + tileCount B tileColors +
//                   optional tileCount B tileScreenColors (v5 when flags & 1) +
//                   optional tileTable (1 B/entry in v4, 2 B LE/entry in v5);
//                   for MAP: byte_count 8-bit cells (v2/v3) or cell_count * 2 LE uint16_t cells (v4+),
//                   followed in v3+ by uint32_t color_bytes + color_bytes masked ($D800 & 0x0FU) bytes,
//                   followed in v5+ by uint32_t screen_color_bytes + screen_color_bytes Screen RAM bytes.

#include "core/clipboardcodec.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

#include <QDataStream>
#include <QIODevice>
#include <QSize>
#include <QString>
#include <QtEndian>

namespace {

constexpr std::array<char, 8> kMagic = { 'V', 'C', '6', '4', 'C', 'L', 'I', 'P' };
constexpr quint8 kFlagHasScreenColors = 0x01U;
constexpr quint8 kFlagHasCharColors = 0x02U;
constexpr quint8 kFlagHasCharScreenColors = 0x04U;
constexpr quint8 kFlagHasCharMaterials = 0x08U;
constexpr quint8 kValidV5CharsFlagsMask = kFlagHasScreenColors
    | kFlagHasCharColors
    | kFlagHasCharScreenColors
    | kFlagHasCharMaterials;

// Validates map selection geometry and reads `cell_count` tile indices (8-bit for
// v2/v3, 16-bit LE for v4) from `stream` into `payload`, normalizing `payload.sourceRowWidth`.
// Returns an error on invalid dimensions, buffer size mismatches, or stream read failures.
[[nodiscard]] vchar64::Result<void> ReadMapPayload(
    QDataStream& stream,
    quint32 version,
    quint32 byte_count,
    ClipboardPayload& payload)
{
    if (payload.blockSize > State::kMaxMapDim || payload.skip > State::kMaxMapDim
        || payload.count > State::kMaxMapDim || payload.sourceRowWidth > State::kMaxMapDim) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Clipboard map dimensions exceed maximum"));
    }

    if (version >= 4U && (byte_count % 2U) != 0U) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("Clipboard v4 map byte count must be a multiple of 2"));
    }

    const uint64_t cell_count = (version >= 4U)
        ? static_cast<uint64_t>(byte_count / 2U)
        : static_cast<uint64_t>(byte_count);

    // Use 64-bit unsigned arithmetic so adversarial 32-bit dimensions cannot wrap around.
    const uint64_t selected_cells = static_cast<uint64_t>(payload.blockSize) * static_cast<uint64_t>(payload.count);
    if (selected_cells == 0ULL || selected_cells > State::kMaxMapCells
        || cell_count == 0ULL || cell_count > State::kMaxMapCells) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Clipboard map cell count out of bounds"));
    }

    const int effective_row_width = (payload.sourceRowWidth > 0) ? payload.sourceRowWidth : payload.blockSize;
    if (effective_row_width < payload.blockSize) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("Clipboard sourceRowWidth smaller than blockSize"));
    }

    // Accept either a tight subgrid (`effective_row_width * count`) or a full strided buffer
    // large enough to cover the final selected row.
    const uint64_t tight_cells = static_cast<uint64_t>(effective_row_width) * static_cast<uint64_t>(payload.count);
    const uint64_t strided_span = static_cast<uint64_t>(payload.offset)
        + static_cast<uint64_t>(payload.count - 1) * static_cast<uint64_t>(payload.blockSize + payload.skip)
        + static_cast<uint64_t>(payload.blockSize);

    if (cell_count != tight_cells && cell_count < strided_span) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("Clipboard map buffer too small for declared selection range"));
    }

    payload.sourceRowWidth = effective_row_width;
    std::vector<uint8_t> raw_bytes(static_cast<size_t>(byte_count), 0U);
    const qint64 bytes_read = stream.readRawData(
        reinterpret_cast<char*>(raw_bytes.data()),
        static_cast<int>(byte_count));
    if (bytes_read != static_cast<qint64>(byte_count)) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed reading clipboard map cells"));
    }

    if (version >= 4U) {
        payload.mapCells.resize(static_cast<size_t>(cell_count));
        for (size_t i = 0U; i < static_cast<size_t>(cell_count); ++i) {
            payload.mapCells[i] = qFromLittleEndian<quint16>(raw_bytes.data() + i * 2U);
        }
    } else {
        payload.mapCells.assign(raw_bytes.begin(), raw_bytes.end());
    }

    return vchar64::Result<void>::ok();
}

// Validates char/tile selection bounds, reads the charset (`2,048` B in v2–v4 or
// `charset_bytes` in v5), color entries, optional Screen RAM tile colors (v5),
// and optional Arbitrary `tileTable` (8-bit in v4, 16-bit LE in v5) from `stream`.
[[nodiscard]] vchar64::Result<void> ReadCharsetOrTilesPayload(
    QDataStream& stream,
    quint32 version,
    quint8 layout_mode,
    quint8 flags,
    quint32 tile_count,
    quint32 charset_bytes,
    quint32 byte_count,
    ClipboardPayload& payload)
{
    const uint64_t expected_charset_bytes = (version >= 5U)
        ? static_cast<uint64_t>(charset_bytes)
        : static_cast<uint64_t>(State::CHAR_BUFFER_SIZE);
    const uint64_t char_count = expected_charset_bytes / 8ULL;
    const bool is_tiles = (payload.type == State::CopyRange::TILES);
    const bool is_v4_plus_tiles = (version >= 4U && is_tiles);
    const int max_range_entries = is_v4_plus_tiles
        ? static_cast<int>(tile_count)
        : static_cast<int>(char_count);
    const uint64_t expected_colors_bytes = is_v4_plus_tiles
        ? static_cast<uint64_t>(tile_count)
        : char_count;
    const bool has_screen_colors = (version >= 5U) && ((flags & kFlagHasScreenColors) != 0U);
    const uint64_t expected_screen_colors_bytes = has_screen_colors ? expected_colors_bytes : 0ULL;
    const bool has_char_colors = (version >= 5U) && !is_tiles && ((flags & kFlagHasCharColors) != 0U);
    const bool has_char_screen_colors = (version >= 5U) && !is_tiles && ((flags & kFlagHasCharScreenColors) != 0U);
    const bool has_char_materials = (version >= 5U) && !is_tiles && ((flags & kFlagHasCharMaterials) != 0U);
    const uint64_t expected_char_colors_bytes = has_char_colors ? char_count : 0ULL;
    const uint64_t expected_char_screen_colors_bytes = has_char_screen_colors ? char_count : 0ULL;
    const uint64_t expected_char_materials_bytes = has_char_materials ? char_count : 0ULL;
    const uint64_t table_entries = (is_v4_plus_tiles && layout_mode == 1U)
        ? (static_cast<uint64_t>(tile_count)
              * static_cast<uint64_t>(payload.tileProperties.size.width())
              * static_cast<uint64_t>(payload.tileProperties.size.height()))
        : 0ULL;
    const uint64_t table_elem_bytes = (version >= 5U) ? 2ULL : 1ULL;
    const uint64_t expected_table_bytes = table_entries * table_elem_bytes;
    const uint64_t expected_total_bytes = expected_charset_bytes
        + expected_colors_bytes
        + expected_screen_colors_bytes
        + expected_char_colors_bytes
        + expected_char_screen_colors_bytes
        + expected_char_materials_bytes
        + expected_table_bytes;

    const int max_skip_limit = (version >= 5U) ? State::kMaxBitmapTiles : State::kMaxArbitraryTiles;
    if (payload.offset >= max_range_entries
        || payload.blockSize > max_range_entries
        || payload.skip > max_skip_limit
        || (payload.count > 1 && payload.skip > max_range_entries)
        || payload.count > max_range_entries
        || static_cast<uint64_t>(byte_count) != expected_total_bytes) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("Invalid char/tile range or byte count in clipboard payload"));
    }

    const uint64_t span = static_cast<uint64_t>(payload.offset)
        + static_cast<uint64_t>(payload.count - 1) * static_cast<uint64_t>(payload.blockSize + payload.skip)
        + static_cast<uint64_t>(payload.blockSize);
    if (span > static_cast<uint64_t>(max_range_entries)) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("Clipboard char/tile selection exceeds declared entry count"));
    }

    payload.charset.assign(static_cast<size_t>(expected_charset_bytes), uint8_t { 0U });
    const size_t color_buf_size = std::max<size_t>(
        static_cast<size_t>(expected_colors_bytes),
        static_cast<size_t>(State::kMaxArbitraryTiles));
    payload.tileColors.assign(color_buf_size, State::TILE_COLORS_DEFAULT);
    const qint64 chars_read = stream.readRawData(
        reinterpret_cast<char*>(payload.charset.data()),
        static_cast<int>(expected_charset_bytes));
    const qint64 colors_read = stream.readRawData(
        reinterpret_cast<char*>(payload.tileColors.data()),
        static_cast<int>(expected_colors_bytes));
    if (chars_read != static_cast<qint64>(expected_charset_bytes)
        || colors_read != static_cast<qint64>(expected_colors_bytes)) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed reading clipboard charset/color buffers"));
    }

    // Mask C64 Color RAM values to 4 bits (0..15) so downstream palette lookups never go out of bounds.
    for (size_t i = 0U; i < static_cast<size_t>(expected_colors_bytes); ++i) {
        payload.tileColors[i] &= 0x0FU;
    }

    payload.tileScreenColors.clear();
    if (expected_screen_colors_bytes > 0ULL) {
        payload.tileScreenColors.assign(
            static_cast<size_t>(expected_screen_colors_bytes),
            State::kDefaultScreenColor);
        const qint64 screen_read = stream.readRawData(
            reinterpret_cast<char*>(payload.tileScreenColors.data()),
            static_cast<int>(expected_screen_colors_bytes));
        if (screen_read != static_cast<qint64>(expected_screen_colors_bytes)) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Failed reading clipboard tile screen colors"));
        }
    }

    payload.charColors.clear();
    if (expected_char_colors_bytes > 0ULL) {
        payload.charColors.assign(
            static_cast<size_t>(expected_char_colors_bytes),
            State::TILE_COLORS_DEFAULT);
        const qint64 char_colors_read = stream.readRawData(
            reinterpret_cast<char*>(payload.charColors.data()),
            static_cast<int>(expected_char_colors_bytes));
        if (char_colors_read != static_cast<qint64>(expected_char_colors_bytes)) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Failed reading clipboard char colors"));
        }
        for (uint8_t& c : payload.charColors) {
            c &= 0x0FU;
        }
    }

    payload.charScreenColors.clear();
    if (expected_char_screen_colors_bytes > 0ULL) {
        payload.charScreenColors.assign(
            static_cast<size_t>(expected_char_screen_colors_bytes),
            State::kDefaultScreenColor);
        const qint64 char_screen_read = stream.readRawData(
            reinterpret_cast<char*>(payload.charScreenColors.data()),
            static_cast<int>(expected_char_screen_colors_bytes));
        if (char_screen_read != static_cast<qint64>(expected_char_screen_colors_bytes)) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Failed reading clipboard char screen colors"));
        }
    }

    payload.charMaterials.clear();
    if (expected_char_materials_bytes > 0ULL) {
        payload.charMaterials.assign(
            static_cast<size_t>(expected_char_materials_bytes),
            uint8_t { 0U });
        const qint64 char_mat_read = stream.readRawData(
            reinterpret_cast<char*>(payload.charMaterials.data()),
            static_cast<int>(expected_char_materials_bytes));
        if (char_mat_read != static_cast<qint64>(expected_char_materials_bytes)) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Failed reading clipboard char materials"));
        }
        for (uint8_t& m : payload.charMaterials) {
            m &= State::kMaxCharMaterial;
        }
    }

    payload.tileTable.clear();
    if (table_entries > 0ULL) {
        std::vector<uint8_t> raw_table(static_cast<size_t>(expected_table_bytes), 0U);
        const qint64 table_read = stream.readRawData(
            reinterpret_cast<char*>(raw_table.data()),
            static_cast<int>(expected_table_bytes));
        if (table_read != static_cast<qint64>(expected_table_bytes)) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Failed reading clipboard arbitrary tile table"));
        }
        payload.tileTable.resize(static_cast<size_t>(table_entries), uint16_t { 0U });
        if (version >= 5U) {
            for (size_t i = 0U; i < static_cast<size_t>(table_entries); ++i) {
                const uint16_t ch = qFromLittleEndian<quint16>(raw_table.data() + i * 2U);
                if (static_cast<uint64_t>(ch) >= char_count) {
                    return vchar64::Result<void>::err(
                        vchar64::ErrorCode::HeaderOutOfBounds,
                        QStringLiteral("Clipboard v5 tile table char index out of bounds"));
                }
                payload.tileTable[i] = ch;
            }
        } else {
            for (size_t i = 0U; i < static_cast<size_t>(table_entries); ++i) {
                payload.tileTable[i] = static_cast<uint16_t>(raw_table[i]);
            }
        }
    }

    return vchar64::Result<void>::ok();
}

} // namespace

State::CopyRange ClipboardPayload::toCopyRange() const noexcept
{
    State::CopyRange range { };
    range.offset = offset;
    range.blockSize = blockSize;
    range.skip = skip;
    range.count = count;
    range.sourceRowWidth = sourceRowWidth;
    range.type = type;
    range.tileProperties = tileProperties;
    if (type == State::CopyRange::MAP) {
        range.bufferSize = static_cast<int>(mapCells.size());
    } else if (type == State::CopyRange::TILES && tileProperties.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
        const int tw = std::max(1, tileProperties.size.width());
        const int th = std::max(1, tileProperties.size.height());
        const int tc = std::clamp(tileProperties.tileCount, 1, State::kMaxBitmapTiles);
        range.bufferSize = static_cast<int>(charset.size()) + tc + tc * tw * th * 2;
    } else {
        const int char_count = std::max(1, static_cast<int>(charset.size() / 8U));
        range.bufferSize = static_cast<int>(charset.size()) + char_count;
    }
    return range;
}

QByteArray ClipboardCodec::serialize(const ClipboardPayload& payload)
{
    QByteArray out_bytes;
    QDataStream stream(&out_bytes, QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_6_0);
    stream.setByteOrder(QDataStream::LittleEndian);

    quint8 wire_layout_mode = 0U;
    quint8 wire_flags = 0U;
    quint32 wire_tile_count = 0U;
    quint32 wire_charset_bytes = 0U;

    if (payload.type != State::CopyRange::MAP) {
        const size_t clamped_chars = std::clamp<size_t>(
            payload.charset.size() / 8U,
            1U,
            static_cast<size_t>(State::kMaxBitmapChars));
        wire_charset_bytes = static_cast<quint32>(clamped_chars * 8U);
        if (payload.type == State::CopyRange::TILES) {
            wire_layout_mode = (payload.tileProperties.layoutMode == State::TILE_LAYOUT_ARBITRARY) ? 1U : 0U;
            if (wire_layout_mode == 1U) {
                wire_tile_count = static_cast<quint32>(
                    std::clamp(payload.tileProperties.tileCount, 1, State::kMaxBitmapTiles));
            } else {
                const int area = std::max(1, payload.tileProperties.size.width() * payload.tileProperties.size.height());
                const size_t formula_tiles = std::max<size_t>(
                    static_cast<size_t>(State::kLegacyTileColorsCount),
                    clamped_chars / static_cast<size_t>(area));
                wire_tile_count = static_cast<quint32>(
                    std::clamp<size_t>(formula_tiles, 1U, static_cast<size_t>(State::kMaxBitmapTiles)));
            }
            if (!payload.tileScreenColors.empty()) {
                wire_flags |= kFlagHasScreenColors;
            }
        } else {
            if (!payload.tileScreenColors.empty()) {
                wire_flags |= kFlagHasScreenColors;
            }
            if (!payload.charColors.empty()) {
                wire_flags |= kFlagHasCharColors;
            }
            if (!payload.charScreenColors.empty()) {
                wire_flags |= kFlagHasCharScreenColors;
            }
            if (!payload.charMaterials.empty()) {
                wire_flags |= kFlagHasCharMaterials;
            }
        }
    }

    stream.writeRawData(kMagic.data(), static_cast<int>(kMagic.size()));
    stream << static_cast<quint32>(kFormatVersion);
    stream << static_cast<qint32>(payload.type);
    stream << static_cast<qint32>(payload.offset);
    stream << static_cast<qint32>(payload.blockSize);
    stream << static_cast<qint32>(payload.skip);
    stream << static_cast<qint32>(payload.count);
    stream << static_cast<qint32>(payload.sourceRowWidth);
    stream << static_cast<qint32>(payload.tileProperties.size.width());
    stream << static_cast<qint32>(payload.tileProperties.size.height());
    stream << static_cast<qint32>(payload.tileProperties.interleaved);
    stream << wire_layout_mode << wire_flags << static_cast<quint8>(0U) << static_cast<quint8>(0U);
    stream << wire_tile_count;
    stream << wire_charset_bytes;

    if (payload.type == State::CopyRange::MAP) {
        const size_t cell_count = std::min<size_t>(payload.mapCells.size(), State::kMaxMapCells);
        const quint32 byte_count = static_cast<quint32>(cell_count * sizeof(uint16_t));
        stream << byte_count;
        if (cell_count > 0U) {
            std::vector<uint8_t> le_cells(static_cast<size_t>(byte_count), 0U);
            for (size_t i = 0U; i < cell_count; ++i) {
                qToLittleEndian<quint16>(payload.mapCells[i], le_cells.data() + i * 2U);
            }
            stream.writeRawData(
                reinterpret_cast<const char*>(le_cells.data()),
                static_cast<int>(byte_count));
        }
        const bool has_matching_colors = (cell_count > 0U)
            && (payload.mapColors.size() == cell_count);
        const quint32 color_bytes = has_matching_colors ? static_cast<quint32>(cell_count) : 0U;
        stream << color_bytes;
        if (color_bytes > 0U) {
            std::vector<uint8_t> masked_colors(static_cast<size_t>(color_bytes));
            for (size_t i = 0U; i < masked_colors.size(); ++i) {
                masked_colors[i] = static_cast<uint8_t>(payload.mapColors[i] & 0x0FU);
            }
            stream.writeRawData(
                reinterpret_cast<const char*>(masked_colors.data()),
                static_cast<int>(color_bytes));
        }
        const bool has_matching_screen_colors = (cell_count > 0U)
            && (payload.mapScreenColors.size() == cell_count);
        const quint32 screen_color_bytes = has_matching_screen_colors ? static_cast<quint32>(cell_count) : 0U;
        stream << screen_color_bytes;
        if (screen_color_bytes > 0U) {
            stream.writeRawData(
                reinterpret_cast<const char*>(payload.mapScreenColors.data()),
                static_cast<int>(screen_color_bytes));
        }
    } else if (payload.type == State::CopyRange::TILES) {
        const size_t tw = static_cast<size_t>(std::clamp(payload.tileProperties.size.width(), 1, State::MAX_TILE_WIDTH));
        const size_t th = static_cast<size_t>(std::clamp(payload.tileProperties.size.height(), 1, State::MAX_TILE_HEIGHT));
        const size_t table_entries = (wire_layout_mode == 1U)
            ? (static_cast<size_t>(wire_tile_count) * tw * th)
            : 0U;
        const size_t table_bytes = table_entries * sizeof(uint16_t);
        const size_t screen_color_bytes = ((wire_flags & kFlagHasScreenColors) != 0U)
            ? static_cast<size_t>(wire_tile_count)
            : 0U;
        const quint32 byte_count = static_cast<quint32>(
            static_cast<size_t>(wire_charset_bytes)
            + static_cast<size_t>(wire_tile_count)
            + screen_color_bytes
            + table_bytes);
        stream << byte_count;

        std::vector<uint8_t> charset_buf(static_cast<size_t>(wire_charset_bytes), uint8_t { 0U });
        std::copy_n(
            payload.charset.data(),
            std::min(charset_buf.size(), payload.charset.size()),
            charset_buf.data());
        stream.writeRawData(reinterpret_cast<const char*>(charset_buf.data()), static_cast<int>(charset_buf.size()));

        std::vector<uint8_t> colors_buf(static_cast<size_t>(wire_tile_count), State::TILE_COLORS_DEFAULT);
        const size_t copy_colors = std::min(colors_buf.size(), payload.tileColors.size());
        for (size_t i = 0U; i < copy_colors; ++i) {
            colors_buf[i] = static_cast<uint8_t>(payload.tileColors[i] & 0x0FU);
        }
        stream.writeRawData(reinterpret_cast<const char*>(colors_buf.data()), static_cast<int>(colors_buf.size()));

        if (screen_color_bytes > 0U) {
            std::vector<uint8_t> screen_buf(screen_color_bytes, State::kDefaultScreenColor);
            std::copy_n(
                payload.tileScreenColors.data(),
                std::min(screen_buf.size(), payload.tileScreenColors.size()),
                screen_buf.data());
            stream.writeRawData(reinterpret_cast<const char*>(screen_buf.data()), static_cast<int>(screen_buf.size()));
        }

        if (table_entries > 0U) {
            std::vector<uint8_t> le_table(table_bytes, uint8_t { 0U });
            const size_t copy_entries = std::min(table_entries, payload.tileTable.size());
            for (size_t i = 0U; i < copy_entries; ++i) {
                qToLittleEndian<quint16>(payload.tileTable[i], le_table.data() + i * 2U);
            }
            stream.writeRawData(reinterpret_cast<const char*>(le_table.data()), static_cast<int>(table_bytes));
        }
    } else {
        const size_t char_count = static_cast<size_t>(wire_charset_bytes / 8U);
        const size_t screen_color_bytes = ((wire_flags & kFlagHasScreenColors) != 0U) ? char_count : 0U;
        const size_t char_color_bytes = ((wire_flags & kFlagHasCharColors) != 0U) ? char_count : 0U;
        const size_t char_screen_color_bytes = ((wire_flags & kFlagHasCharScreenColors) != 0U) ? char_count : 0U;
        const size_t char_material_bytes = ((wire_flags & kFlagHasCharMaterials) != 0U) ? char_count : 0U;
        const quint32 byte_count = static_cast<quint32>(
            static_cast<size_t>(wire_charset_bytes)
            + char_count
            + screen_color_bytes
            + char_color_bytes
            + char_screen_color_bytes
            + char_material_bytes);
        stream << byte_count;

        std::vector<uint8_t> charset_buf(static_cast<size_t>(wire_charset_bytes), uint8_t { 0U });
        std::copy_n(
            payload.charset.data(),
            std::min(charset_buf.size(), payload.charset.size()),
            charset_buf.data());
        stream.writeRawData(reinterpret_cast<const char*>(charset_buf.data()), static_cast<int>(charset_buf.size()));

        std::vector<uint8_t> colors_buf(char_count, State::TILE_COLORS_DEFAULT);
        const size_t copy_colors = std::min(colors_buf.size(), payload.tileColors.size());
        for (size_t i = 0U; i < copy_colors; ++i) {
            colors_buf[i] = static_cast<uint8_t>(payload.tileColors[i] & 0x0FU);
        }
        stream.writeRawData(reinterpret_cast<const char*>(colors_buf.data()), static_cast<int>(colors_buf.size()));

        if (screen_color_bytes > 0U) {
            std::vector<uint8_t> screen_buf(screen_color_bytes, State::kDefaultScreenColor);
            std::copy_n(
                payload.tileScreenColors.data(),
                std::min(screen_buf.size(), payload.tileScreenColors.size()),
                screen_buf.data());
            stream.writeRawData(reinterpret_cast<const char*>(screen_buf.data()), static_cast<int>(screen_buf.size()));
        }
        if (char_color_bytes > 0U) {
            std::vector<uint8_t> char_colors_buf(char_color_bytes, State::TILE_COLORS_DEFAULT);
            const size_t copy_cc = std::min(char_colors_buf.size(), payload.charColors.size());
            for (size_t i = 0U; i < copy_cc; ++i) {
                char_colors_buf[i] = static_cast<uint8_t>(payload.charColors[i] & 0x0FU);
            }
            stream.writeRawData(
                reinterpret_cast<const char*>(char_colors_buf.data()),
                static_cast<int>(char_colors_buf.size()));
        }
        if (char_screen_color_bytes > 0U) {
            std::vector<uint8_t> char_screen_buf(char_screen_color_bytes, State::kDefaultScreenColor);
            std::copy_n(
                payload.charScreenColors.data(),
                std::min(char_screen_buf.size(), payload.charScreenColors.size()),
                char_screen_buf.data());
            stream.writeRawData(
                reinterpret_cast<const char*>(char_screen_buf.data()),
                static_cast<int>(char_screen_buf.size()));
        }
        if (char_material_bytes > 0U) {
            std::vector<uint8_t> char_mat_buf(char_material_bytes, uint8_t { 0U });
            const size_t copy_cm = std::min(char_mat_buf.size(), payload.charMaterials.size());
            for (size_t i = 0U; i < copy_cm; ++i) {
                char_mat_buf[i] = static_cast<uint8_t>(payload.charMaterials[i] & State::kMaxCharMaterial);
            }
            stream.writeRawData(
                reinterpret_cast<const char*>(char_mat_buf.data()),
                static_cast<int>(char_mat_buf.size()));
        }
    }

    return out_bytes;
}

vchar64::Result<ClipboardPayload> ClipboardCodec::deserialize(const QByteArray& raw_data)
{
    // Minimum header size: 52 bytes for v2/v3, 60 bytes for v4, 64 bytes for v5.
    constexpr qsizetype kMinV2HeaderBytes = 52;
    constexpr qsizetype kMinV4HeaderBytes = 60;
    constexpr qsizetype kMinV5HeaderBytes = 64;
    if (raw_data.size() < kMinV2HeaderBytes) {
        return vchar64::Result<ClipboardPayload>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("Clipboard buffer smaller than v2 header"));
    }

    QDataStream stream(raw_data);
    stream.setVersion(QDataStream::Qt_6_0);
    stream.setByteOrder(QDataStream::LittleEndian);

    std::array<char, 8> magic { };
    if (stream.readRawData(magic.data(), static_cast<int>(magic.size())) != static_cast<int>(magic.size())
        || magic != kMagic) {
        return vchar64::Result<ClipboardPayload>::err(
            vchar64::ErrorCode::InvalidMagic,
            QStringLiteral("Invalid clipboard magic header"));
    }

    quint32 version = 0;
    qint32 raw_type = -1;
    qint32 offset = -1;
    qint32 block_size = -1;
    qint32 skip = -1;
    qint32 count = -1;
    qint32 source_row_width = -1;
    qint32 tile_width = 0;
    qint32 tile_height = 0;
    qint32 interleaved = 0;

    stream >> version >> raw_type >> offset >> block_size >> skip >> count
        >> source_row_width >> tile_width >> tile_height >> interleaved;

    if (stream.status() != QDataStream::Ok) {
        return vchar64::Result<ClipboardPayload>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed reading clipboard header fields"));
    }

    if (version < 2U || version > kFormatVersion) {
        return vchar64::Result<ClipboardPayload>::err(
            vchar64::ErrorCode::UnsupportedVersion,
            QStringLiteral("Unsupported clipboard payload version %1").arg(version));
    }

    if (version == 4U && raw_data.size() < kMinV4HeaderBytes) {
        return vchar64::Result<ClipboardPayload>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("Clipboard buffer smaller than v4 header"));
    }
    if (version >= 5U && raw_data.size() < kMinV5HeaderBytes) {
        return vchar64::Result<ClipboardPayload>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("Clipboard buffer smaller than v5 header"));
    }

    quint8 layout_mode = 0U;
    quint8 flags = 0U;
    quint8 reserved1 = 0U;
    quint8 reserved2 = 0U;
    quint32 wire_tile_count = 0U;
    quint32 wire_charset_bytes = static_cast<quint32>(State::CHAR_BUFFER_SIZE);
    if (version >= 4U) {
        stream >> layout_mode >> flags >> reserved1 >> reserved2 >> wire_tile_count;
    }
    if (version >= 5U) {
        stream >> wire_charset_bytes;
    }

    quint32 byte_count = 0;
    stream >> byte_count;

    if (stream.status() != QDataStream::Ok) {
        return vchar64::Result<ClipboardPayload>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed reading clipboard header extension fields"));
    }

    if (raw_type < static_cast<qint32>(State::CopyRange::CHARS)
        || raw_type > static_cast<qint32>(State::CopyRange::MAP)) {
        return vchar64::Result<ClipboardPayload>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("Unknown clipboard buffer type %1").arg(raw_type));
    }

    if (offset < 0 || block_size <= 0 || skip < 0 || count <= 0 || source_row_width < 0) {
        return vchar64::Result<ClipboardPayload>::err(
            vchar64::ErrorCode::HeaderOutOfBounds,
            QStringLiteral("Negative or zero range bounds in clipboard payload"));
    }

    // Default-constructed CopyRange initializes tileProperties to {{-1, -1}, -1} for CHARS/MAP
    // selections that do not depend on tile dimensions; normalize that sentinel to 1x1.
    const bool is_non_tile_sentinel = (raw_type != static_cast<qint32>(State::CopyRange::TILES))
        && (tile_width == -1 && tile_height == -1 && interleaved == -1);
    if (is_non_tile_sentinel) {
        tile_width = 1;
        tile_height = 1;
        interleaved = 1;
    }

    if (tile_width < 1 || tile_width > State::MAX_TILE_WIDTH
        || tile_height < 1 || tile_height > State::MAX_TILE_HEIGHT
        || (tile_width * tile_height) > State::kMaxTileArea
        || interleaved < 1 || interleaved > State::kMaxInterleaved) {
        return vchar64::Result<ClipboardPayload>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Invalid tile properties in clipboard payload"));
    }

    if (version >= 5U) {
        const quint8 allowed_flags = (raw_type == static_cast<qint32>(State::CopyRange::CHARS))
            ? kValidV5CharsFlagsMask
            : ((raw_type == static_cast<qint32>(State::CopyRange::TILES)) ? kFlagHasScreenColors : uint8_t { 0U });
        if ((flags & static_cast<quint8>(~allowed_flags)) != 0U) {
            return vchar64::Result<ClipboardPayload>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Unsupported flags %1 in v5 clipboard payload").arg(flags));
        }
        if (raw_type == static_cast<qint32>(State::CopyRange::MAP)) {
            if (wire_charset_bytes != 0U) {
                return vchar64::Result<ClipboardPayload>::err(
                    vchar64::ErrorCode::HeaderOutOfBounds,
                    QStringLiteral("v5 MAP clipboard payload must have charsetBytes=0"));
            }
        } else if (wire_charset_bytes == 0U
            || (wire_charset_bytes % 8U) != 0U
            || wire_charset_bytes > static_cast<quint32>(State::kMaxBitmapChars * 8)) {
            return vchar64::Result<ClipboardPayload>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Invalid v5 charsetBytes %1").arg(wire_charset_bytes));
        }
    }

    if (version >= 4U) {
        if (layout_mode > 1U) {
            return vchar64::Result<ClipboardPayload>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Invalid tile layoutMode %1 in clipboard payload").arg(layout_mode));
        }
        if (raw_type == static_cast<qint32>(State::CopyRange::TILES)) {
            const quint32 max_allowed_tiles = (version >= 5U)
                ? static_cast<quint32>(State::kMaxBitmapTiles)
                : ((layout_mode == 1U)
                          ? static_cast<quint32>(State::kMaxArbitraryTiles)
                          : static_cast<quint32>(State::kLegacyTileColorsCount));
            if (wire_tile_count == 0U || wire_tile_count > max_allowed_tiles) {
                return vchar64::Result<ClipboardPayload>::err(
                    vchar64::ErrorCode::HeaderOutOfBounds,
                    QStringLiteral("Invalid tileCount %1 in clipboard payload").arg(wire_tile_count));
            }
            if (layout_mode == 1U && interleaved != 1) {
                return vchar64::Result<ClipboardPayload>::err(
                    vchar64::ErrorCode::HeaderOutOfBounds,
                    QStringLiteral("Arbitrary clipboard payload requires interleaved == 1"));
            }
        } else if (layout_mode != 0U || wire_tile_count != 0U) {
            return vchar64::Result<ClipboardPayload>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Non-tile clipboard payload must have layoutMode=0 and tileCount=0"));
        }
    }

    // Require an exact match between declared byte_count (plus MAP color trailers)
    // and remaining stream bytes before allocating payload vectors (prevents OOM from
    // forged 4 GiB byte_count headers).
    const qint64 stream_pos = stream.device()->pos();
    const qint64 remaining_bytes = static_cast<qint64>(raw_data.size()) - stream_pos;
    if (remaining_bytes < 0) {
        return vchar64::Result<ClipboardPayload>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("Clipboard payload byte length mismatch"));
    }
    const bool is_color_map = (version >= 3U && raw_type == static_cast<qint32>(State::CopyRange::MAP));
    const uint64_t min_map_trailer_bytes = (version >= 5U) ? 8ULL : 4ULL;
    if (is_color_map) {
        if (static_cast<quint64>(remaining_bytes) < static_cast<quint64>(byte_count) + min_map_trailer_bytes) {
            return vchar64::Result<ClipboardPayload>::err(
                vchar64::ErrorCode::FileTooSmall,
                QStringLiteral("Clipboard map payload truncated before color trailer"));
        }
    } else if (static_cast<quint64>(remaining_bytes) != static_cast<quint64>(byte_count)) {
        return vchar64::Result<ClipboardPayload>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("Clipboard payload byte length mismatch"));
    }

    ClipboardPayload payload;
    payload.type = static_cast<State::CopyRange::BufferType>(raw_type);
    payload.offset = static_cast<int>(offset);
    payload.blockSize = static_cast<int>(block_size);
    payload.skip = static_cast<int>(skip);
    payload.count = static_cast<int>(count);
    payload.sourceRowWidth = static_cast<int>(source_row_width);
    const State::TileLayoutMode resolved_layout_mode = (version >= 4U && raw_type == static_cast<qint32>(State::CopyRange::TILES))
        ? static_cast<State::TileLayoutMode>(layout_mode)
        : State::TILE_LAYOUT_FORMULA;
    const int resolved_tile_count = (resolved_layout_mode == State::TILE_LAYOUT_ARBITRARY)
        ? static_cast<int>(wire_tile_count)
        : 0;
    payload.tileProperties = State::TileProperties {
        QSize(static_cast<int>(tile_width), static_cast<int>(tile_height)),
        static_cast<int>(interleaved),
        resolved_layout_mode,
        resolved_tile_count
    };

    const vchar64::Result<void> payload_result = (payload.type == State::CopyRange::MAP)
        ? ReadMapPayload(stream, version, byte_count, payload)
        : ReadCharsetOrTilesPayload(
              stream,
              version,
              layout_mode,
              flags,
              wire_tile_count,
              wire_charset_bytes,
              byte_count,
              payload);
    if (!payload_result) {
        return vchar64::Result<ClipboardPayload>::err(
            payload_result.error().code,
            payload_result.error().detail);
    }

    if (is_color_map) {
        quint32 color_bytes = 0;
        stream >> color_bytes;
        if (stream.status() != QDataStream::Ok) {
            return vchar64::Result<ClipboardPayload>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Failed reading clipboard map color byte count"));
        }
        const quint32 expected_cell_count = static_cast<quint32>(payload.mapCells.size());
        if (color_bytes != 0U && color_bytes != expected_cell_count) {
            return vchar64::Result<ClipboardPayload>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Clipboard map color byte count mismatch"));
        }
        const qint64 remaining_after_header = static_cast<qint64>(raw_data.size()) - stream.device()->pos();
        if (version < 5U) {
            if (remaining_after_header < 0
                || static_cast<quint64>(remaining_after_header) != static_cast<quint64>(color_bytes)) {
                return vchar64::Result<ClipboardPayload>::err(
                    vchar64::ErrorCode::FileTooSmall,
                    QStringLiteral("Clipboard map color payload byte length mismatch"));
            }
        } else if (remaining_after_header < 0
            || static_cast<quint64>(remaining_after_header) < static_cast<quint64>(color_bytes) + 4ULL) {
            return vchar64::Result<ClipboardPayload>::err(
                vchar64::ErrorCode::FileTooSmall,
                QStringLiteral("Clipboard v5 map payload truncated before screen-color trailer"));
        }

        if (color_bytes > 0U) {
            payload.mapColors.resize(static_cast<size_t>(color_bytes));
            const qint64 colors_read = stream.readRawData(
                reinterpret_cast<char*>(payload.mapColors.data()),
                static_cast<int>(color_bytes));
            if (colors_read != static_cast<qint64>(color_bytes)) {
                return vchar64::Result<ClipboardPayload>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Failed reading clipboard map colors"));
            }
            for (uint8_t& color_entry : payload.mapColors) {
                color_entry &= 0x0FU;
            }
        }

        if (version >= 5U) {
            quint32 screen_color_bytes = 0U;
            stream >> screen_color_bytes;
            if (stream.status() != QDataStream::Ok) {
                return vchar64::Result<ClipboardPayload>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Failed reading clipboard map screen-color byte count"));
            }
            if (screen_color_bytes != 0U && screen_color_bytes != expected_cell_count) {
                return vchar64::Result<ClipboardPayload>::err(
                    vchar64::ErrorCode::HeaderOutOfBounds,
                    QStringLiteral("Clipboard map screen-color byte count mismatch"));
            }
            const qint64 remaining_after_screen_hdr = static_cast<qint64>(raw_data.size()) - stream.device()->pos();
            if (remaining_after_screen_hdr < 0
                || static_cast<quint64>(remaining_after_screen_hdr) != static_cast<quint64>(screen_color_bytes)) {
                return vchar64::Result<ClipboardPayload>::err(
                    vchar64::ErrorCode::FileTooSmall,
                    QStringLiteral("Clipboard map screen-color payload byte length mismatch"));
            }
            if (screen_color_bytes > 0U) {
                payload.mapScreenColors.resize(static_cast<size_t>(screen_color_bytes));
                const qint64 screen_read = stream.readRawData(
                    reinterpret_cast<char*>(payload.mapScreenColors.data()),
                    static_cast<int>(screen_color_bytes));
                if (screen_read != static_cast<qint64>(screen_color_bytes)) {
                    return vchar64::Result<ClipboardPayload>::err(
                        vchar64::ErrorCode::FileReadFailed,
                        QStringLiteral("Failed reading clipboard map screen colors"));
                }
            }
        }
    }

    return vchar64::Result<ClipboardPayload>::ok(std::move(payload));
}

ClipboardPayload ClipboardCodec::fromStateSelection(
    const State& state,
    const State::CopyRange& copy_range)
{
    ClipboardPayload payload;
    payload.type = copy_range.type;
    payload.offset = copy_range.offset;
    payload.blockSize = copy_range.blockSize;
    payload.skip = copy_range.skip;
    payload.count = copy_range.count;
    payload.sourceRowWidth = std::max(0, copy_range.blockSize);
    if (copy_range.type == State::CopyRange::TILES) {
        if (copy_range.tileProperties.size.width() >= 1
            && copy_range.tileProperties.size.height() >= 1
            && copy_range.tileProperties.interleaved >= 1) {
            payload.tileProperties = copy_range.tileProperties;
        } else {
            payload.tileProperties = state.getTileProperties();
        }
    } else {
        // Non-tile selections use Formulaic sentinel geometry (layoutMode=0, tileCount=0).
        if (copy_range.tileProperties.size.width() >= 1
            && copy_range.tileProperties.size.height() >= 1
            && copy_range.tileProperties.interleaved >= 1) {
            payload.tileProperties = copy_range.tileProperties;
        } else {
            payload.tileProperties = state.getTileProperties();
        }
        payload.tileProperties.layoutMode = State::TILE_LAYOUT_FORMULA;
        payload.tileProperties.tileCount = 0;
    }

    if (copy_range.type != State::CopyRange::MAP) {
        if (state.isExtendedColorMode()) {
            // Mirror the 64 physical ECM glyphs across all 4 screen-code banks (0..255)
            // so pasting bank 1..3 selections into either ECM or Hi-Res carries valid bytes.
            payload.charset = State::makeDefaultCharsetBuffer(256);
            for (int char_index = 0; char_index < 256; ++char_index) {
                const int physical_char = state.effectiveCharIndex(char_index);
                std::copy_n(
                    state.charset().data() + static_cast<size_t>(physical_char) * 8U,
                    8U,
                    payload.charset.data() + static_cast<size_t>(char_index) * 8U);
            }
        } else {
            payload.charset = state.charset();
        }
        payload.tileColors = state.tileColors();
        if (state.isBitmapMode()) {
            payload.tileScreenColors = state.tileScreenColors();
        }
        if (copy_range.type == State::CopyRange::CHARS) {
            if (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF
                || state.hasNonDefaultCharColors()) {
                payload.charColors = state.charColors();
                if (state.isBitmapMode() && !state.charScreenColors().empty()) {
                    payload.charScreenColors = state.charScreenColors();
                }
            }
            if (state.hasNonDefaultCharMaterials()) {
                payload.charMaterials = state.charMaterials();
            }
        }
        if (copy_range.type == State::CopyRange::TILES
            && payload.tileProperties.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
            payload.tileTable = state.tileTable();
        }
        return payload;
    }

    const State::MapBuffer& map_buffer = state.map();
    const int source_stride = copy_range.blockSize + copy_range.skip;
    if (copy_range.offset < 0 || copy_range.blockSize <= 0 || copy_range.count <= 0
        || source_stride < copy_range.blockSize) {
        return payload;
    }

    const size_t total_cells = static_cast<size_t>(copy_range.blockSize) * static_cast<size_t>(copy_range.count);
    if (total_cells > State::kMaxMapCells) {
        return payload;
    }

    // Copy per-cell `$D800` and Screen RAM colors only from `FOREGROUND_COLOR_PER_CHAR` maps
    // so pasting from `GLOBAL` or `PER_TILE` documents leaves destination cell colors intact.
    const bool include_map_colors = (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR);
    const State::ColorMapBuffer& color_map_buffer = state.colorMap();
    const State::ScreenColorMapBuffer* const screen_map_buffer = include_map_colors
        ? state.screenColorMapAt(state.getMapIndex())
        : nullptr;

    payload.mapCells.assign(total_cells, uint16_t { 0U });
    if (include_map_colors) {
        payload.mapColors.assign(total_cells, State::TILE_COLORS_DEFAULT);
    }
    if (screen_map_buffer != nullptr) {
        payload.mapScreenColors.assign(total_cells, State::kDefaultScreenColor);
    }
    for (int row = 0; row < copy_range.count; ++row) {
        const size_t source_offset = static_cast<size_t>(copy_range.offset)
            + static_cast<size_t>(row) * static_cast<size_t>(source_stride);
        if (source_offset >= map_buffer.size()) {
            break;
        }
        const size_t available_bytes = std::min(
            static_cast<size_t>(copy_range.blockSize),
            map_buffer.size() - source_offset);
        const size_t dst_row_offset = static_cast<size_t>(row) * static_cast<size_t>(copy_range.blockSize);
        std::copy_n(
            map_buffer.data() + source_offset,
            available_bytes,
            payload.mapCells.data() + dst_row_offset);
        if (include_map_colors && source_offset < color_map_buffer.size()) {
            const size_t available_color_bytes = std::min(
                static_cast<size_t>(copy_range.blockSize),
                color_map_buffer.size() - source_offset);
            for (size_t col = 0U; col < available_color_bytes; ++col) {
                payload.mapColors[dst_row_offset + col] = static_cast<uint8_t>(
                    color_map_buffer[source_offset + col] & 0x0FU);
            }
        }
        if (screen_map_buffer != nullptr && source_offset < screen_map_buffer->size()) {
            const size_t available_screen_bytes = std::min(
                static_cast<size_t>(copy_range.blockSize),
                screen_map_buffer->size() - source_offset);
            std::copy_n(
                screen_map_buffer->data() + source_offset,
                available_screen_bytes,
                payload.mapScreenColors.data() + dst_row_offset);
        }
    }

    // Tight extracted subgrid has zero inter-row skip and zero offset inside mapCells.
    payload.offset = 0;
    payload.skip = 0;
    return payload;
}
