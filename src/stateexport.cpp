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

// Atomic (QSaveFile) binary, source-code, and PNG writers for StateExport.
//
// All disk writes stage through QSaveFile, explicitly convert multi-byte fields
// with qToLittleEndian, call cancelWriting() on partial write or stream errors,
// and atomically rename into place via commit().

#include "stateexport.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string_view>
#include <vector>

#include <QByteArray>
#include <QCoreApplication>
#include <QFileDevice>
#include <QIODevice>
#include <QImage>
#include <QSaveFile>
#include <QSize>
#include <QString>
#include <QTextStream>
#include <QtEndian>

#include "core/result.h"
#include "state.h"
#include "stateimport.h"

namespace {

// Writes `byte_count` bytes from `src` to `save_file`, returning false on short
// writes or qint64 overflow.
[[nodiscard]] bool WriteAllBytes(QSaveFile& save_file, const void* src, size_t byte_count)
{
    if (byte_count == 0U) {
        return true;
    }
    if (src == nullptr
        || byte_count > static_cast<size_t>(std::numeric_limits<qint64>::max())) {
        return false;
    }
    const qint64 expected_bytes = static_cast<qint64>(byte_count);
    return save_file.write(static_cast<const char*>(src), expected_bytes) == expected_bytes;
}

// Writes `word_count` 16-bit words from `words` to `out` in little-endian
// byte order using a 4 KiB stack staging buffer, returning false on null
// pointer, byte-count overflow, or short write.
[[nodiscard]] bool WriteLittleEndianWords(
    QSaveFile& out,
    const uint16_t* words,
    size_t word_count)
{
    if (word_count == 0U) {
        return true;
    }
    if (words == nullptr
        || word_count > (static_cast<size_t>(std::numeric_limits<qint64>::max()) / 2U)) {
        return false;
    }

    std::array<uint8_t, 4096> le_chunk { };
    constexpr size_t kChunkWords = le_chunk.size() / 2U;
    for (size_t offset = 0U; offset < word_count;) {
        const size_t chunk_words = std::min(kChunkWords, word_count - offset);
        for (size_t i = 0U; i < chunk_words; ++i) {
            qToLittleEndian<quint16>(words[offset + i], le_chunk.data() + i * 2U);
        }
        if (!WriteAllBytes(out, le_chunk.data(), chunk_words * 2U)) {
            return false;
        }
        offset += chunk_words;
    }
    return true;
}

// Encodes all project map names as the payload of a v6 "MNAM" metadata chunk:
//   uint16 LE entry_count, followed by entry_count * (uint16 LE utf8_len + utf8 bytes).
[[nodiscard]] QByteArray BuildMapNamesChunkPayload(const State& state)
{
    const int map_count = state.getMapCount();
    QByteArray payload;
    payload.reserve(2 + map_count * 16);

    std::array<uint8_t, 2> count_bytes { };
    qToLittleEndian<quint16>(static_cast<quint16>(map_count), count_bytes.data());
    payload.append(reinterpret_cast<const char*>(count_bytes.data()), 2);

    for (int i = 0; i < map_count; ++i) {
        const QByteArray utf8 = state.getMapName(i).left(State::kMaxMapNameLength).toUtf8();
        const quint16 byte_len = static_cast<quint16>(
            std::min<qsizetype>(utf8.size(), std::numeric_limits<quint16>::max()));
        std::array<uint8_t, 2> len_bytes { };
        qToLittleEndian<quint16>(byte_len, len_bytes.data());
        payload.append(reinterpret_cast<const char*>(len_bytes.data()), 2);
        if (byte_len > 0U) {
            payload.append(utf8.constData(), static_cast<qsizetype>(byte_len));
        }
    }
    return payload;
}

// Writes one v6 trailing metadata chunk (`4-byte FourCC`, `uint32 LE byte_length`, `payload`).
[[nodiscard]] bool WriteMetadataChunk(
    QSaveFile& save_file,
    std::string_view fourcc,
    const QByteArray& payload)
{
    if (fourcc.size() != 4U
        || payload.size() > static_cast<qsizetype>(std::numeric_limits<quint32>::max())) {
        return false;
    }
    std::array<uint8_t, 4> length_bytes { };
    qToLittleEndian<quint32>(static_cast<quint32>(payload.size()), length_bytes.data());
    return WriteAllBytes(save_file, fourcc.data(), 4U)
        && WriteAllBytes(save_file, length_bytes.data(), 4U)
        && WriteAllBytes(save_file, payload.constData(), static_cast<size_t>(payload.size()));
}

// Resolves the application version string in both GUI and headless unit-test
// contexts.
[[nodiscard]] QString EffectiveAppVersion()
{
    const QString runtime_version = QCoreApplication::applicationVersion();
    if (!runtime_version.isEmpty()) {
        return runtime_version;
    }
#ifdef VCHAR64_VERSION
    return QStringLiteral(VCHAR64_VERSION);
#else
    return QStringLiteral("0.0.0");
#endif
}

// Atomically writes raw or PRG-prefixed 8-bit / 16-bit LE payloads via
// QSaveFile, validating pointer and qint64 byte-count bounds before touching disk.
template <typename ElementT>
[[nodiscard]] vchar64::Result<qint64> SaveBinaryImpl(
    const QString& filename,
    const ElementT* buffer,
    size_t element_count,
    bool write_load_address,
    uint16_t load_address,
    const QString& format_tag,
    const QString& null_error_message)
{
    static_assert(sizeof(ElementT) == 1U || sizeof(ElementT) == 2U);

    if (element_count > 0U && buffer == nullptr) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            null_error_message);
    }

    const size_t header_bytes = write_load_address ? 2U : 0U;
    const size_t max_payload_bytes = static_cast<size_t>(std::numeric_limits<qint64>::max()) - header_bytes;
    if (element_count > (max_payload_bytes / sizeof(ElementT))) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Buffer word count overflows qint64 byte count"));
    }

    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open '%1' for %2 export: %3")
                .arg(filename, format_tag, save_file.errorString()));
    }

    bool write_ok = true;
    if (write_load_address) {
        std::array<uint8_t, 2> le_address { };
        qToLittleEndian<quint16>(load_address, le_address.data());
        write_ok = WriteAllBytes(save_file, le_address.data(), le_address.size());
    }
    if (write_ok) {
        if constexpr (sizeof(ElementT) == 1U) {
            write_ok = WriteAllBytes(save_file, buffer, element_count);
        } else {
            write_ok = WriteLittleEndianWords(save_file, buffer, element_count);
        }
    }

    if (!write_ok) {
        const QString error_message = save_file.errorString();
        save_file.cancelWriting();
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileWriteFailed,
            QStringLiteral("Failed while writing %1 file '%2': %3")
                .arg(format_tag, filename, error_message));
    }

    if (!save_file.commit()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileCommitFailed,
            QStringLiteral("Failed to commit %1 file '%2': %3")
                .arg(format_tag, filename, save_file.errorString()));
    }

    const size_t total_bytes = header_bytes + element_count * sizeof(ElementT);
    return vchar64::Result<qint64>::ok(static_cast<qint64>(total_bytes));
}

