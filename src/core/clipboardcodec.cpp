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

// Implements the "VC64CLIP" v4 (with v2/v3 read compatibility) little-endian clipboard wire format.
//
// Wire layout (all integers little-endian QDataStream::Qt_6_0):
// - Bytes [0..7]:   ASCII magic "VC64CLIP" (8 bytes).
// - Bytes [8..11]:  uint32_t format version (2, 3, or 4).
// - Bytes [12..47]: Nine int32_t geometry fields (type, offset, blockSize,
//                   skip, count, sourceRowWidth, tw, th, interleaved).
// - Bytes [48..55]: v4 only: uint8_t layoutMode, uint8_t reserved[3], uint32_t tileCount.
// - Next 4 bytes:   uint32_t payload byte_count.
// - Payload:        For CHARS: 2,304 contiguous bytes (2,048 B charset + 256 B tile colors);
//                   for TILES: 2,304 B (v2/v3) or 2,048 B charset + tileCount B tileColors +
//                   (layoutMode == 1 ? tileCount * tw * th : 0) B tileTable (v4);
//                   for MAP: byte_count 8-bit cells (v2/v3) or cell_count * 2 LE uint16_t cells (v4),
//                   followed in v3/v4 by uint32_t color_bytes (0 or cell_count)
//                   and color_bytes masked ($D800 & 0x0FU) cell color bytes.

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
constexpr uint32_t kLegacyCharsetAndColorsBytes = static_cast<uint32_t>(
    State::CHAR_BUFFER_SIZE + State::kLegacyTileColorsCount);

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