// Atomically writes 8-bit (.byte, 16 per line) or 16-bit (.word, 8 per line)
// 6502 assembly data tables via QSaveFile.
template <typename ElementT>
[[nodiscard]] vchar64::Result<qint64> SaveAsmImpl(
    const QString& filename,
    const ElementT* buffer,
    size_t element_count,
    const QString& label,
    const QString& format_tag,
    const QString& null_error_message)
{
    static_assert(sizeof(ElementT) == 1U || sizeof(ElementT) == 2U);

    if (buffer == nullptr && element_count > 0U) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            null_error_message);
    }

    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open '%1' for %2 export: %3")
                .arg(filename, format_tag, save_file.errorString()));
    }

    const QString clean_label = label.isEmpty() ? QStringLiteral("vchar64_data") : label;
    constexpr size_t kColumns = (sizeof(ElementT) == 1U) ? 16U : 8U;
    constexpr int kHexDigits = (sizeof(ElementT) == 1U) ? 2 : 4;
    constexpr const char* kDirective = (sizeof(ElementT) == 1U) ? ".byte " : ".word ";

    QTextStream out(&save_file);
    out << "; Exported using VChar64 v" << EffectiveAppVersion() << "\n";
    out << "; Total bytes: " << (element_count * sizeof(ElementT)) << "\n";
    out << clean_label << ":\n";

    for (size_t offset = 0U; offset < element_count;) {
        out << kDirective;
        size_t col = 0U;
        for (; col < kColumns && offset < element_count; ++col, ++offset) {
            if (col != 0U) {
                out << ",";
            }
            out << QStringLiteral("$%1").arg(buffer[offset], kHexDigits, 16, QLatin1Char('0'));
        }
        out << "\t; " << (offset - col) << "\n";
    }
    out << clean_label.toUpper() << "_COUNT = " << element_count << "\n";
    out.flush();

    if (out.status() != QTextStream::Ok || save_file.error() != QFileDevice::NoError) {
        const QString error_message = save_file.errorString();
        save_file.cancelWriting();
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileWriteFailed,
            QStringLiteral("Stream error while writing %1 file '%2': %3")
                .arg(format_tag, filename, error_message));
    }

    const qint64 bytes_written = save_file.pos();
    if (!save_file.commit()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileCommitFailed,
            QStringLiteral("Failed to commit %1 file '%2': %3")
                .arg(format_tag, filename, save_file.errorString()));
    }

    return vchar64::Result<qint64>::ok(bytes_written);
}

// Formats one flat ISO C17 array definition (`const uint8_t` or `const uint16_t`)
// into `out`, returning the number of exported elements on success.
template <typename ElementT>
[[nodiscard]] vchar64::Result<qint64> SaveCSectionImpl(
    QTextStream& out,
    const ElementT* buffer,
    size_t element_count,
    const QString& raw_identifier,
    const QString& empty_error_message,
    const QString& stream_error_message)
{
    static_assert(sizeof(ElementT) == 1U || sizeof(ElementT) == 2U);

    if (buffer == nullptr || element_count == 0U) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            empty_error_message);
    }

    const QString identifier = StateExport::sanitizeCIdentifier(raw_identifier);
    const QString macro_prefix = identifier.toUpper();
    constexpr size_t kColumns = (sizeof(ElementT) == 1U) ? 16U : 8U;
    constexpr int kHexDigits = (sizeof(ElementT) == 1U) ? 2 : 4;
    constexpr const char* kElementType = (sizeof(ElementT) == 1U) ? "uint8_t" : "uint16_t";

    // Emit flat ISO C17 arrays without GNU/Clang `__attribute__` extensions so
    // 6502 C compilers (cc65, oscar64, vbcc, clang-mos) compile directly.
    out << "#define " << macro_prefix << "_COUNT " << element_count << "\n";
    out << "const " << kElementType << " " << identifier << "[" << element_count << "] = {\n";

    for (size_t i = 0U; i < element_count; ++i) {
        if ((i % kColumns) == 0U) {
            out << "    ";
        }
        out << QStringLiteral("0x%1").arg(buffer[i], kHexDigits, 16, QLatin1Char('0'));
        if ((i + 1U) < element_count) {
            out << (((i % kColumns) == (kColumns - 1U)) ? ",\n" : ", ");
        } else {
            out << "\n";
        }
    }
    out << "};\n";
    out.flush();

    if (out.status() != QTextStream::Ok) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileWriteFailed,
            stream_error_message);
    }

    return vchar64::Result<qint64>::ok(static_cast<qint64>(element_count));
}