// Validates char/tile selection bounds, reads the 2,048-byte charset, color entries
// (`256` for CHARS/v2/v3, `tile_count` for v4 TILES), and optional Arbitrary `tileTable`
// from `stream` into `payload`, masking Color RAM entries to 4 bits.
[[nodiscard]] vchar64::Result<void> ReadCharsetOrTilesPayload(
    QDataStream& stream,
    quint32 version,
    quint8 layout_mode,
    quint32 tile_count,
    quint32 byte_count,
    ClipboardPayload& payload)
{
    const bool is_v4_tiles = (version >= 4U && payload.type == State::CopyRange::TILES);
    const int max_range_entries = is_v4_tiles
        ? static_cast<int>(tile_count)
        : State::kLegacyTileColorsCount;
    const uint64_t expected_colors_bytes = is_v4_tiles
        ? static_cast<uint64_t>(tile_count)
        : static_cast<uint64_t>(State::kLegacyTileColorsCount);
    const uint64_t expected_table_bytes = (is_v4_tiles && layout_mode == 1U)
        ? (static_cast<uint64_t>(tile_count)
              * static_cast<uint64_t>(payload.tileProperties.size.width())
              * static_cast<uint64_t>(payload.tileProperties.size.height()))
        : 0ULL;
    const uint64_t expected_total_bytes = static_cast<uint64_t>(State::CHAR_BUFFER_SIZE)
        + expected_colors_bytes
        + expected_table_bytes;

    if (payload.offset >= max_range_entries
        || payload.blockSize > max_range_entries
        || payload.skip > State::kMaxArbitraryTiles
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

    payload.tileColors.fill(State::TILE_COLORS_DEFAULT);
    const qint64 chars_read = stream.readRawData(
        reinterpret_cast<char*>(payload.charset.data()),
        static_cast<int>(payload.charset.size()));
    const qint64 colors_read = stream.readRawData(
        reinterpret_cast<char*>(payload.tileColors.data()),
        static_cast<int>(expected_colors_bytes));
    if (chars_read != static_cast<qint64>(payload.charset.size())
        || colors_read != static_cast<qint64>(expected_colors_bytes)) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileReadFailed,
            QStringLiteral("Failed reading clipboard charset/color buffers"));
    }

    // Mask C64 Color RAM values to 4 bits (0..15) so downstream palette lookups never go out of bounds.
    for (size_t i = 0U; i < static_cast<size_t>(expected_colors_bytes); ++i) {
        payload.tileColors[i] &= 0x0FU;
    }

    payload.tileTable.clear();
    if (expected_table_bytes > 0ULL) {
        payload.tileTable.resize(static_cast<size_t>(expected_table_bytes));
        const qint64 table_read = stream.readRawData(
            reinterpret_cast<char*>(payload.tileTable.data()),
            static_cast<int>(expected_table_bytes));
        if (table_read != static_cast<qint64>(expected_table_bytes)) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::FileReadFailed,
                QStringLiteral("Failed reading clipboard arbitrary tile table"));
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
        const int tc = std::clamp(tileProperties.tileCount, 1, State::kMaxArbitraryTiles);
        range.bufferSize = State::CHAR_BUFFER_SIZE + tc + tc * tw * th;
    } else {
        range.bufferSize = State::CHAR_BUFFER_SIZE + State::kLegacyTileColorsCount;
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
    quint32 wire_tile_count = 0U;
    if (payload.type == State::CopyRange::TILES) {
        wire_layout_mode = (payload.tileProperties.layoutMode == State::TILE_LAYOUT_ARBITRARY) ? 1U : 0U;
        wire_tile_count = (wire_layout_mode == 1U)
            ? static_cast<quint32>(std::clamp(payload.tileProperties.tileCount, 1, State::kMaxArbitraryTiles))
            : static_cast<quint32>(State::kLegacyTileColorsCount);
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
    stream << wire_layout_mode << static_cast<quint8>(0U) << static_cast<quint8>(0U) << static_cast<quint8>(0U);
    stream << wire_tile_count;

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
    } else if (payload.type == State::CopyRange::TILES) {
        const size_t tw = static_cast<size_t>(std::clamp(payload.tileProperties.size.width(), 1, State::MAX_TILE_WIDTH));
        const size_t th = static_cast<size_t>(std::clamp(payload.tileProperties.size.height(), 1, State::MAX_TILE_HEIGHT));
        const size_t table_bytes = (wire_layout_mode == 1U)
            ? (static_cast<size_t>(wire_tile_count) * tw * th)
            : 0U;
        const quint32 byte_count = static_cast<quint32>(
            State::CHAR_BUFFER_SIZE + static_cast<size_t>(wire_tile_count) + table_bytes);
        stream << byte_count;
        stream.writeRawData(
            reinterpret_cast<const char*>(payload.charset.data()),
            static_cast<int>(payload.charset.size()));
        stream.writeRawData(
            reinterpret_cast<const char*>(payload.tileColors.data()),
            static_cast<int>(wire_tile_count));
        if (table_bytes > 0U) {
            std::vector<uint8_t> table_buf(table_bytes, 0U);
            const size_t copy_bytes = std::min(table_bytes, payload.tileTable.size());
            std::copy_n(payload.tileTable.data(), copy_bytes, table_buf.data());
            stream.writeRawData(
                reinterpret_cast<const char*>(table_buf.data()),
                static_cast<int>(table_bytes));
        }
    } else {
        stream << static_cast<quint32>(kLegacyCharsetAndColorsBytes);
        stream.writeRawData(
            reinterpret_cast<const char*>(payload.charset.data()),
            static_cast<int>(payload.charset.size()));
        stream.writeRawData(
            reinterpret_cast<const char*>(payload.tileColors.data()),
            State::kLegacyTileColorsCount);
    }

    return out_bytes;
}