// Atomically writes a standalone ISO C17 source file (`#include <stdint.h>` +
// one flat `uint8_t` / `uint16_t` array) via QSaveFile.
template <typename ElementT>
[[nodiscard]] vchar64::Result<qint64> SaveCImpl(
    const QString& filename,
    const ElementT* buffer,
    size_t element_count,
    const QString& label,
    const QString& format_tag,
    const QString& empty_error_message,
    const QString& stream_error_message)
{
    // Validate BEFORE opening QSaveFile so invalid inputs never touch the filesystem.
    if (buffer == nullptr || element_count == 0U) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            empty_error_message);
    }

    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open '%1' for %2 export: %3")
                .arg(filename, format_tag, save_file.errorString()));
    }

    QTextStream out(&save_file);
    out << "// Exported using VChar64 v" << EffectiveAppVersion() << "\n";
    out << "// Total bytes: " << (element_count * sizeof(ElementT)) << "\n";
    out << "#include <stdint.h>\n\n";

    const vchar64::Result<qint64> section_result = SaveCSectionImpl<ElementT>(
        out, buffer, element_count, label, empty_error_message, stream_error_message);
    if (!section_result.isOk() || save_file.error() != QFileDevice::NoError) {
        const QString error_message = section_result.isOk()
            ? save_file.errorString()
            : section_result.error().detail;
        save_file.cancelWriting();
        return vchar64::Result<qint64>::err(
            section_result.isOk() ? vchar64::ErrorCode::FileWriteFailed : section_result.error().code,
            error_message);
    }

    const qint64 bytes_written = save_file.pos();
    if (!save_file.commit()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileCommitFailed,
            QStringLiteral("Failed to commit %1 file '%2': %3")
                .arg(format_tag, filename, save_file.errorString()));
    }

    return vchar64::Result<qint64>::ok(bytes_written);
}

} // namespace

vchar64::Result<qint64> StateExport::saveVChar64(
    const State& state,
    const QString& filename)
{
    const QSize map_dims = state.mapSize();
    const std::vector<State::MapBuffer>& maps = state.maps();
    const std::vector<State::ColorMapBuffer>& color_maps = state.colorMaps();
    if (map_dims.width() < 1 || map_dims.width() > State::kMaxMapDim
        || map_dims.height() < 1 || map_dims.height() > State::kMaxMapDim
        || maps.empty()
        || maps.size() > static_cast<size_t>(State::kMaxMaps)
        || color_maps.size() != maps.size()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Map dimensions or map count out of exportable VChar64 range"));
    }

    const uint64_t expected_map_bytes = static_cast<uint64_t>(map_dims.width()) * static_cast<uint64_t>(map_dims.height());
    if (expected_map_bytes > static_cast<uint64_t>(State::kMaxMapCells)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Map cell count exceeds exportable VChar64 maximum"));
    }

    const uint64_t total_map_bytes = static_cast<uint64_t>(maps.size()) * expected_map_bytes;
    if (total_map_bytes > static_cast<uint64_t>(State::kMaxTotalMapCells)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Aggregate map cell count exceeds exportable VChar64 maximum"));
    }

    for (size_t i = 0U; i < maps.size(); ++i) {
        if (static_cast<uint64_t>(maps[i].size()) != expected_map_bytes
            || static_cast<uint64_t>(color_maps[i].size()) != expected_map_bytes) {
            return vchar64::Result<qint64>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Map or color-map buffer length does not match project map dimensions"));
        }
    }

    const State::TileProperties tile_props = state.tileProperties();
    const bool is_arbitrary = (tile_props.layoutMode == State::TILE_LAYOUT_ARBITRARY);
    const int num_tiles = state.maxTiles();
    const int active_chars = state.activeCharCount();
    const int max_allowed_tiles = state.maxAllowedTiles();
    if (tile_props.size.width() < 1 || tile_props.size.width() > State::MAX_TILE_WIDTH
        || tile_props.size.height() < 1 || tile_props.size.height() > State::MAX_TILE_HEIGHT
        || num_tiles < 1 || num_tiles > max_allowed_tiles
        || active_chars < 1 || active_chars > state.maxChars()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Tile properties or charset size out of exportable VChar64 range"));
    }

    const State::CharsetBuffer& charset_buf = state.charset();
    if (charset_buf.size() != static_cast<size_t>(active_chars) * 8U) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Charset buffer length does not match active character count"));
    }

    const std::vector<State::ScreenColorMapBuffer>& screen_color_maps = state.screenColorMaps();
    if (!screen_color_maps.empty()) {
        if (screen_color_maps.size() != maps.size()) {
            return vchar64::Result<qint64>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Screen-color map count does not match project map count"));
        }
        for (size_t i = 0U; i < screen_color_maps.size(); ++i) {
            if (static_cast<uint64_t>(screen_color_maps[i].size()) != expected_map_bytes) {
                return vchar64::Result<qint64>::err(
                    vchar64::ErrorCode::InvalidDimensions,
                    QStringLiteral("Screen-color map buffer length does not match project map dimensions"));
            }
        }
    }

    const std::vector<uint16_t>& tile_table = state.tileTable();
    const size_t expected_table_entries = is_arbitrary
        ? (static_cast<size_t>(num_tiles)
              * static_cast<size_t>(tile_props.size.width())
              * static_cast<size_t>(tile_props.size.height()))
        : 0U;
    if (is_arbitrary && tile_table.size() != expected_table_entries) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Arbitrary tile table length does not match tile properties"));
    }

    const State::ExportProperties export_props = state.exportProperties();
    const bool has_custom_map_names = state.hasCustomMapNames();
    const bool needs_v6 = state.isBitmapMode()
        || active_chars > 256
        || !screen_color_maps.empty()
        || ((export_props.features & State::EXPORT_FEATURE_SCREEN_COLORS) != 0U)
        || has_custom_map_names;
    const uint8_t target_version = needs_v6 ? 6U : 5U;
    const uint8_t map_cell_width = (num_tiles > 256) ? 2U : 1U;
    const uint8_t tile_table_cell_width = (target_version >= 6U && active_chars > 256) ? 2U : 1U;
    const bool has_screen_colors = (target_version >= 6U)
        && (state.isBitmapMode() || !screen_color_maps.empty());
    const uint16_t colors_count = is_arbitrary
        ? static_cast<uint16_t>(num_tiles)
        : static_cast<uint16_t>(std::max(State::kLegacyTileColorsCount, num_tiles));

    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open '%1' for atomic save: %2")
                .arg(filename, save_file.errorString()));
    }

    // Value-initialize to guarantee zero uninitialized stack-padding leaks.
    // Emit v5 for standard Text/ECM projects and v6 when Bitmap modes, >256 chars,
    // or Screen RAM color planes are present.
    StateImport::VChar64Header header { };
    std::memcpy(header.id, "VChar", 5);
    header.version = target_version;

    for (int pen = 0; pen < 4; ++pen) {
        header.colors[pen] = static_cast<uint8_t>(
            static_cast<unsigned int>(state.getGlobalColorForPen(pen)) & 0x0FU);
    }

    header.num_chars = qToLittleEndian<quint16>(static_cast<quint16>(active_chars));

    header.tile_width = static_cast<uint8_t>(tile_props.size.width());
    header.tile_height = static_cast<uint8_t>(tile_props.size.height());
    header.char_interleaved = static_cast<uint8_t>(tile_props.interleaved);
    header.vic_res = static_cast<uint8_t>(state.characterMode());
    header.color_mode = static_cast<uint8_t>(state.getForegroundColorMode());
    header.map_width = qToLittleEndian<quint16>(static_cast<quint16>(map_dims.width()));
    header.map_height = qToLittleEndian<quint16>(static_cast<quint16>(map_dims.height()));

    header.address_charset = qToLittleEndian<quint16>(export_props.addresses[0]);
    header.address_map = qToLittleEndian<quint16>(export_props.addresses[1]);
    header.address_attribs = qToLittleEndian<quint16>(export_props.addresses[2]);
    const uint8_t valid_feature_mask = (target_version >= 6U)
        ? static_cast<uint8_t>(State::EXPORT_FEATURE_V6_VALID_MASK)
        : static_cast<uint8_t>(State::EXPORT_FEATURE_V5_VALID_MASK);
    header.export_features = static_cast<uint8_t>(export_props.features & valid_feature_mask);
    header.export_format = static_cast<uint8_t>(export_props.format);
    header.keyboard_mapping = static_cast<uint8_t>(state.getKeyboardMapping());
    header.bg_color_3 = static_cast<uint8_t>(
        static_cast<unsigned int>(state.getGlobalColorForPen(State::PEN_BACKGROUND3)) & 0x0FU);
    header.num_maps = static_cast<uint8_t>(maps.size());

    StateImport::VChar64V5ExtHeader ext_header { };
    ext_header.tile_layout_mode = is_arbitrary ? 1U : 0U;
    ext_header.map_cell_width = map_cell_width;
    ext_header.num_tiles = qToLittleEndian<quint16>(static_cast<quint16>(num_tiles));
    ext_header.colors_count = qToLittleEndian<quint16>(colors_count);
    ext_header.address_tiles = qToLittleEndian<quint16>(export_props.addresses[3]);
    ext_header.map_export_width = static_cast<uint8_t>(export_props.mapWidth);
    if (target_version >= 6U) {
        ext_header.reserved[0] = tile_table_cell_width;
        ext_header.reserved[1] = has_screen_colors ? 1U : 0U;
        qToLittleEndian<quint16>(export_props.addresses[4], &ext_header.reserved[2]);
        ext_header.reserved[4] = has_custom_map_names ? StateImport::kV6FlagHasMetadataChunks : 0U;
    }

    const State::TileColorsBuffer& colors_buf = state.tileColors();
    std::vector<uint8_t> masked_tile_colors(static_cast<size_t>(colors_count), State::TILE_COLORS_DEFAULT);
    const size_t color_copy_count = std::min(masked_tile_colors.size(), colors_buf.size());
    for (size_t i = 0U; i < color_copy_count; ++i) {
        masked_tile_colors[i] = static_cast<uint8_t>(colors_buf[i] & 0x0FU);
    }

    bool write_ok = WriteAllBytes(save_file, &header, sizeof(header))
        && WriteAllBytes(save_file, &ext_header, sizeof(ext_header))
        && WriteAllBytes(save_file, charset_buf.data(), charset_buf.size())
        && WriteAllBytes(save_file, masked_tile_colors.data(), masked_tile_colors.size());
    if (write_ok && expected_table_entries > 0U) {
        if (tile_table_cell_width == 2U) {
            write_ok = WriteLittleEndianWords(save_file, tile_table.data(), expected_table_entries);
        } else {
            std::vector<uint8_t> narrow_table(expected_table_entries, 0U);
            for (size_t i = 0U; i < expected_table_entries; ++i) {
                narrow_table[i] = static_cast<uint8_t>(tile_table[i] & 0xFFU);
            }
            write_ok = WriteAllBytes(save_file, narrow_table.data(), expected_table_entries);
        }
    }
    if (write_ok) {
        if (map_cell_width == 2U) {
            for (const State::MapBuffer& map_buf : maps) {
                if (!WriteLittleEndianWords(save_file, map_buf.data(), map_buf.size())) {
                    write_ok = false;
                    break;
                }
            }
        } else {
            std::array<uint8_t, 4096> narrow_chunk { };
            for (const State::MapBuffer& map_buf : maps) {
                size_t offset = 0U;
                while (offset < map_buf.size()) {
                    const size_t chunk_size = std::min(narrow_chunk.size(), map_buf.size() - offset);
                    for (size_t i = 0U; i < chunk_size; ++i) {
                        narrow_chunk[i] = static_cast<uint8_t>(map_buf[offset + i] & 0xFFU);
                    }
                    if (!WriteAllBytes(save_file, narrow_chunk.data(), chunk_size)) {
                        write_ok = false;
                        break;
                    }
                    offset += chunk_size;
                }
                if (!write_ok) {
                    break;
                }
            }
        }
    }
    if (write_ok) {
        std::array<uint8_t, 4096> masked_chunk { };
        for (const State::ColorMapBuffer& color_buf : color_maps) {
            size_t offset = 0U;
            while (offset < color_buf.size()) {
                const size_t chunk_size = std::min(masked_chunk.size(), color_buf.size() - offset);
                for (size_t i = 0U; i < chunk_size; ++i) {
                    masked_chunk[i] = static_cast<uint8_t>(color_buf[offset + i] & 0x0FU);
                }
                if (!WriteAllBytes(save_file, masked_chunk.data(), chunk_size)) {
                    write_ok = false;
                    break;
                }
                offset += chunk_size;
            }
            if (!write_ok) {
                break;
            }
        }
    }
    if (write_ok && has_screen_colors) {
        const State::TileScreenColorsBuffer& tile_screen_colors = state.tileScreenColors();
        std::vector<uint8_t> staged_tile_screen_colors(
            static_cast<size_t>(colors_count),
            State::kDefaultScreenColor);
        const size_t screen_copy_count = std::min(staged_tile_screen_colors.size(), tile_screen_colors.size());
        std::copy_n(tile_screen_colors.begin(), screen_copy_count, staged_tile_screen_colors.begin());
        write_ok = WriteAllBytes(
            save_file,
            staged_tile_screen_colors.data(),
            staged_tile_screen_colors.size());
        if (write_ok) {
            if (!screen_color_maps.empty()) {
                for (const State::ScreenColorMapBuffer& screen_buf : screen_color_maps) {
                    if (!WriteAllBytes(save_file, screen_buf.data(), screen_buf.size())) {
                        write_ok = false;
                        break;
                    }
                }
            } else {
                const std::vector<uint8_t> default_screen_plane(
                    static_cast<size_t>(expected_map_bytes),
                    State::kDefaultScreenColor);
                for (size_t i = 0U; i < maps.size(); ++i) {
                    if (!WriteAllBytes(save_file, default_screen_plane.data(), default_screen_plane.size())) {
                        write_ok = false;
                        break;
                    }
                }
            }
        }
    }

    uint64_t metadata_bytes = 0ULL;
    if (write_ok && has_custom_map_names) {
        const QByteArray map_names_payload = BuildMapNamesChunkPayload(state);
        write_ok = WriteMetadataChunk(save_file, "MNAM", map_names_payload);
        metadata_bytes = 8ULL + static_cast<uint64_t>(map_names_payload.size());
    }

    if (!write_ok) {
        const QString error_message = save_file.errorString();
        save_file.cancelWriting();
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileWriteFailed,
            QStringLiteral("Failed while writing '%1': %2").arg(filename, error_message));
    }

    const uint64_t tile_table_bytes = static_cast<uint64_t>(expected_table_entries)
        * static_cast<uint64_t>(tile_table_cell_width);
    const uint64_t screen_colors_bytes = has_screen_colors
        ? (static_cast<uint64_t>(colors_count) + total_map_bytes)
        : 0ULL;
    const uint64_t total_written = static_cast<uint64_t>(sizeof(header))
        + static_cast<uint64_t>(sizeof(ext_header))
        + static_cast<uint64_t>(charset_buf.size())
        + static_cast<uint64_t>(colors_count)
        + tile_table_bytes
        + (static_cast<uint64_t>(map_cell_width) + 1ULL) * total_map_bytes
        + screen_colors_bytes
        + metadata_bytes;
    const qint64 total_bytes = static_cast<qint64>(total_written);

    if (!save_file.commit()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileCommitFailed,
            QStringLiteral("Failed to commit '%1': %2").arg(filename, save_file.errorString()));
    }

    return vchar64::Result<qint64>::ok(total_bytes);
}