vchar64::Result<ClipboardPayload> ClipboardCodec::deserialize(const QByteArray& raw_data)
{
    // Minimum header size: 52 bytes for v2/v3, 60 bytes for v4 (adds layoutMode/reserved/tileCount).
    constexpr qsizetype kMinV2HeaderBytes = 52;
    constexpr qsizetype kMinV4HeaderBytes = 60;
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

    if (version != 2U && version != 3U && version != kFormatVersion) {
        return vchar64::Result<ClipboardPayload>::err(
            vchar64::ErrorCode::UnsupportedVersion,
            QStringLiteral("Unsupported clipboard payload version %1").arg(version));
    }

    if (version == kFormatVersion && raw_data.size() < kMinV4HeaderBytes) {
        return vchar64::Result<ClipboardPayload>::err(
            vchar64::ErrorCode::FileTooSmall,
            QStringLiteral("Clipboard buffer smaller than v4 header"));
    }

    quint8 layout_mode = 0U;
    quint8 reserved0 = 0U;
    quint8 reserved1 = 0U;
    quint8 reserved2 = 0U;
    quint32 wire_tile_count = 0U;
    if (version >= 4U) {
        stream >> layout_mode >> reserved0 >> reserved1 >> reserved2 >> wire_tile_count;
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
        || (tile_width * tile_height) > 256
        || interleaved < 1 || interleaved > 256) {
        return vchar64::Result<ClipboardPayload>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Invalid tile properties in clipboard payload"));
    }

    if (version >= 4U) {
        if (layout_mode > 1U) {
            return vchar64::Result<ClipboardPayload>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Invalid tile layoutMode %1 in v4 clipboard payload").arg(layout_mode));
        }
        if (raw_type == static_cast<qint32>(State::CopyRange::TILES)) {
            const quint32 max_allowed_tiles = (layout_mode == 1U)
                ? static_cast<quint32>(State::kMaxArbitraryTiles)
                : static_cast<quint32>(State::kLegacyTileColorsCount);
            if (wire_tile_count == 0U || wire_tile_count > max_allowed_tiles) {
                return vchar64::Result<ClipboardPayload>::err(
                    vchar64::ErrorCode::HeaderOutOfBounds,
                    QStringLiteral("Invalid v4 tileCount %1").arg(wire_tile_count));
            }
            if (layout_mode == 1U && interleaved != 1) {
                return vchar64::Result<ClipboardPayload>::err(
                    vchar64::ErrorCode::HeaderOutOfBounds,
                    QStringLiteral("Arbitrary v4 clipboard payload requires interleaved == 1"));
            }
        } else if (layout_mode != 0U || wire_tile_count != 0U) {
            return vchar64::Result<ClipboardPayload>::err(
                vchar64::ErrorCode::HeaderOutOfBounds,
                QStringLiteral("Non-tile v4 clipboard payload must have layoutMode=0 and tileCount=0"));
        }
    }

    // Require an exact match between declared byte_count (plus v3/v4 MAP color trailer)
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
    if (is_color_map) {
        if (static_cast<quint64>(remaining_bytes) < static_cast<quint64>(byte_count) + 4ULL) {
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
        : ReadCharsetOrTilesPayload(stream, version, layout_mode, wire_tile_count, byte_count, payload);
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
        if (remaining_after_header < 0
            || static_cast<quint64>(remaining_after_header) != static_cast<quint64>(color_bytes)) {
            return vchar64::Result<ClipboardPayload>::err(
                vchar64::ErrorCode::FileTooSmall,
                QStringLiteral("Clipboard map color payload byte length mismatch"));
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

    // Copy per-cell `$D800` colors only from `FOREGROUND_COLOR_PER_CHAR` maps
    // so pasting from `GLOBAL` or `PER_TILE` documents leaves destination cell
    // colors intact.
    const bool include_map_colors = (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR);
    const State::ColorMapBuffer& color_map_buffer = state.colorMap();

    payload.mapCells.assign(total_cells, uint16_t { 0U });
    if (include_map_colors) {
        payload.mapColors.assign(total_cells, State::TILE_COLORS_DEFAULT);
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
    }

    // Tight extracted subgrid has zero inter-row skip and zero offset inside mapCells.
    payload.offset = 0;
    payload.skip = 0;
    return payload;
}