vchar64::Result<qint64> StateExport::saveRaw(
    const QString& filename,
    const uint8_t* buffer,
    size_t buffer_size)
{
    return SaveBinaryImpl<uint8_t>(
        filename,
        buffer,
        buffer_size,
        false,
        0U,
        QStringLiteral("RAW"),
        QStringLiteral("Null buffer passed to saveRaw"));
}

vchar64::Result<qint64> StateExport::saveRaw16(
    const QString& filename,
    const uint16_t* buffer,
    size_t word_count)
{
    return SaveBinaryImpl<uint16_t>(
        filename,
        buffer,
        word_count,
        false,
        0U,
        QStringLiteral("RAW16"),
        QStringLiteral("Null buffer passed to saveRaw16"));
}

vchar64::Result<qint64> StateExport::savePRG(
    const QString& filename,
    const uint8_t* buffer,
    size_t buffer_size,
    uint16_t address)
{
    return SaveBinaryImpl<uint8_t>(
        filename,
        buffer,
        buffer_size,
        true,
        address,
        QStringLiteral("PRG"),
        QStringLiteral("Null buffer passed to savePRG"));
}

vchar64::Result<qint64> StateExport::savePRG16(
    const QString& filename,
    const uint16_t* buffer,
    size_t word_count,
    uint16_t address)
{
    return SaveBinaryImpl<uint16_t>(
        filename,
        buffer,
        word_count,
        true,
        address,
        QStringLiteral("PRG16"),
        QStringLiteral("Null buffer passed to savePRG16"));
}

vchar64::Result<qint64> StateExport::saveAsm(
    const QString& filename,
    const uint8_t* buffer,
    size_t buffer_size,
    const QString& label)
{
    return SaveAsmImpl<uint8_t>(
        filename,
        buffer,
        buffer_size,
        label,
        QStringLiteral("ASM"),
        QStringLiteral("Null buffer passed to saveAsm"));
}

vchar64::Result<qint64> StateExport::saveAsm16(
    const QString& filename,
    const uint16_t* buffer,
    size_t word_count,
    const QString& label)
{
    return SaveAsmImpl<uint16_t>(
        filename,
        buffer,
        word_count,
        label,
        QStringLiteral("ASM16"),
        QStringLiteral("Null buffer passed to saveAsm16"));
}

QString StateExport::sanitizeCIdentifier(const QString& raw_name)
{
    QString clean;
    clean.reserve(raw_name.size() + 1);

    for (const QChar ch : raw_name) {
        const char16_t code_unit = ch.unicode();
        const bool is_ascii_alnum_or_underscore = (code_unit >= u'A' && code_unit <= u'Z')
            || (code_unit >= u'a' && code_unit <= u'z')
            || (code_unit >= u'0' && code_unit <= u'9')
            || (code_unit == u'_');
        clean.append(is_ascii_alnum_or_underscore ? ch : QLatin1Char('_'));
    }

    if (clean.isEmpty()) {
        return QStringLiteral("vchar64_data");
    }

    const char16_t first_char = clean.front().unicode();
    if (first_char >= u'0' && first_char <= u'9') {
        clean.prepend(QLatin1Char('_'));
    }

    return clean;
}

vchar64::Result<qint64> StateExport::saveCSection(
    QTextStream& out,
    const uint8_t* buffer,
    size_t buffer_size,
    const QString& raw_identifier)
{
    return SaveCSectionImpl<uint8_t>(
        out,
        buffer,
        buffer_size,
        raw_identifier,
        QStringLiteral("Cannot export empty C byte array"),
        QStringLiteral("Stream write failed while formatting C byte array"));
}

vchar64::Result<qint64> StateExport::saveC(
    const QString& filename,
    const uint8_t* buffer,
    size_t buffer_size,
    const QString& label)
{
    return SaveCImpl<uint8_t>(
        filename,
        buffer,
        buffer_size,
        label,
        QStringLiteral("C"),
        QStringLiteral("Cannot export empty C byte array"),
        QStringLiteral("Stream write failed while formatting C byte array"));
}

vchar64::Result<qint64> StateExport::saveCSection16(
    QTextStream& out,
    const uint16_t* buffer,
    size_t word_count,
    const QString& raw_identifier)
{
    return SaveCSectionImpl<uint16_t>(
        out,
        buffer,
        word_count,
        raw_identifier,
        QStringLiteral("Cannot export empty C word array"),
        QStringLiteral("Stream write failed while formatting C word array"));
}

vchar64::Result<qint64> StateExport::saveC16(
    const QString& filename,
    const uint16_t* buffer,
    size_t word_count,
    const QString& label)
{
    return SaveCImpl<uint16_t>(
        filename,
        buffer,
        word_count,
        label,
        QStringLiteral("C16"),
        QStringLiteral("Cannot export empty C word array"),
        QStringLiteral("Stream write failed while formatting C word array"));
}

vchar64::Result<qint64> StateExport::savePNG(
    const QString& filename,
    const QImage& image)
{
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Cannot save null or empty QImage to PNG"));
    }

    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open '%1' for PNG export: %2")
                .arg(filename, save_file.errorString()));
    }

    if (!image.save(&save_file, "PNG") || save_file.error() != QFileDevice::NoError) {
        const QString error_message = save_file.errorString();
        save_file.cancelWriting();
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileWriteFailed,
            QStringLiteral("Failed while encoding PNG '%1': %2").arg(filename, error_message));
    }

    const qint64 bytes_written = save_file.pos();
    if (!save_file.commit()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileCommitFailed,
            QStringLiteral("Failed to commit PNG '%1': %2")
                .arg(filename, save_file.errorString()));
    }

    return vchar64::Result<qint64>::ok(bytes_written);
}
