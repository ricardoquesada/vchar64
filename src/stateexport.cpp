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

#include "stateexport.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QChar>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QIODevice>
#include <QImage>
#include <QLatin1Char>
#include <QLatin1String>
#include <QSaveFile>
#include <QSet>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QTemporaryDir>
#include <QTextStream>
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
#include "fileutils.h"
#include "state.h"
#include "stateimport.h"

namespace {

constexpr uint8_t kKerningChunkVersion = 1U;
constexpr uint8_t kKerningFlagEnabled = 0x01U;
constexpr uint8_t kKerningFlagExportChecked = 0x02U;
constexpr uint8_t kKerningBinaryFlagIndexWidth16 = 0x01U;
constexpr uint8_t kKerningBinaryFlagMetricWidth16 = 0x02U;
constexpr size_t kMaxKerningGlyphCount = 65535U;

// Flushes `out`, validates stream/file errors, and atomically commits
// `save_file`, returning total bytes written on success.
[[nodiscard]] vchar64::Result<qint64> CommitTextSaveFile(
    QSaveFile& save_file,
    QTextStream& out,
    const QString& filename,
    const QString& format_tag)
{
    out.flush();
    if (out.status() != QTextStream::Ok || save_file.error() != QFileDevice::NoError) {
        const QString error_message = save_file.errorString();
        save_file.cancelWriting();
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileWriteFailed,
            QStringLiteral("Stream error while writing %1 '%2': %3")
                .arg(format_tag, filename, error_message));
    }

    const qint64 bytes_written = save_file.pos();
    if (!save_file.commit()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileCommitFailed,
            QStringLiteral("Failed to commit %1 '%2': %3")
                .arg(format_tag, filename, save_file.errorString()));
    }

    return vchar64::Result<qint64>::ok(bytes_written);
}

// Writes `byte_count` bytes from `source` to `save_file`, returning false on
// short writes or qint64 overflow.
[[nodiscard]] bool WriteAllBytes(QSaveFile& save_file, const void* source, size_t byte_count)
{
    if (byte_count == 0U) {
        return true;
    }
    if (source == nullptr
        || byte_count > static_cast<size_t>(std::numeric_limits<qint64>::max())) {
        return false;
    }
    const qint64 expected_bytes = static_cast<qint64>(byte_count);
    return save_file.write(static_cast<const char*>(source), expected_bytes) == expected_bytes;
}

// Writes `word_count` 16-bit words from `words` to `save_file` in little-endian
// byte order using a 4 KiB stack staging buffer, returning false on null
// pointer, byte-count overflow, or short write.
[[nodiscard]] bool WriteLittleEndianWords(
    QSaveFile& save_file,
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

    std::array<uint8_t, 4096> little_endian_chunk { };
    constexpr size_t kChunkWords = little_endian_chunk.size() / 2U;
    for (size_t offset = 0U; offset < word_count;) {
        const size_t chunk_words = std::min(kChunkWords, word_count - offset);
        for (size_t i = 0U; i < chunk_words; ++i) {
            qToLittleEndian<quint16>(words[offset + i], little_endian_chunk.data() + i * 2U);
        }
        if (!WriteAllBytes(save_file, little_endian_chunk.data(), chunk_words * 2U)) {
            return false;
        }
        offset += chunk_words;
    }
    return true;
}

// Encodes all project map names into a v6 "MNAM" metadata chunk payload and
// returns the serialized bytes:
//   uint16 LE entry_count, followed by entry_count * (uint16 LE utf8_len + utf8 bytes).
[[nodiscard]] QByteArray BuildMapNamesChunkPayload(const State& state)
{
    const int map_count = state.getMapCount();
    QByteArray payload;
    payload.reserve(2 + map_count * 16);

    std::array<uint8_t, 2> count_bytes { };
    qToLittleEndian<quint16>(static_cast<quint16>(map_count), count_bytes.data());
    payload.append(reinterpret_cast<const char*>(count_bytes.data()), 2);

    for (int map_index = 0; map_index < map_count; ++map_index) {
        const QByteArray utf8 = state.getMapName(map_index).left(State::kMaxMapNameLength).toUtf8();
        const quint16 byte_length = static_cast<quint16>(
            std::min<qsizetype>(utf8.size(), std::numeric_limits<quint16>::max()));
        std::array<uint8_t, 2> length_bytes { };
        qToLittleEndian<quint16>(byte_length, length_bytes.data());
        payload.append(reinterpret_cast<const char*>(length_bytes.data()), 2);
        if (byte_length > 0U) {
            payload.append(utf8.constData(), static_cast<qsizetype>(byte_length));
        }
    }
    return payload;
}

// Encodes the normalized kerning table and kerning export preferences into a
// v6 "KERN" metadata chunk payload. Returns the packed little-endian layout:
//   [0] version (1), [1] flags (bit 0 = enabled, bit 1 = export checked),
//   [2] default_tracking_px, [3] reserved (0), [4..5] uint16 LE address,
//   [6..7] uint16 LE glyph_count, [8..9] uint16 LE pair_count,
//   glyph_count * (int16 LE leftMargin, uint16 LE advanceWidth, uint32 LE cp),
//   pair_count * (uint16 LE leftTile, uint16 LE rightTile, int16 LE deltaPx).
[[nodiscard]] QByteArray BuildFontKerningChunkPayload(
    const State& state,
    const State::ExportProperties& export_properties,
    int tile_count_bound)
{
    vchar64::FontKerningTable normalized = state.fontKerning();
    normalized.normalize(std::max(1, tile_count_bound), state.maxTileWidthAcrossBanks() * 8);

    const bool kerning_enabled = normalized.enabled && !normalized.glyphs.empty();
    const bool export_checked = (export_properties.features & State::EXPORT_FEATURE_KERNING) != 0U;
    const uint8_t flags = static_cast<uint8_t>(
        (kerning_enabled ? kKerningFlagEnabled : 0U)
        | (export_checked ? kKerningFlagExportChecked : 0U));
    const uint16_t glyph_count = kerning_enabled
        ? static_cast<uint16_t>(std::min<size_t>(normalized.glyphs.size(), kMaxKerningGlyphCount))
        : uint16_t { 0U };
    const uint16_t pair_count = kerning_enabled
        ? static_cast<uint16_t>(std::min<size_t>(
              normalized.pairs.size(),
              static_cast<size_t>(vchar64::FontKerningTable::kMaxPairs)))
        : uint16_t { 0U };

    const size_t total_size = 10U
        + static_cast<size_t>(glyph_count) * 8U
        + static_cast<size_t>(pair_count) * 6U;
    QByteArray payload(static_cast<qsizetype>(total_size), '\0');
    uchar* const destination = reinterpret_cast<uchar*>(payload.data());

    destination[0] = kKerningChunkVersion;
    destination[1] = flags;
    destination[2] = normalized.defaultTrackingPx;
    destination[3] = 0U;
    qToLittleEndian<quint16>(export_properties.addresses[5], destination + 4);
    qToLittleEndian<quint16>(glyph_count, destination + 6);
    qToLittleEndian<quint16>(pair_count, destination + 8);

    size_t offset = 10U;
    for (size_t glyph_index = 0U; glyph_index < static_cast<size_t>(glyph_count); ++glyph_index) {
        const vchar64::GlyphSpacingMetric& glyph = normalized.glyphs[glyph_index];
        qToLittleEndian<quint16>(static_cast<quint16>(glyph.leftMargin), destination + offset);
        qToLittleEndian<quint16>(glyph.advanceWidth, destination + offset + 2U);
        qToLittleEndian<quint32>(static_cast<quint32>(glyph.codePoint), destination + offset + 4U);
        offset += 8U;
    }

    for (size_t pair_index = 0U; pair_index < static_cast<size_t>(pair_count); ++pair_index) {
        const vchar64::KerningPair& pair = normalized.pairs[pair_index];
        qToLittleEndian<quint16>(pair.leftTile, destination + offset);
        qToLittleEndian<quint16>(pair.rightTile, destination + offset + 2U);
        qToLittleEndian<quint16>(static_cast<quint16>(pair.deltaPx), destination + offset + 4U);
        offset += 6U;
    }

    return payload;
}

// Encodes per-character Color RAM and optional Bitmap Screen RAM colors into a
// v6 "CHCL" metadata chunk payload and returns the serialized bytes:
//   uint16 LE count, count * (char_color & 0x0F), uint8 has_screen_colors (0|1),
//   optional count * char_screen_color.
[[nodiscard]] QByteArray BuildCharColorsChunkPayload(const State& state)
{
    const int active_chars = state.activeCharCountForBank(0);
    const uint16_t count = static_cast<uint16_t>(std::max(1, active_chars));
    const State::CharColorsBuffer& char_colors = state.getCharColorsForBank(0);
    const State::CharScreenColorsBuffer& char_screen_colors = state.getCharScreenColorsForBank(0);
    const bool has_screen_colors = state.isBitmapModeForBank(0) || !char_screen_colors.empty();

    const size_t total_size = 2U
        + static_cast<size_t>(count)
        + 1U
        + (has_screen_colors ? static_cast<size_t>(count) : 0U);
    QByteArray payload(static_cast<qsizetype>(total_size), '\0');
    uchar* const destination = reinterpret_cast<uchar*>(payload.data());

    qToLittleEndian<quint16>(count, destination);
    for (size_t char_index = 0U; char_index < static_cast<size_t>(count); ++char_index) {
        const uint8_t color = (char_index < char_colors.size())
            ? static_cast<uint8_t>(char_colors[char_index] & 0x0FU)
            : State::TILE_COLORS_DEFAULT;
        destination[2U + char_index] = color;
    }

    const size_t flag_offset = 2U + static_cast<size_t>(count);
    destination[flag_offset] = has_screen_colors ? 1U : 0U;
    if (has_screen_colors) {
        const size_t screen_offset = flag_offset + 1U;
        for (size_t char_index = 0U; char_index < static_cast<size_t>(count); ++char_index) {
            destination[screen_offset + char_index] = (char_index < char_screen_colors.size())
                ? char_screen_colors[char_index]
                : State::kDefaultScreenColor;
        }
    }

    return payload;
}

// Encodes 4-bit per-character materials and material export preferences into a
// v6 "CHMT" metadata chunk payload and returns the serialized bytes:
//   uint8 export_enabled (0|1), uint16 LE address_materials, uint16 LE count,
//   count * (material & 0x0F). Allows count == 0 when only export preferences
//   differ from defaults.
[[nodiscard]] QByteArray BuildCharMaterialsChunkPayload(
    const State& state,
    const State::ExportProperties& export_properties)
{
    const bool export_enabled = (export_properties.features & State::EXPORT_FEATURE_CHAR_MATERIALS) != 0U;
    const std::vector<uint8_t>& bank0_materials = state.getCharMaterialsForBank(0);
    const bool has_non_default = std::any_of(
        bank0_materials.begin(),
        bank0_materials.end(),
        [](uint8_t m) { return (m & State::kMaxCharMaterial) != 0U; });
    const uint16_t count = has_non_default
        ? static_cast<uint16_t>(state.activeCharCountForBank(0))
        : uint16_t { 0U };

    const size_t total_size = 5U + static_cast<size_t>(count);
    QByteArray payload(static_cast<qsizetype>(total_size), '\0');
    uchar* const destination = reinterpret_cast<uchar*>(payload.data());

    destination[0] = export_enabled ? 1U : 0U;
    qToLittleEndian<quint16>(export_properties.addresses[6], destination + 1);
    qToLittleEndian<quint16>(count, destination + 3);
    for (size_t char_index = 0U; char_index < static_cast<size_t>(count); ++char_index) {
        destination[5U + char_index] = static_cast<uint8_t>(
            state.getCharMaterialInBank(0, static_cast<int>(char_index)) & State::kMaxCharMaterial);
    }

    return payload;
}

// Encodes 8-bit per-tile tags and tag export preferences into a v6 "TLTG"
// metadata chunk payload and returns the serialized bytes:
//   uint8 export_enabled (0|1), uint16 LE address_tile_tags, uint16 LE count,
//   count * tile_tag. Allows count == 0 when only export preferences differ.
[[nodiscard]] QByteArray BuildTileTagsChunkPayload(
    const State& state,
    const State::ExportProperties& export_properties)
{
    const bool export_enabled = (export_properties.features & State::EXPORT_FEATURE_TILE_TAGS) != 0U;
    const std::vector<uint8_t>& bank0_tags = state.getTileTagsForBank(0);
    const bool has_non_default = std::any_of(
        bank0_tags.begin(),
        bank0_tags.end(),
        [](uint8_t t) { return t != 0U; });
    const uint16_t count = has_non_default
        ? static_cast<uint16_t>(state.maxTilesForBank(0))
        : uint16_t { 0U };

    const size_t total_size = 5U + static_cast<size_t>(count);
    QByteArray payload(static_cast<qsizetype>(total_size), '\0');
    uchar* const destination = reinterpret_cast<uchar*>(payload.data());

    destination[0] = export_enabled ? 1U : 0U;
    qToLittleEndian<quint16>(export_properties.addresses[7], destination + 1);
    qToLittleEndian<quint16>(count, destination + 3);
    for (size_t i = 0U; i < static_cast<size_t>(count); ++i) {
        destination[5U + i] = state.getTileTagInBank(0, static_cast<int>(i));
    }

    return payload;
}

// Encodes sanitized per-tile ASCII names into a v6 "TLNM" metadata chunk and
// returns the serialized bytes:
//   uint16 LE count, count * (uint16 LE byte_length + UTF-8/ASCII bytes).
[[nodiscard]] QByteArray BuildTileNamesChunkPayload(const State& state)
{
    const int tile_count = state.maxTilesForBank(0);
    QByteArray payload;
    payload.reserve(2 + tile_count * 12);

    std::array<uint8_t, 2> count_bytes { };
    qToLittleEndian<quint16>(static_cast<quint16>(tile_count), count_bytes.data());
    payload.append(reinterpret_cast<const char*>(count_bytes.data()), 2);

    for (int tile_index = 0; tile_index < tile_count; ++tile_index) {
        const QByteArray utf8 = State::sanitizeTileName(state.getTileNameInBank(0, tile_index)).toUtf8();
        const quint16 byte_length = static_cast<quint16>(
            std::min<qsizetype>(utf8.size(), std::numeric_limits<quint16>::max()));
        std::array<uint8_t, 2> length_bytes { };
        qToLittleEndian<quint16>(byte_length, length_bytes.data());
        payload.append(reinterpret_cast<const char*>(length_bytes.data()), 2);
        if (byte_length > 0U) {
            payload.append(utf8.constData(), static_cast<qsizetype>(byte_length));
        }
    }

    return payload;
}

// Holds the normalized kerning table, adaptive width flags, and serialized
// bytes shared by the RAW, PRG, ASM, and ISO C17 kerning exporters.
struct PreparedKerningExport {
    vchar64::FontKerningTable table;
    std::vector<uint8_t> binary;
    bool index_width_16 = false;
    bool metric_width_16 = false;
};

// Validates kerning export inputs before touching disk. Returns a normalized
// table, binary wire bytes, and adaptive width flags, or InvalidDimensions.
[[nodiscard]] vchar64::Result<PreparedKerningExport> PrepareKerningExport(
    const vchar64::FontKerningTable& table,
    int tile_width_chars,
    int tile_height_chars)
{
    if (!table.enabled || table.glyphs.empty()) {
        return vchar64::Result<PreparedKerningExport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Cannot export empty or disabled font kerning table"));
    }
    if (tile_width_chars < 1 || tile_width_chars > State::MAX_TILE_WIDTH
        || tile_height_chars < 1 || tile_height_chars > State::MAX_TILE_HEIGHT) {
        return vchar64::Result<PreparedKerningExport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Kerning export tile dimensions %1x%2 out of range [1..%3]")
                .arg(tile_width_chars)
                .arg(tile_height_chars)
                .arg(State::MAX_TILE_WIDTH));
    }

    PreparedKerningExport prepared;
    prepared.table = table;
    const int glyph_count = static_cast<int>(
        std::min<size_t>(prepared.table.glyphs.size(), kMaxKerningGlyphCount));
    prepared.table.normalize(glyph_count, tile_width_chars * 8);
    if (!prepared.table.enabled || prepared.table.glyphs.empty()) {
        return vchar64::Result<PreparedKerningExport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Cannot export empty or disabled font kerning table"));
    }

    prepared.binary = vchar64::serializeKerningBinary(
        prepared.table,
        tile_width_chars,
        tile_height_chars);
    if (prepared.binary.size() < 8U) {
        return vchar64::Result<PreparedKerningExport>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Failed to serialize font kerning table"));
    }

    const uint8_t flags = prepared.binary[4];
    prepared.index_width_16 = (flags & kKerningBinaryFlagIndexWidth16) != 0U;
    prepared.metric_width_16 = (flags & kKerningBinaryFlagMetricWidth16) != 0U;
    return vchar64::Result<PreparedKerningExport>::ok(std::move(prepared));
}

// Formats `code_point` for single-line comments in 6502 ASM or ISO C output.
// Escapes control characters, quotes, backslashes, and C comment delimiters
// ('*' and '/') as U+XXXX to prevent line injection or comment breakouts.
// Returns an empty string when `code_point` is 0.
[[nodiscard]] QString FormatKerningCodePointLabel(char32_t code_point, bool is_c_comment)
{
    if (code_point == 0U) {
        return QString();
    }
    const bool is_safe_ascii = (code_point >= 0x20U && code_point <= 0x7EU)
        && code_point != U'\''
        && code_point != U'\\'
        && (!is_c_comment || (code_point != U'*' && code_point != U'/'));
    if (is_safe_ascii) {
        return QStringLiteral("'%1'").arg(QChar(static_cast<char16_t>(code_point)));
    }
    const QString hex = QString::number(static_cast<quint32>(code_point), 16)
                            .toUpper()
                            .rightJustified(4, QLatin1Char('0'));
    return QStringLiteral("U+%1").arg(hex);
}

// Formats "tile <index>" with an optional sanitized code-point annotation.
[[nodiscard]] QString FormatKerningTileAnnotation(
    uint16_t tile_index,
    char32_t code_point,
    bool is_c_comment)
{
    const QString label = FormatKerningCodePointLabel(code_point, is_c_comment);
    if (label.isEmpty()) {
        return QStringLiteral("tile %1").arg(tile_index);
    }
    return QStringLiteral("tile %1 (%2)").arg(tile_index).arg(label);
}

// Formats an unsigned 8-bit value as a lowercase 6502 $xx hex literal.
[[nodiscard]] QString FormatAsmHexByte(uint8_t value)
{
    return QStringLiteral("$%1").arg(static_cast<unsigned int>(value), 2, 16, QLatin1Char('0'));
}

// Formats an unsigned 16-bit value as a lowercase 6502 $xxxx hex literal.
[[nodiscard]] QString FormatAsmHexWord(uint16_t value)
{
    return QStringLiteral("$%1").arg(static_cast<unsigned int>(value), 4, 16, QLatin1Char('0'));
}

// Writes one v6 trailing metadata chunk (`4-byte FourCC`, `uint32 LE byte_length`,
// `payload`), returning false if `fourcc` is not 4 bytes, `payload` exceeds the
// authoritative `StateImport::maxMetadataChunkBytes(fourcc)` ceiling (setting
// `*out_oversized` when non-null), or any write fails.
[[nodiscard]] bool WriteMetadataChunk(
    QSaveFile& save_file,
    std::string_view fourcc,
    const QByteArray& payload,
    bool* out_oversized = nullptr)
{
    if (fourcc.size() != 4U || payload.size() < 0) {
        return false;
    }
    const uint32_t max_chunk_bytes = StateImport::maxMetadataChunkBytes(fourcc);
    if (static_cast<uint64_t>(payload.size()) > static_cast<uint64_t>(max_chunk_bytes)) {
        if (out_oversized != nullptr) {
            *out_oversized = true;
        }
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
        std::array<uint8_t, 2> little_endian_address { };
        qToLittleEndian<quint16>(load_address, little_endian_address.data());
        write_ok = WriteAllBytes(save_file, little_endian_address.data(), little_endian_address.size());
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

// Sanitizes a name for single-line 6502 ASM or ISO C block comments. Enforces
// printable ASCII (`0x20..0x7E`), caps length to `max_length`, and strips C
// comment delimiters (`/*` and `*/`) when `is_c_comment` is true.
[[nodiscard]] QString SanitizeNameForComment(
    const QString& raw_name,
    int max_length,
    bool is_c_comment)
{
    QString clean = vchar64::SanitizePrintableAsciiName(raw_name, max_length);
    if (!is_c_comment || clean.isEmpty()) {
        return clean;
    }
    while (clean.contains(QStringLiteral("*/")) || clean.contains(QStringLiteral("/*"))) {
        clean.replace(QStringLiteral("*/"), QStringLiteral("_"));
        clean.replace(QStringLiteral("/*"), QStringLiteral("_"));
    }
    return clean;
}

constexpr std::array<char, 16> kHexChars = {
    '0',
    '1',
    '2',
    '3',
    '4',
    '5',
    '6',
    '7',
    '8',
    '9',
    'a',
    'b',
    'c',
    'd',
    'e',
    'f',
};

// Formats an 8-bit or 16-bit unsigned value into a NUL-terminated stack hex
// literal (`$xx`/`$xxxx` for ASM, `0xxx`/`0xxxxx` for C) without heap
// allocation. Returns a pointer to the formatted string inside `out_buffer`.
template <typename ElementT>
[[nodiscard]] const char* FormatHexLiteral(
    bool c_prefix,
    ElementT value,
    std::array<char, 8>& out_buffer) noexcept
{
    size_t write_index = 0U;
    if (c_prefix) {
        out_buffer[write_index++] = '0';
        out_buffer[write_index++] = 'x';
    } else {
        out_buffer[write_index++] = '$';
    }
    const unsigned int numeric_value = static_cast<unsigned int>(value);
    if constexpr (sizeof(ElementT) == 2U) {
        out_buffer[write_index++] = kHexChars[(numeric_value >> 12U) & 0x0FU];
        out_buffer[write_index++] = kHexChars[(numeric_value >> 8U) & 0x0FU];
    }
    out_buffer[write_index++] = kHexChars[(numeric_value >> 4U) & 0x0FU];
    out_buffer[write_index++] = kHexChars[numeric_value & 0x0FU];
    out_buffer[write_index] = '\0';
    return out_buffer.data();
}

// Appends an incremental numeric suffix to `base_macro` until the identifier is
// absent from `used_macros`, trying `preferred_suffix` first so single
// collisions preserve `<BASE>_<id>` while secondary collisions advance until
// unique. Inserts and returns the unique identifier.
[[nodiscard]] QString DeduplicateMacroIdentifier(
    const QString& base_macro,
    int preferred_suffix,
    QSet<QString>& used_macros)
{
    QString candidate = base_macro;
    int suffix = preferred_suffix;
    while (used_macros.contains(candidate)) {
        candidate = QStringLiteral("%1_%2").arg(base_macro).arg(suffix);
        ++suffix;
    }
    used_macros.insert(candidate);
    return candidate;
}

// Atomically writes 8-bit (.byte, 16 per line) or 16-bit (.word, 8 per line)
// 6502 assembly data tables via QSaveFile. When `tile_names` is non-null,
// groups rows by `tile_area` and emits `; Tile N: Name` comments before named
// tiles. When `material_palette` is non-null, emits deduplicated `MAT_*`
// constants before the data label. When `trailing_text` is non-empty, appends
// it after the `_COUNT` constant before committing.
template <typename ElementT>
[[nodiscard]] vchar64::Result<qint64> SaveAsmImpl(
    const QString& filename,
    const ElementT* buffer,
    size_t element_count,
    const QString& label,
    const QString& format_tag,
    const QString& null_error_message,
    size_t tile_area = 0U,
    const std::vector<QString>* tile_names = nullptr,
    vchar64::AsmDialect dialect = vchar64::AsmDialect::k64tass,
    const vchar64::MaterialPalette* material_palette = nullptr,
    QStringView trailing_text = { })
{
    static_assert(sizeof(ElementT) == 1U || sizeof(ElementT) == 2U);

    if (buffer == nullptr && element_count > 0U) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            null_error_message);
    }
    if (tile_names != nullptr && tile_area == 0U) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Tile area must be >= 1 for named tile ASM export"));
    }

    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open '%1' for %2 export: %3")
                .arg(filename, format_tag, save_file.errorString()));
    }

    const QString clean_label = StateExport::sanitizeCIdentifier(label);
    const vchar64::AsmDialectSpec& spec = vchar64::GetAsmDialectSpec(dialect);
    constexpr size_t kColumns = (sizeof(ElementT) == 1U) ? 16U : 8U;
    const char* const directive = (sizeof(ElementT) == 1U) ? spec.byteDirective : spec.wordDirective;

    QTextStream out(&save_file);
    out << spec.commentPrefix << "Exported using VChar64 v" << EffectiveAppVersion() << "\n";
    out << spec.commentPrefix << "Total bytes: " << (element_count * sizeof(ElementT)) << "\n";
    if (material_palette != nullptr) {
        QSet<QString> used_macros;
        bool wrote_macro_header = false;
        for (int material_id = 0; material_id < vchar64::MaterialPalette::kMaterialCount; ++material_id) {
            const QString base_macro = material_palette->macroIdentifier(material_id);
            if (base_macro.isEmpty()) {
                continue;
            }
            const QString macro = DeduplicateMacroIdentifier(base_macro, material_id, used_macros);
            if (!wrote_macro_header) {
                out << spec.commentPrefix << "Material IDs\n";
                wrote_macro_header = true;
            }
            out << vchar64::FormatAsmHexConst(dialect, macro, static_cast<uint32_t>(material_id), 2) << "\n";
        }
        if (wrote_macro_header) {
            out << "\n";
        }
    }
    out << vchar64::FormatAsmLabel(dialect, clean_label) << "\n";

    std::array<char, 8> hex_buffer { };
    const size_t block_step = (tile_names != nullptr) ? tile_area : element_count;
    size_t tile_index = 0U;
    for (size_t block_start = 0U; block_start < element_count; block_start += block_step, ++tile_index) {
        const size_t block_end = std::min(block_start + block_step, element_count);
        if (tile_names != nullptr && tile_index < tile_names->size()) {
            const QString safe_name = SanitizeNameForComment(
                (*tile_names)[tile_index],
                State::kMaxTileNameLength,
                false);
            if (!safe_name.isEmpty()) {
                out << spec.commentPrefix << "Tile " << tile_index << ": " << safe_name << "\n";
            }
        }
        for (size_t offset = block_start; offset < block_end;) {
            out << directive;
            size_t col = 0U;
            for (; col < kColumns && offset < block_end; ++col, ++offset) {
                if (col != 0U) {
                    out << ",";
                }
                out << FormatHexLiteral(false, buffer[offset], hex_buffer);
            }
            out << "\t" << spec.commentPrefix << (offset - col) << "\n";
        }
    }
    out << vchar64::FormatAsmDecConst(dialect, clean_label.toUpper() + QStringLiteral("_COUNT"), element_count) << "\n";
    if (!trailing_text.isEmpty()) {
        out << trailing_text;
    }
    return CommitTextSaveFile(save_file, out, filename, format_tag + QStringLiteral(" file"));
}

// Atomically writes a standalone ISO C17 source file (`#include <stdint.h>` +
// one flat `uint8_t` / `uint16_t` array) via QSaveFile. When `tile_names` is
// non-null, groups rows by `tile_area` and emits sanitized C block comments.
// When `material_palette` is non-null, emits deduplicated `#define MAT_*`
// constants before `<LABEL>_COUNT` and the array definition. When
// `trailing_text` is non-empty, appends it after `};` before committing.
template <typename ElementT>
[[nodiscard]] vchar64::Result<qint64> SaveCImpl(
    const QString& filename,
    const ElementT* buffer,
    size_t element_count,
    const QString& label,
    const QString& format_tag,
    const QString& empty_error_message,
    size_t tile_area = 0U,
    const std::vector<QString>* tile_names = nullptr,
    const vchar64::MaterialPalette* material_palette = nullptr,
    QStringView trailing_text = { })
{
    static_assert(sizeof(ElementT) == 1U || sizeof(ElementT) == 2U);

    // Validate BEFORE opening QSaveFile so invalid inputs never touch the filesystem.
    if (buffer == nullptr || element_count == 0U || (tile_names != nullptr && tile_area == 0U)) {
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

    const QString identifier = StateExport::sanitizeCIdentifier(label);
    const QString macro_prefix = identifier.toUpper();
    constexpr size_t kColumns = (sizeof(ElementT) == 1U) ? 16U : 8U;
    constexpr const char* kElementType = (sizeof(ElementT) == 1U) ? "uint8_t" : "uint16_t";

    QTextStream out(&save_file);
    out << "// Exported using VChar64 v" << EffectiveAppVersion() << "\n";
    out << "// Total bytes: " << (element_count * sizeof(ElementT)) << "\n";
    out << "#include <stdint.h>\n\n";
    if (material_palette != nullptr) {
        QSet<QString> used_macros;
        bool wrote_macro_header = false;
        for (int material_id = 0; material_id < vchar64::MaterialPalette::kMaterialCount; ++material_id) {
            const QString base_macro = material_palette->macroIdentifier(material_id);
            if (base_macro.isEmpty()) {
                continue;
            }
            const QString macro = DeduplicateMacroIdentifier(base_macro, material_id, used_macros);
            if (!wrote_macro_header) {
                out << "/* Material IDs */\n";
                wrote_macro_header = true;
            }
            out << "#define " << macro << " " << material_id << "U\n";
        }
        if (wrote_macro_header) {
            out << "\n";
        }
    }
    // Emit flat ISO C17 arrays without GNU/Clang `__attribute__` extensions so
    // 6502 C compilers (cc65, oscar64, vbcc, clang-mos) compile directly.
    out << "#define " << macro_prefix << "_COUNT " << element_count << "\n";
    out << "const " << kElementType << " " << identifier << "[" << element_count << "] = {\n";

    std::array<char, 8> hex_buffer { };
    const size_t block_step = (tile_names != nullptr) ? tile_area : element_count;
    size_t tile_index = 0U;
    for (size_t block_start = 0U; block_start < element_count; block_start += block_step, ++tile_index) {
        const size_t block_end = std::min(block_start + block_step, element_count);
        if (tile_names != nullptr && tile_index < tile_names->size()) {
            const QString safe_name = SanitizeNameForComment(
                (*tile_names)[tile_index],
                State::kMaxTileNameLength,
                true);
            if (!safe_name.isEmpty()) {
                out << "    /* Tile " << tile_index << ": " << safe_name << " */\n";
            }
        }
        for (size_t offset = block_start; offset < block_end;) {
            out << "    ";
            for (size_t col = 0U; col < kColumns && offset < block_end; ++col, ++offset) {
                if (col != 0U) {
                    out << ", ";
                }
                out << FormatHexLiteral(true, buffer[offset], hex_buffer);
            }
            out << ((offset < element_count) ? ",\n" : "\n");
        }
    }
    out << "};\n";
    if (!trailing_text.isEmpty()) {
        out << trailing_text;
    }
    return CommitTextSaveFile(save_file, out, filename, format_tag + QStringLiteral(" file"));
}

// Returns the ASM/C identifier for `map_index`: `base_label` (e.g. "map" or
// "char_colors") for single-map or current-map exports, or zero-padded
// "<base_label>01".."<base_label>255" for multi-map exports.
[[nodiscard]] QString MapExportLabel(int map_index, int map_count, QLatin1String base_label)
{
    if (map_count <= 1 || map_index < 0) {
        return QString(base_label);
    }
    return QStringLiteral("%1%2").arg(base_label).arg(map_index + 1, 2, 10, QLatin1Char('0'));
}

// Dispatches an 8-bit asset section write to the appropriate StateExport writer for `format`.
[[nodiscard]] vchar64::Result<void> WriteSection8(
    State::ExportFormat format,
    const QString& target_filename,
    const uint8_t* data,
    size_t size,
    const QString& label,
    uint16_t load_address,
    vchar64::AsmDialect dialect = vchar64::AsmDialect::k64tass,
    QStringView trailing_text = { })
{
    switch (format) {
    case State::EXPORT_FORMAT_RAW:
        return StateExport::saveRaw(target_filename, data, size).toVoid();
    case State::EXPORT_FORMAT_PRG:
        return StateExport::savePRG(target_filename, data, size, load_address).toVoid();
    case State::EXPORT_FORMAT_ASM:
        return SaveAsmImpl<uint8_t>(
            target_filename,
            data,
            size,
            label,
            QStringLiteral("ASM"),
            QStringLiteral("Null buffer passed to saveAsm"),
            /*tile_area=*/0U,
            /*tile_names=*/nullptr,
            dialect,
            /*material_palette=*/nullptr,
            trailing_text)
            .toVoid();
    case State::EXPORT_FORMAT_C:
        return SaveCImpl<uint8_t>(
            target_filename,
            data,
            size,
            label,
            QStringLiteral("C"),
            QStringLiteral("Cannot export empty C byte array"),
            /*tile_area=*/0U,
            /*tile_names=*/nullptr,
            /*material_palette=*/nullptr,
            trailing_text)
            .toVoid();
    }
    return vchar64::Result<void>::err(
        vchar64::ErrorCode::InvalidExportFormat,
        QStringLiteral("Unknown export format"));
}

// Dispatches a 16-bit asset section write to the appropriate StateExport writer for `format`.
[[nodiscard]] vchar64::Result<void> WriteSection16(
    State::ExportFormat format,
    const QString& target_filename,
    const uint16_t* data,
    size_t count,
    const QString& label,
    uint16_t load_address,
    vchar64::AsmDialect dialect = vchar64::AsmDialect::k64tass,
    QStringView trailing_text = { })
{
    switch (format) {
    case State::EXPORT_FORMAT_RAW:
        return StateExport::saveRaw16(target_filename, data, count).toVoid();
    case State::EXPORT_FORMAT_PRG:
        return StateExport::savePRG16(target_filename, data, count, load_address).toVoid();
    case State::EXPORT_FORMAT_ASM:
        return SaveAsmImpl<uint16_t>(
            target_filename,
            data,
            count,
            label,
            QStringLiteral("ASM16"),
            QStringLiteral("Null buffer passed to saveAsm16"),
            /*tile_area=*/0U,
            /*tile_names=*/nullptr,
            dialect,
            /*material_palette=*/nullptr,
            trailing_text)
            .toVoid();
    case State::EXPORT_FORMAT_C:
        return SaveCImpl<uint16_t>(
            target_filename,
            data,
            count,
            label,
            QStringLiteral("C16"),
            QStringLiteral("Cannot export empty C word array"),
            /*tile_area=*/0U,
            /*tile_names=*/nullptr,
            /*material_palette=*/nullptr,
            trailing_text)
            .toVoid();
    }
    return vchar64::Result<void>::err(
        vchar64::ErrorCode::InvalidExportFormat,
        QStringLiteral("Unknown export format"));
}

// Builds and returns the v6 "MCOL" per-map $D021-$D024 color overrides chunk
// payload.
[[nodiscard]] QByteArray BuildMapColorOverridesChunkPayload(const State& state)
{
    const std::vector<State::MapColorOverride>& overrides = state.mapColorOverrides();
    QByteArray payload;
    payload.reserve(3 + static_cast<qsizetype>(overrides.size()) * 6);
    payload.append(static_cast<char>(1U));
    std::array<uint8_t, 2> count_bytes { };
    qToLittleEndian<quint16>(static_cast<quint16>(overrides.size()), count_bytes.data());
    payload.append(reinterpret_cast<const char*>(count_bytes.data()), 2);
    for (const State::MapColorOverride& color_override : overrides) {
        payload.append(static_cast<char>(color_override.enabled ? 1U : 0U));
        for (int pen = 0; pen < State::PEN_MAX; ++pen) {
            payload.append(static_cast<char>(color_override.penColors[static_cast<size_t>(pen)] & 0x0FU));
        }
    }
    return payload;
}

// Builds and returns the v6 "RCOL" sparse per-room VIC-II color overrides chunk
// payload. Layout: uint8 version=1, uint32 LE count, then count * 10 bytes:
// uint16 LE map_index, uint16 LE room_index, uint8 enabled, uint8 penColors[5].
[[nodiscard]] QByteArray BuildRoomColorOverridesChunkPayload(const State& state)
{
    const std::vector<State::RoomColorMap>& per_map_overrides = state.roomColorOverrides();
    const bool room_grid_enabled = state.roomGrid().enabled;
    uint32_t record_count = 0U;
    for (size_t map_index = 0U; map_index < per_map_overrides.size(); ++map_index) {
        const int room_limit = room_grid_enabled ? state.roomCountForMap(static_cast<int>(map_index)) : -1;
        for (const auto& [room_id, entry] : per_map_overrides[map_index]) {
            if (room_id >= 0 && room_id <= 0xFFFF && entry.enabled
                && (room_limit < 0 || room_id < room_limit)) {
                ++record_count;
            }
        }
    }

    QByteArray payload;
    payload.reserve(5 + static_cast<qsizetype>(record_count) * 10);
    payload.append(static_cast<char>(1U));
    std::array<uint8_t, 4> count_bytes { };
    qToLittleEndian<quint32>(record_count, count_bytes.data());
    payload.append(reinterpret_cast<const char*>(count_bytes.data()), 4);

    for (size_t map_index = 0U; map_index < per_map_overrides.size(); ++map_index) {
        const int room_limit = room_grid_enabled ? state.roomCountForMap(static_cast<int>(map_index)) : -1;
        for (const auto& [room_id, entry] : per_map_overrides[map_index]) {
            if (room_id < 0 || room_id > 0xFFFF || !entry.enabled
                || (room_limit >= 0 && room_id >= room_limit)) {
                continue;
            }
            std::array<uint8_t, 4> index_bytes { };
            qToLittleEndian<quint16>(static_cast<quint16>(map_index), index_bytes.data());
            qToLittleEndian<quint16>(static_cast<quint16>(room_id), index_bytes.data() + 2);
            payload.append(reinterpret_cast<const char*>(index_bytes.data()), 4);
            payload.append(static_cast<char>(1U));
            for (int pen = 0; pen < State::PEN_MAX; ++pen) {
                payload.append(static_cast<char>(entry.penColors[static_cast<size_t>(pen)] & 0x0FU));
            }
        }
    }
    return payload;
}

// Formats a 5-byte-per-room (BG, MC1, MC2, FG, BG3) palette table for a
// room-sliced ASM or C map export file when `map_index` has per-room color
// overrides. Returns an empty string when no table is needed.
[[nodiscard]] QString BuildRoomColorsTableText(
    const State& state,
    State::ExportFormat format,
    const QString& base_label,
    int map_index,
    vchar64::AsmDialect dialect)
{
    if ((format != State::EXPORT_FORMAT_ASM && format != State::EXPORT_FORMAT_C)
        || !state.roomGrid().enabled
        || !state.hasRoomColorOverrides(map_index)) {
        return { };
    }

    const int room_count = state.roomCountForMap(map_index);
    if (room_count <= 0) {
        return { };
    }

    QString text;
    QTextStream out(&text);
    const QString table_label = base_label + QStringLiteral("_room_colors");
    if (format == State::EXPORT_FORMAT_ASM) {
        const vchar64::AsmDialectSpec& spec = vchar64::GetAsmDialectSpec(dialect);
        out << "\n"
            << spec.commentPrefix << "Per-room VIC-II colors: 5 bytes per room (BG, MC1, MC2, FG, BG3)\n";
        out << vchar64::FormatAsmLabel(dialect, table_label) << "\n";
        for (int room_index = 0; room_index < room_count; ++room_index) {
            out << spec.byteDirective;
            for (int pen = 0; pen < State::PEN_MAX; ++pen) {
                if (pen > 0) {
                    out << ", ";
                }
                const uint8_t color = state.effectivePenColorForRoom(pen, room_index, map_index);
                out << "$" << QStringLiteral("%1").arg(color, 2, 16, QLatin1Char('0'));
            }
            out << " " << spec.commentPrefix << "R" << room_index << "\n";
        }
    } else {
        out << "\n/* Per-room VIC-II colors: 5 bytes per room (BG, MC1, MC2, FG, BG3) */\n";
        out << "const unsigned char " << table_label << "[" << (room_count * State::PEN_MAX) << "] = {\n";
        for (int room_index = 0; room_index < room_count; ++room_index) {
            out << "    ";
            for (int pen = 0; pen < State::PEN_MAX; ++pen) {
                const uint8_t color = state.effectivePenColorForRoom(pen, room_index, map_index);
                out << "0x" << QStringLiteral("%1").arg(color, 2, 16, QLatin1Char('0'));
                if (pen + 1 < State::PEN_MAX || room_index + 1 < room_count) {
                    out << ", ";
                }
            }
            out << "/* R" << room_index << " */\n";
        }
        out << "};\n";
    }
    return text;
}

// Inserts `_b<bank_index>` immediately before the file extension of `path`
// (or appends it when `path` has no extension).
[[nodiscard]] QString AppendBankSuffixToPath(const QString& path, int bank_index)
{
    return FileUtils::appendSuffixBeforeExtension(path, QStringLiteral("_b%1").arg(bank_index));
}

// Builds and returns the v6 "BNKS" (version 2) multi-bank Charset/Tileset chunk
// payload carrying all bank display names (0..N-1) plus independent per-bank
// characterMode, foregroundColorMode, tileProperties, and asset buffers for
// banks 1..N-1 (Bank 0's assets live in the primary v6 body and Bank-0 chunks).
// Optional per-bank metadata uses flags bitmask 0x01 (char_colors), 0x10
// (Bitmap-only char_screen_colors), 0x02 (char_materials), 0x04 (tile_tags),
// and 0x08 (tile_names), serialized in wire order 0x01, 0x10, 0x02, 0x04, 0x08.
[[nodiscard]] QByteArray BuildCharsetBanksChunkPayload(const State& state)
{
    const int bank_count = std::clamp(state.bankCount(), 1, State::kMaxCharsetBanks);

    QByteArray payload;
    payload.append(static_cast<char>(2U));
    payload.append(static_cast<char>(static_cast<uint8_t>(bank_count)));

    const auto append_u16 = [&](uint16_t value) {
        std::array<uint8_t, 2> bytes { };
        qToLittleEndian<quint16>(value, bytes.data());
        payload.append(reinterpret_cast<const char*>(bytes.data()), 2);
    };

    for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
        const QByteArray utf8 = state.rawBankName(bank_index).trimmed().left(State::kMaxBankNameLength).toUtf8();
        const qsizetype clamped_len = std::min<qsizetype>(utf8.size(), 256);
        append_u16(static_cast<uint16_t>(clamped_len));
        if (clamped_len > 0) {
            payload.append(utf8.constData(), clamped_len);
        }
    }

    for (int bank_index = 1; bank_index < bank_count; ++bank_index) {
        const State::CharacterMode bank_mode = state.characterModeForBank(bank_index);
        const bool bank_is_bitmap = State::isBitmapMode(bank_mode);
        const State::ForegroundColorMode bank_fg_mode = state.foregroundColorModeForBank(bank_index);
        const State::TileProperties bank_tile_properties = state.tilePropertiesForBank(bank_index);
        const bool bank_is_arbitrary = (bank_tile_properties.layoutMode == State::TILE_LAYOUT_ARBITRARY);
        const int bank_tile_width = std::clamp(bank_tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
        const int bank_tile_height = std::clamp(bank_tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);
        const int bank_interleaved = bank_is_arbitrary
            ? 1
            : std::clamp(bank_tile_properties.interleaved, 1, State::kMaxInterleaved);
        const size_t bank_tile_area = static_cast<size_t>(bank_tile_width)
            * static_cast<size_t>(bank_tile_height);

        payload.append(static_cast<char>(static_cast<uint8_t>(bank_mode)));
        payload.append(static_cast<char>(static_cast<uint8_t>(bank_fg_mode)));
        payload.append(static_cast<char>(static_cast<uint8_t>(bank_tile_width)));
        payload.append(static_cast<char>(static_cast<uint8_t>(bank_tile_height)));
        payload.append(static_cast<char>(static_cast<uint8_t>(bank_interleaved)));
        payload.append(static_cast<char>(static_cast<uint8_t>(bank_tile_properties.layoutMode)));

        const State::CharsetBuffer& charset = state.getCharsetBufferForBank(bank_index);
        const int bank_max_chars = State::maxChars(bank_mode);
        const uint16_t char_count = static_cast<uint16_t>(
            std::clamp(state.activeCharCountForBank(bank_index), 1, bank_max_chars));
        const size_t charset_bytes = static_cast<size_t>(char_count) * 8U;
        append_u16(char_count);
        const size_t copy_charset_bytes = std::min(charset.size(), charset_bytes);
        if (copy_charset_bytes > 0U) {
            payload.append(
                reinterpret_cast<const char*>(charset.data()),
                static_cast<qsizetype>(copy_charset_bytes));
        }
        if (copy_charset_bytes < charset_bytes) {
            payload.append(static_cast<qsizetype>(charset_bytes - copy_charset_bytes), '\0');
        }

        const int bank_max_tiles = State::maxAllowedTiles(bank_mode);
        const int num_tiles = std::clamp(state.maxTilesForBank(bank_index), 1, bank_max_tiles);
        const uint16_t colors_count = bank_is_arbitrary
            ? static_cast<uint16_t>(num_tiles)
            : static_cast<uint16_t>(std::max(State::kLegacyTileColorsCount, num_tiles));
        append_u16(static_cast<uint16_t>(num_tiles));
        append_u16(colors_count);

        const State::TileColorsBuffer& tile_colors = state.getTileColorsForBank(bank_index);
        for (size_t tile_index = 0U; tile_index < static_cast<size_t>(colors_count); ++tile_index) {
            const uint8_t color = (tile_index < tile_colors.size()) ? tile_colors[tile_index] : State::TILE_COLORS_DEFAULT;
            payload.append(static_cast<char>(color & 0x0FU));
        }

        if (bank_is_bitmap) {
            const State::TileScreenColorsBuffer& tile_screen_colors = state.getTileScreenColorsForBank(bank_index);
            for (size_t tile_index = 0U; tile_index < static_cast<size_t>(colors_count); ++tile_index) {
                const uint8_t screen_color = (tile_index < tile_screen_colors.size())
                    ? tile_screen_colors[tile_index]
                    : State::kDefaultScreenColor;
                payload.append(static_cast<char>(screen_color));
            }
        }

        if (bank_is_arbitrary) {
            const uint8_t tile_table_cell_width = (char_count > 256U) ? 2U : 1U;
            payload.append(static_cast<char>(tile_table_cell_width));
            const std::vector<uint16_t>& tile_table = state.getTileTableForBank(bank_index);
            const size_t entries = static_cast<size_t>(num_tiles) * bank_tile_area;
            for (size_t entry_index = 0U; entry_index < entries; ++entry_index) {
                const uint16_t char_index = (entry_index < tile_table.size()) ? tile_table[entry_index] : uint16_t { 0U };
                if (tile_table_cell_width == 2U) {
                    append_u16(char_index);
                } else {
                    payload.append(static_cast<char>(static_cast<uint8_t>(char_index & 0xFFU)));
                }
            }
        }

        const State::CharColorsBuffer& char_colors = state.getCharColorsForBank(bank_index);
        const State::CharScreenColorsBuffer& char_screen_colors = state.getCharScreenColorsForBank(bank_index);
        const std::vector<uint8_t>& char_materials = state.getCharMaterialsForBank(bank_index);
        const std::vector<uint8_t>& tile_tags = state.getTileTagsForBank(bank_index);
        const std::vector<QString>& tile_names = state.getTileNamesForBank(bank_index);

        const size_t char_limit = static_cast<size_t>(char_count);
        const bool has_non_default_char_colors = std::any_of(
            char_colors.begin(),
            char_colors.begin() + static_cast<std::ptrdiff_t>(std::min(char_colors.size(), char_limit)),
            [](uint8_t c) { return (c & 0x0FU) != (State::TILE_COLORS_DEFAULT & 0x0FU); });
        const bool has_char_colors = (bank_fg_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF)
            || has_non_default_char_colors;
        const bool has_non_default_char_screen_colors = bank_is_bitmap
            && std::any_of(
                char_screen_colors.begin(),
                char_screen_colors.begin() + static_cast<std::ptrdiff_t>(std::min(char_screen_colors.size(), char_limit)),
                [](uint8_t c) { return c != State::kDefaultScreenColor; });
        const bool has_char_screen_colors = bank_is_bitmap
            && ((bank_fg_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF)
                || has_non_default_char_screen_colors);
        const bool has_char_materials = std::any_of(
            char_materials.begin(),
            char_materials.end(),
            [](uint8_t m) { return (m & State::kMaxCharMaterial) != 0U; });
        const bool has_tile_tags = std::any_of(
            tile_tags.begin(),
            tile_tags.end(),
            [](uint8_t t) { return t != 0U; });
        const bool has_tile_names = std::any_of(
            tile_names.begin(),
            tile_names.end(),
            [](const QString& s) { return !s.isEmpty(); });

        const uint8_t flags = static_cast<uint8_t>(
            (has_char_colors ? 0x01U : 0U)
            | (has_char_materials ? 0x02U : 0U)
            | (has_tile_tags ? 0x04U : 0U)
            | (has_tile_names ? 0x08U : 0U)
            | (has_char_screen_colors ? 0x10U : 0U));
        payload.append(static_cast<char>(flags));

        if (has_char_colors) {
            append_u16(char_count);
            for (size_t char_index = 0U; char_index < char_limit; ++char_index) {
                const uint8_t char_color = (char_index < char_colors.size())
                    ? char_colors[char_index]
                    : State::TILE_COLORS_DEFAULT;
                payload.append(static_cast<char>(char_color & 0x0FU));
            }
        }
        if (has_char_screen_colors) {
            append_u16(char_count);
            for (size_t char_index = 0U; char_index < char_limit; ++char_index) {
                const uint8_t screen_color = (char_index < char_screen_colors.size())
                    ? char_screen_colors[char_index]
                    : State::kDefaultScreenColor;
                payload.append(static_cast<char>(screen_color));
            }
        }
        if (has_char_materials) {
            const uint16_t char_materials_count = static_cast<uint16_t>(
                std::min(char_materials.size(), char_limit));
            append_u16(char_materials_count);
            for (size_t char_index = 0U; char_index < static_cast<size_t>(char_materials_count); ++char_index) {
                payload.append(static_cast<char>(char_materials[char_index] & State::kMaxCharMaterial));
            }
        }
        if (has_tile_tags) {
            const uint16_t tile_tags_count = static_cast<uint16_t>(
                std::min<size_t>(tile_tags.size(), static_cast<size_t>(num_tiles)));
            append_u16(tile_tags_count);
            for (size_t tile_index = 0U; tile_index < static_cast<size_t>(tile_tags_count); ++tile_index) {
                payload.append(static_cast<char>(tile_tags[tile_index]));
            }
        }
        if (has_tile_names) {
            const uint16_t tile_names_count = static_cast<uint16_t>(
                std::min<size_t>(tile_names.size(), static_cast<size_t>(num_tiles)));
            append_u16(tile_names_count);
            for (size_t tile_index = 0U; tile_index < static_cast<size_t>(tile_names_count); ++tile_index) {
                const QByteArray ascii = State::sanitizeTileName(tile_names[tile_index]).toLatin1();
                append_u16(static_cast<uint16_t>(ascii.size()));
                if (!ascii.isEmpty()) {
                    payload.append(ascii);
                }
            }
        }
    }
    return payload;
}

// Builds and returns the v6 "MSCR" sparse per-map Bitmap Screen RAM color
// chunk payload: uint8 version=1, uint16 LE entry_count, followed by
// entry_count records of (uint16 LE map_index, uint8[map_w * map_h]) in
// strictly increasing map_index order.
[[nodiscard]] QByteArray BuildMapScreenColorsChunkPayload(const State& state)
{
    const int map_count = state.getMapCount();
    const std::vector<State::MapBuffer>& maps = state.maps();
    uint16_t entry_count = 0U;
    size_t total_payload_bytes = 3U;
    for (int map_index = 0; map_index < map_count; ++map_index) {
        if (!state.isBitmapModeForMap(map_index)) {
            continue;
        }
        ++entry_count;
        total_payload_bytes += 2U + maps[static_cast<size_t>(map_index)].size();
    }

    QByteArray payload;
    payload.reserve(static_cast<qsizetype>(total_payload_bytes));
    payload.append(static_cast<char>(1U));
    std::array<uint8_t, 2> count_bytes { };
    qToLittleEndian<quint16>(entry_count, count_bytes.data());
    payload.append(reinterpret_cast<const char*>(count_bytes.data()), 2);

    for (int map_index = 0; map_index < map_count; ++map_index) {
        if (!state.isBitmapModeForMap(map_index)) {
            continue;
        }
        const size_t expected_cells = maps[static_cast<size_t>(map_index)].size();
        const State::ScreenColorMapBuffer* const screen_plane = state.screenColorMapAt(map_index);
        std::array<uint8_t, 2> index_bytes { };
        qToLittleEndian<quint16>(static_cast<quint16>(map_index), index_bytes.data());
        payload.append(reinterpret_cast<const char*>(index_bytes.data()), 2);
        if (screen_plane != nullptr && screen_plane->size() == expected_cells) {
            payload.append(
                reinterpret_cast<const char*>(screen_plane->data()),
                static_cast<qsizetype>(expected_cells));
        } else if (expected_cells > 0U) {
            payload.append(
                static_cast<qsizetype>(expected_cells),
                static_cast<char>(State::kDefaultScreenColor));
        }
    }
    return payload;
}

// Builds and returns the v6 "MBNK" per-map default bank indices chunk payload.
[[nodiscard]] QByteArray BuildMapBanksChunkPayload(const State& state)
{
    const int map_count = state.getMapCount();
    QByteArray payload;
    payload.reserve(3 + map_count);
    payload.append(static_cast<char>(1U));
    std::array<uint8_t, 2> count_bytes { };
    qToLittleEndian<quint16>(static_cast<quint16>(map_count), count_bytes.data());
    payload.append(reinterpret_cast<const char*>(count_bytes.data()), 2);
    for (int i = 0; i < map_count; ++i) {
        payload.append(static_cast<char>(static_cast<uint8_t>(state.mapBankIndex(i))));
    }
    return payload;
}

// Builds and returns the v6 "RBNK" sparse per-room bank overrides chunk payload.
[[nodiscard]] QByteArray BuildRoomBanksChunkPayload(const State& state)
{
    const int map_count = state.getMapCount();
    const bool room_grid_enabled = state.roomGrid().enabled;
    uint32_t record_count = 0U;
    for (int map_index = 0; map_index < map_count; ++map_index) {
        const int room_limit = room_grid_enabled ? state.roomCountForMap(map_index) : -1;
        for (const auto& [room_id, bank_id] : state.roomBankOverridesForMap(map_index)) {
            Q_UNUSED(bank_id)
            if (room_id >= 0 && room_id <= 0xFFFF && (room_limit < 0 || room_id < room_limit)) {
                ++record_count;
            }
        }
    }
    QByteArray payload;
    payload.reserve(5 + static_cast<qsizetype>(record_count) * 5);
    payload.append(static_cast<char>(1U));
    std::array<uint8_t, 4> count_bytes { };
    qToLittleEndian<quint32>(record_count, count_bytes.data());
    payload.append(reinterpret_cast<const char*>(count_bytes.data()), 4);
    for (int map_index = 0; map_index < map_count; ++map_index) {
        const int room_limit = room_grid_enabled ? state.roomCountForMap(map_index) : -1;
        for (const auto& [room_id, bank_id] : state.roomBankOverridesForMap(map_index)) {
            if (room_id < 0 || room_id > 0xFFFF || (room_limit >= 0 && room_id >= room_limit)) {
                continue;
            }
            std::array<uint8_t, 4> index_bytes { };
            qToLittleEndian<quint16>(static_cast<quint16>(map_index), index_bytes.data());
            qToLittleEndian<quint16>(static_cast<quint16>(room_id), index_bytes.data() + 2);
            payload.append(reinterpret_cast<const char*>(index_bytes.data()), 4);
            payload.append(static_cast<char>(static_cast<uint8_t>(bank_id)));
        }
    }
    return payload;
}

// Formats a 1-byte-per-room bank index table (`<label>_room_banks`) for a
// room-sliced ASM or C map export file when `map_index` has room bank overrides
// or the project uses multiple banks. Returns an empty string when not needed.
[[nodiscard]] QString BuildRoomBanksTableText(
    const State& state,
    State::ExportFormat format,
    const QString& base_label,
    int map_index,
    vchar64::AsmDialect dialect)
{
    if ((format != State::EXPORT_FORMAT_ASM && format != State::EXPORT_FORMAT_C)
        || !state.roomGrid().enabled
        || (!state.hasRoomBankOverrides(map_index) && state.bankCount() <= 1)) {
        return { };
    }
    const int room_count = state.roomCountForMap(map_index);
    if (room_count <= 0) {
        return { };
    }
    QString text;
    QTextStream out(&text);
    const QString table_label = base_label + QStringLiteral("_room_banks");
    if (format == State::EXPORT_FORMAT_ASM) {
        const vchar64::AsmDialectSpec& spec = vchar64::GetAsmDialectSpec(dialect);
        out << "\n"
            << spec.commentPrefix << "Per-room Charset/Tileset bank indices: 1 byte per room\n";
        out << vchar64::FormatAsmLabel(dialect, table_label) << "\n";
        for (int room_index = 0; room_index < room_count; ++room_index) {
            const int bank = state.effectiveBankForRoom(room_index, map_index);
            const QString safe_bank_name = SanitizeNameForComment(
                state.bankName(bank),
                State::kMaxBankNameLength,
                false);
            out << spec.byteDirective << "$"
                << QStringLiteral("%1").arg(bank, 2, 16, QLatin1Char('0'))
                << " " << spec.commentPrefix << "R" << room_index << " (" << safe_bank_name << ")\n";
        }
    } else {
        out << "\n/* Per-room Charset/Tileset bank indices: 1 byte per room */\n";
        out << "const unsigned char " << table_label << "[" << room_count << "] = {\n";
        for (int room_index = 0; room_index < room_count; ++room_index) {
            const int bank = state.effectiveBankForRoom(room_index, map_index);
            const QString safe_bank_name = SanitizeNameForComment(
                state.bankName(bank),
                State::kMaxBankNameLength,
                true);
            out << "    0x" << QStringLiteral("%1").arg(bank, 2, 16, QLatin1Char('0'))
                << ((room_index + 1 < room_count) ? "," : "")
                << " /* R" << room_index << " (" << safe_bank_name << ") */\n";
        }
        out << "};\n";
    }
    return text;
}

// Builds and returns the v6 "ROOM" Room Grid configuration chunk payload.
[[nodiscard]] QByteArray BuildRoomGridChunkPayload(const State& state)
{
    const State::RoomGridConfig& config = state.roomGrid();
    QByteArray payload(7, '\0');
    uchar* const destination = reinterpret_cast<uchar*>(payload.data());
    destination[0] = 1U;
    destination[1] = config.enabled ? 1U : 0U;
    qToLittleEndian<quint16>(static_cast<quint16>(std::clamp(config.roomSize.width(), 1, State::kMaxMapDim)), destination + 2);
    qToLittleEndian<quint16>(static_cast<quint16>(std::clamp(config.roomSize.height(), 1, State::kMaxMapDim)), destination + 4);
    destination[6] = config.showRoomIndices ? 1U : 0U;
    return payload;
}

// Builds and returns the v6 "XOPT" extended export options chunk payload.
[[nodiscard]] QByteArray BuildExtendedExportOptionsChunkPayload(
    const State::ExportProperties& export_properties)
{
    QByteArray payload(9, '\0');
    uchar* const destination = reinterpret_cast<uchar*>(payload.data());
    destination[0] = 1U;
    qToLittleEndian<quint16>(export_properties.features, destination + 1);
    qToLittleEndian<quint16>(export_properties.entitiesAddress, destination + 3);
    destination[5] = static_cast<uint8_t>(export_properties.asmDialect);
    destination[6] = static_cast<uint8_t>(export_properties.mapExportOrder);
    destination[7] = static_cast<uint8_t>(
        (export_properties.rleCompressMap ? 0x01U : 0U)
        | (export_properties.bundleSingleFile ? 0x02U : 0U));
    destination[8] = static_cast<uint8_t>(export_properties.entitySortOrder);
    return payload;
}

// Packs a map's entity layer and trigger zones into compact binary bytes for
// RAW/PRG export and returns the serialized buffer:
//   entities: `[x_lo, (x_hi if wide), y_lo, (y_hi if wide), typeId, p0..pN]...`
//             + `0xFF, 0xFF` (if wide) or `0xFF` (if narrow)
//   zones:    `[x_lo, (x_hi if wide), y_lo, (y_hi if wide), w_lo, (w_hi if wide),
//              h_lo, (h_hi if wide), tag]...`
//             + `0xFF, 0xFF` (if wide) or `0xFF` (if narrow).
[[nodiscard]] std::vector<uint8_t> SerializeEntitiesBinary(
    const vchar64::MapEntityLayer& layer,
    const std::vector<vchar64::EntityType>& types,
    const QSize& map_size,
    const QSize& room_size,
    vchar64::EntitySortOrder sort_order)
{
    const std::vector<vchar64::MapEntity> sorted = vchar64::SortEntitiesForExport(
        layer.entities, sort_order, map_size, room_size);
    const bool wide_coords = (map_size.width() > 255 || map_size.height() > 255);

    const auto find_param_count = [&types](uint8_t type_id) -> int {
        for (const vchar64::EntityType& entity_type : types) {
            if (entity_type.typeId == type_id) {
                return std::clamp(static_cast<int>(entity_type.paramCount), 0, vchar64::EntityType::kMaxParams);
            }
        }
        return 2;
    };

    std::vector<uint8_t> bytes;
    bytes.reserve(sorted.size() * 9U + layer.zones.size() * 9U + 4U);
    for (const vchar64::MapEntity& entity : sorted) {
        if (wide_coords) {
            bytes.push_back(static_cast<uint8_t>(entity.x & 0xFFU));
            bytes.push_back(static_cast<uint8_t>((entity.x >> 8U) & 0xFFU));
            bytes.push_back(static_cast<uint8_t>(entity.y & 0xFFU));
            bytes.push_back(static_cast<uint8_t>((entity.y >> 8U) & 0xFFU));
        } else {
            bytes.push_back(static_cast<uint8_t>(entity.x & 0xFFU));
            bytes.push_back(static_cast<uint8_t>(entity.y & 0xFFU));
        }
        bytes.push_back(entity.typeId);
        const int param_count = find_param_count(entity.typeId);
        for (int param_index = 0; param_index < param_count; ++param_index) {
            bytes.push_back(entity.params[static_cast<size_t>(param_index)]);
        }
    }
    bytes.push_back(0xFFU);
    if (wide_coords) {
        bytes.push_back(0xFFU);
    }

    for (const vchar64::MapTriggerZone& zone : layer.zones) {
        if (wide_coords) {
            bytes.push_back(static_cast<uint8_t>(zone.x & 0xFFU));
            bytes.push_back(static_cast<uint8_t>((zone.x >> 8U) & 0xFFU));
            bytes.push_back(static_cast<uint8_t>(zone.y & 0xFFU));
            bytes.push_back(static_cast<uint8_t>((zone.y >> 8U) & 0xFFU));
            bytes.push_back(static_cast<uint8_t>(zone.width & 0xFFU));
            bytes.push_back(static_cast<uint8_t>((zone.width >> 8U) & 0xFFU));
            bytes.push_back(static_cast<uint8_t>(zone.height & 0xFFU));
            bytes.push_back(static_cast<uint8_t>((zone.height >> 8U) & 0xFFU));
        } else {
            bytes.push_back(static_cast<uint8_t>(zone.x & 0xFFU));
            bytes.push_back(static_cast<uint8_t>(zone.y & 0xFFU));
            bytes.push_back(static_cast<uint8_t>(zone.width & 0xFFU));
            bytes.push_back(static_cast<uint8_t>(zone.height & 0xFFU));
        }
        bytes.push_back(zone.tag);
    }
    bytes.push_back(0xFFU);
    if (wide_coords) {
        bytes.push_back(0xFFU);
    }
    return bytes;
}

// Atomically writes a map's entity and trigger zone tables as 6502 assembly
// using `dialect`. When `emit_type_constants` is false (subsequent maps in a
// single-file bundle), omits `ENT_*` constant definitions while keeping exact
// symbol references consistent with the first map.
[[nodiscard]] vchar64::Result<qint64> SaveEntitiesAsmImpl(
    const QString& filename,
    const vchar64::MapEntityLayer& layer,
    const std::vector<vchar64::EntityType>& types,
    const QSize& map_size,
    const QSize& room_size,
    vchar64::EntitySortOrder sort_order,
    const QString& label,
    vchar64::AsmDialect dialect,
    bool emit_type_constants)
{
    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open ASM entities file '%1' for writing: %2")
                .arg(filename, save_file.errorString()));
    }

    const QString clean_label = StateExport::sanitizeCIdentifier(label);
    const vchar64::AsmDialectSpec& spec = vchar64::GetAsmDialectSpec(dialect);
    const std::vector<vchar64::MapEntity> sorted = vchar64::SortEntitiesForExport(
        layer.entities, sort_order, map_size, room_size);
    const bool wide_coords = (map_size.width() > 255 || map_size.height() > 255);

    QTextStream out(&save_file);
    out << spec.commentPrefix << "Exported using VChar64 v" << EffectiveAppVersion() << "\n";
    out << spec.commentPrefix << "Entities: " << sorted.size()
        << ", Trigger Zones: " << layer.zones.size() << "\n";

    QSet<QString> used_macros;
    std::vector<std::pair<uint8_t, QString>> type_macros;
    if (!types.empty()) {
        if (emit_type_constants) {
            out << spec.commentPrefix << "Entity Type IDs\n";
        }
        for (const vchar64::EntityType& entity_type : types) {
            const QString macro = DeduplicateMacroIdentifier(
                entity_type.macroIdentifier(),
                static_cast<int>(entity_type.typeId),
                used_macros);
            type_macros.emplace_back(entity_type.typeId, macro);
            if (emit_type_constants) {
                out << vchar64::FormatAsmHexConst(dialect, macro, entity_type.typeId, 2) << "\n";
            }
        }
        if (emit_type_constants) {
            out << "\n";
        }
    }

    const auto macro_for_type = [&type_macros](uint8_t type_id) -> QString {
        for (const auto& [id, macro] : type_macros) {
            if (id == type_id) {
                return macro;
            }
        }
        return QStringLiteral("$%1").arg(QString::number(type_id, 16).rightJustified(2, QLatin1Char('0')));
    };
    const auto param_count_for_type = [&types](uint8_t type_id) -> int {
        for (const vchar64::EntityType& entity_type : types) {
            if (entity_type.typeId == type_id) {
                return std::clamp(static_cast<int>(entity_type.paramCount), 0, vchar64::EntityType::kMaxParams);
            }
        }
        return 2;
    };

    out << vchar64::FormatAsmLabel(dialect, clean_label) << "\n";
    for (const vchar64::MapEntity& entity : sorted) {
        if (wide_coords) {
            out << spec.wordDirective
                << "$" << QString::number(entity.x, 16).rightJustified(4, QLatin1Char('0'))
                << ", $" << QString::number(entity.y, 16).rightJustified(4, QLatin1Char('0')) << "\n";
            out << spec.byteDirective << macro_for_type(entity.typeId);
        } else {
            out << spec.byteDirective
                << "$" << QString::number(entity.x & 0xFFU, 16).rightJustified(2, QLatin1Char('0'))
                << ", $" << QString::number(entity.y & 0xFFU, 16).rightJustified(2, QLatin1Char('0'))
                << ", " << macro_for_type(entity.typeId);
        }
        const int param_count = param_count_for_type(entity.typeId);
        for (int param_index = 0; param_index < param_count; ++param_index) {
            out << ", $"
                << QString::number(entity.params[static_cast<size_t>(param_index)], 16)
                       .rightJustified(2, QLatin1Char('0'));
        }
        out << "\n";
    }
    if (wide_coords) {
        out << spec.wordDirective << "$ffff\t" << spec.commentPrefix << "end sentinel\n";
    } else {
        out << spec.byteDirective << "$ff\t" << spec.commentPrefix << "end sentinel\n";
    }
    out << vchar64::FormatAsmDecConst(dialect, clean_label.toUpper() + QStringLiteral("_COUNT"), sorted.size()) << "\n";

    if (!layer.zones.empty()) {
        out << "\n"
            << vchar64::FormatAsmLabel(dialect, clean_label + QStringLiteral("_zones")) << "\n";
        for (const vchar64::MapTriggerZone& zone : layer.zones) {
            if (wide_coords) {
                out << spec.wordDirective
                    << "$" << QString::number(zone.x, 16).rightJustified(4, QLatin1Char('0'))
                    << ", $" << QString::number(zone.y, 16).rightJustified(4, QLatin1Char('0'))
                    << ", $" << QString::number(zone.width, 16).rightJustified(4, QLatin1Char('0'))
                    << ", $" << QString::number(zone.height, 16).rightJustified(4, QLatin1Char('0')) << "\n";
                out << spec.byteDirective
                    << "$" << QString::number(zone.tag, 16).rightJustified(2, QLatin1Char('0'));
            } else {
                out << spec.byteDirective
                    << "$" << QString::number(zone.x & 0xFFU, 16).rightJustified(2, QLatin1Char('0'))
                    << ", $" << QString::number(zone.y & 0xFFU, 16).rightJustified(2, QLatin1Char('0'))
                    << ", $" << QString::number(zone.width & 0xFFU, 16).rightJustified(2, QLatin1Char('0'))
                    << ", $" << QString::number(zone.height & 0xFFU, 16).rightJustified(2, QLatin1Char('0'))
                    << ", $" << QString::number(zone.tag, 16).rightJustified(2, QLatin1Char('0'));
            }
            if (!zone.name.isEmpty()) {
                out << "\t" << spec.commentPrefix
                    << SanitizeNameForComment(zone.name, State::kMaxTileNameLength, false);
            }
            out << "\n";
        }
        if (wide_coords) {
            out << spec.wordDirective << "$ffff\t" << spec.commentPrefix << "end sentinel\n";
        } else {
            out << spec.byteDirective << "$ff\t" << spec.commentPrefix << "end sentinel\n";
        }
        out << vchar64::FormatAsmDecConst(
            dialect, clean_label.toUpper() + QStringLiteral("_ZONES_COUNT"), layer.zones.size())
            << "\n";
    }

    return CommitTextSaveFile(save_file, out, filename, QStringLiteral("ASM entities"));
}

// Atomically writes a map's entity and trigger zone tables as strict ISO C17.
// When `emit_type_constants` is false (subsequent maps in a single-file bundle),
// omits `#define ENT_*` directives while keeping symbol references consistent.
[[nodiscard]] vchar64::Result<qint64> SaveEntitiesCImpl(
    const QString& filename,
    const vchar64::MapEntityLayer& layer,
    const std::vector<vchar64::EntityType>& types,
    const QSize& map_size,
    const QSize& room_size,
    vchar64::EntitySortOrder sort_order,
    const QString& label,
    bool emit_type_constants)
{
    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open C entities file '%1' for writing: %2")
                .arg(filename, save_file.errorString()));
    }

    const QString clean_label = StateExport::sanitizeCIdentifier(label);
    const std::vector<vchar64::MapEntity> sorted = vchar64::SortEntitiesForExport(
        layer.entities, sort_order, map_size, room_size);

    QTextStream out(&save_file);
    out << "/* Exported using VChar64 v" << EffectiveAppVersion() << " */\n";
    out << "#include <stdint.h>\n\n";

    QSet<QString> used_macros;
    std::vector<std::pair<uint8_t, QString>> type_macros;
    for (const vchar64::EntityType& entity_type : types) {
        const QString macro = DeduplicateMacroIdentifier(
            entity_type.macroIdentifier(),
            static_cast<int>(entity_type.typeId),
            used_macros);
        type_macros.emplace_back(entity_type.typeId, macro);
        if (emit_type_constants) {
            out << "#define " << macro << " " << static_cast<unsigned int>(entity_type.typeId) << "U\n";
        }
    }
    if (emit_type_constants && !type_macros.empty()) {
        out << "\n";
    }

    const auto macro_for_type = [&type_macros](uint8_t type_id) -> QString {
        for (const auto& [id, macro] : type_macros) {
            if (id == type_id) {
                return macro;
            }
        }
        return QStringLiteral("%1U").arg(static_cast<unsigned int>(type_id));
    };

    out << "#define " << clean_label.toUpper() << "_COUNT " << sorted.size() << "U\n";
    if (!sorted.empty()) {
        out << "typedef struct {\n"
            << "    uint16_t x;\n"
            << "    uint16_t y;\n"
            << "    uint8_t type;\n"
            << "    uint8_t params[4];\n"
            << "} " << clean_label << "_entry_t;\n\n";
        out << "const " << clean_label << "_entry_t " << clean_label << "[" << sorted.size() << "] = {\n";
        for (size_t entity_index = 0U; entity_index < sorted.size(); ++entity_index) {
            const vchar64::MapEntity& entity = sorted[entity_index];
            out << "    { " << entity.x << "U, " << entity.y << "U, " << macro_for_type(entity.typeId)
                << ", { " << static_cast<unsigned int>(entity.params[0]) << "U, "
                << static_cast<unsigned int>(entity.params[1]) << "U, "
                << static_cast<unsigned int>(entity.params[2]) << "U, "
                << static_cast<unsigned int>(entity.params[3]) << "U } }";
            if (entity_index + 1U < sorted.size()) {
                out << ",";
            }
            out << "\n";
        }
        out << "};\n";
    } else {
        out << "/* No entities placed on this map. */\n";
    }

    if (!layer.zones.empty()) {
        out << "\n#define " << clean_label.toUpper() << "_ZONES_COUNT " << layer.zones.size() << "U\n";
        out << "typedef struct {\n"
            << "    uint16_t x;\n"
            << "    uint16_t y;\n"
            << "    uint16_t w;\n"
            << "    uint16_t h;\n"
            << "    uint8_t tag;\n"
            << "} " << clean_label << "_zone_t;\n\n";
        out << "const " << clean_label << "_zone_t " << clean_label << "_zones[" << layer.zones.size() << "] = {\n";
        for (size_t zone_index = 0U; zone_index < layer.zones.size(); ++zone_index) {
            const vchar64::MapTriggerZone& zone = layer.zones[zone_index];
            out << "    { " << zone.x << "U, " << zone.y << "U, " << zone.width << "U, " << zone.height << "U, "
                << static_cast<unsigned int>(zone.tag) << "U }";
            if (zone_index + 1U < layer.zones.size()) {
                out << ",";
            }
            out << "\n";
        }
        out << "};\n";
    }

    return CommitTextSaveFile(save_file, out, filename, QStringLiteral("C entities"));
}

// Exports one map plane (`uint8_t` or `uint16_t` cells) to `target_filename`
// applying map cell ordering (`kRowMajor` / `kColumnMajor` / `kRoomSliced`) and
// optional RLE compression. For ASM/C exports, streams `trailing_text` (such as
// room color and room bank tables) into the same atomic `QSaveFile`.
template <typename BufferT>
[[nodiscard]] vchar64::Result<void> ExportSingleMapPlane(
    State::ExportFormat format,
    const QString& target_filename,
    const BufferT& plane,
    const QSize& plane_size,
    const QSize& room_size,
    const State::ExportProperties& properties,
    const QString& label,
    uint16_t load_address,
    bool use_16bit,
    QStringView trailing_text = { })
{
    const BufferT ordered = vchar64::ReorderMapCells(
        plane,
        plane_size,
        properties.mapExportOrder,
        room_size);
    if constexpr (std::is_same_v<typename BufferT::value_type, uint16_t>) {
        if (use_16bit) {
            if (properties.rleCompressMap) {
                std::vector<uint8_t> little_endian_bytes(ordered.size() * 2U, 0U);
                for (size_t i = 0U; i < ordered.size(); ++i) {
                    qToLittleEndian<quint16>(ordered[i], little_endian_bytes.data() + i * 2U);
                }
                const std::vector<uint8_t> compressed = vchar64::EncodeRle(little_endian_bytes);
                return WriteSection8(
                    format,
                    target_filename,
                    compressed.data(),
                    compressed.size(),
                    label,
                    load_address,
                    properties.asmDialect,
                    trailing_text);
            }
            return WriteSection16(
                format,
                target_filename,
                ordered.data(),
                ordered.size(),
                label,
                load_address,
                properties.asmDialect,
                trailing_text);
        }
        std::vector<uint8_t> narrow_bytes(ordered.size(), 0U);
        for (size_t i = 0U; i < ordered.size(); ++i) {
            narrow_bytes[i] = static_cast<uint8_t>(ordered[i] & 0xFFU);
        }
        if (properties.rleCompressMap) {
            const std::vector<uint8_t> compressed = vchar64::EncodeRle(narrow_bytes);
            return WriteSection8(
                format,
                target_filename,
                compressed.data(),
                compressed.size(),
                label,
                load_address,
                properties.asmDialect,
                trailing_text);
        }
        return WriteSection8(
            format,
            target_filename,
            narrow_bytes.data(),
            narrow_bytes.size(),
            label,
            load_address,
            properties.asmDialect,
            trailing_text);
    } else {
        if (properties.rleCompressMap) {
            const std::vector<uint8_t> compressed = vchar64::EncodeRle(ordered);
            return WriteSection8(
                format,
                target_filename,
                compressed.data(),
                compressed.size(),
                label,
                load_address,
                properties.asmDialect,
                trailing_text);
        }
        return WriteSection8(
            format,
            target_filename,
            ordered.data(),
            ordered.size(),
            label,
            load_address,
            properties.asmDialect,
            trailing_text);
    }
}

// Exports either the active plane or every plane in `planes` for `format`, applying
// map cell ordering (`kRowMajor` / `kColumnMajor` / `kRoomSliced`) and optional RLE.
template <typename BufferT>
[[nodiscard]] vchar64::Result<void> ExportMapBuffers(
    const State& state,
    State::ExportFormat format,
    const QString& filename,
    const State::ExportProperties& properties,
    State::ExportFeature suffix,
    QLatin1String base_label,
    uint16_t load_address,
    bool use_16bit,
    const std::vector<BufferT>& planes,
    const BufferT& active_plane)
{
    const QSize room_size = state.roomGrid().roomSize;
    const int map_count = static_cast<int>(planes.size());
    const bool current_only = (map_count <= 1)
        || ((properties.features & State::EXPORT_FEATURE_CURRENT_MAP_ONLY) != 0U);
    const bool emit_room_metadata = (suffix == State::EXPORT_FEATURE_MAP)
        && (properties.mapExportOrder == vchar64::MapExportOrder::kRoomSliced);
    if (current_only) {
        const QString target_file = State::filenameFixSuffix(filename, suffix);
        const QString label = QString(base_label);
        const QString room_metadata_tables = emit_room_metadata
            ? (BuildRoomColorsTableText(state, format, label, state.getMapIndex(), properties.asmDialect)
                  + BuildRoomBanksTableText(state, format, label, state.getMapIndex(), properties.asmDialect))
            : QString();
        return ExportSingleMapPlane(
            format,
            target_file,
            active_plane,
            state.getMapSize(),
            room_size,
            properties,
            label,
            load_address,
            use_16bit,
            room_metadata_tables);
    }

    for (int map_index = 0; map_index < map_count; ++map_index) {
        const BufferT& plane = planes[static_cast<size_t>(map_index)];
        const QString target_file = State::mapFilenameFixSuffix(filename, map_index, map_count, suffix);
        const QString label = MapExportLabel(map_index, map_count, base_label);
        const QString room_metadata_tables = emit_room_metadata
            ? (BuildRoomColorsTableText(state, format, label, map_index, properties.asmDialect)
                  + BuildRoomBanksTableText(state, format, label, map_index, properties.asmDialect))
            : QString();
        const vchar64::Result<void> status = ExportSingleMapPlane(
            format,
            target_file,
            plane,
            state.getMapSize(map_index),
            room_size,
            properties,
            label,
            load_address,
            use_16bit,
            room_metadata_tables);
        if (!status.isOk()) {
            return status;
        }
    }
    return vchar64::Result<void>::ok();
}

// Writes all enabled asset sections as individual files derived from `filename`.
// When `persist_state_properties` is false (staging for a single-file bundle),
// leaves `state`'s saved export settings and undo stack untouched. When
// `bundling_active` is true, emits `ENT_*` constants only for the first
// exported entity map so merged multi-map bundles never redefine constants.
[[nodiscard]] vchar64::Result<void> ExportProjectAssetsUnbundled(
    State& state,
    const QString& filename,
    const State::ExportProperties& properties,
    State::ExportFormat format,
    bool persist_state_properties,
    bool bundling_active)
{
    const int bank_count = state.bankCount();
    const bool multi_bank = (bank_count > 1);

    if ((properties.features & State::EXPORT_FEATURE_CHARSET) != 0U) {
        const QString base_charset_path = State::filenameFixSuffix(filename, State::EXPORT_FEATURE_CHARSET);
        for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
            const QString target_path = multi_bank
                ? AppendBankSuffixToPath(base_charset_path, bank_index)
                : base_charset_path;
            const QString label = multi_bank
                ? QStringLiteral("charset_b%1").arg(bank_index)
                : QStringLiteral("charset");
            const State::CharsetBuffer& bank_charset = state.getCharsetBufferForBank(bank_index);
            const size_t bytes_to_write = std::min(
                state.exportCharsetByteCountForBank(bank_index, properties),
                bank_charset.size());
            const vchar64::Result<void> status = WriteSection8(
                format,
                target_path,
                bank_charset.data(),
                bytes_to_write,
                label,
                properties.addresses[0],
                properties.asmDialect);
            if (!status.isOk()) {
                return status;
            }
        }
    }

    if ((properties.features & State::EXPORT_FEATURE_MAP) != 0U) {
        const int max_tiles_across_banks = state.maxTilesAcrossBanks();
        const bool use_16bit_map = (properties.mapWidth == State::MapExportWidth::k16Bit)
            || (properties.mapWidth == State::MapExportWidth::kAuto && max_tiles_across_banks > 256);
        const vchar64::Result<void> status = ExportMapBuffers(
            state,
            format,
            filename,
            properties,
            State::EXPORT_FEATURE_MAP,
            QLatin1String("map"),
            properties.addresses[1],
            use_16bit_map,
            state.maps(),
            state.map());
        if (!status.isOk()) {
            return status;
        }
        if (multi_bank && (format == State::EXPORT_FORMAT_ASM || format == State::EXPORT_FORMAT_C)) {
            const QString base_map_path = State::filenameFixSuffix(filename, State::EXPORT_FEATURE_MAP);
            if (state.hasNonDefaultMapBanks()) {
                std::vector<uint8_t> map_banks;
                map_banks.reserve(static_cast<size_t>(state.getMapCount()));
                for (int i = 0; i < state.getMapCount(); ++i) {
                    map_banks.push_back(static_cast<uint8_t>(state.mapBankIndex(i)));
                }
                const QString map_banks_file = FileUtils::appendSuffixBeforeExtension(
                    base_map_path,
                    QStringLiteral("_banks"));
                const vchar64::Result<void> map_banks_status = WriteSection8(
                    format,
                    map_banks_file,
                    map_banks.data(),
                    map_banks.size(),
                    QStringLiteral("map_banks"),
                    properties.addresses[1],
                    properties.asmDialect);
                if (!map_banks_status.isOk()) {
                    return map_banks_status;
                }
            }
            if (state.hasHeterogeneousBankModes()) {
                std::vector<uint8_t> bank_modes;
                bank_modes.reserve(static_cast<size_t>(bank_count));
                for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
                    bank_modes.push_back(static_cast<uint8_t>(state.characterModeForBank(bank_index)));
                }
                const QString bank_modes_file = FileUtils::appendSuffixBeforeExtension(
                    base_map_path,
                    QStringLiteral("_bank_modes"));
                const vchar64::Result<void> bank_modes_status = WriteSection8(
                    format,
                    bank_modes_file,
                    bank_modes.data(),
                    bank_modes.size(),
                    QStringLiteral("bank_modes"),
                    properties.addresses[1],
                    properties.asmDialect);
                if (!bank_modes_status.isOk()) {
                    return bank_modes_status;
                }
            }
        }
    }

    if ((properties.features & State::EXPORT_FEATURE_COLORS) != 0U) {
        const QString base_colors_path = State::filenameFixSuffix(filename, State::EXPORT_FEATURE_COLORS);
        for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
            const QString target_path = multi_bank
                ? AppendBankSuffixToPath(base_colors_path, bank_index)
                : base_colors_path;
            const QString label = multi_bank
                ? QStringLiteral("colors_b%1").arg(bank_index)
                : QStringLiteral("colors");
            vchar64::Result<void> status = vchar64::Result<void>::ok();
            if (state.foregroundColorModeForBank(bank_index) == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
                const size_t char_color_count = static_cast<size_t>(state.activeCharCountForBank(bank_index));
                const State::CharColorsBuffer& char_colors = state.getCharColorsForBank(bank_index);
                std::vector<uint8_t> char_color_bytes(char_color_count, State::TILE_COLORS_DEFAULT);
                const size_t copy_count = std::min(char_color_count, char_colors.size());
                for (size_t i = 0U; i < copy_count; ++i) {
                    char_color_bytes[i] = static_cast<uint8_t>(char_colors[i] & 0x0FU);
                }
                status = WriteSection8(
                    format,
                    target_path,
                    char_color_bytes.data(),
                    char_color_bytes.size(),
                    label,
                    properties.addresses[2],
                    properties.asmDialect);
            } else {
                const State::TileColorsBuffer& tile_colors = state.getTileColorsForBank(bank_index);
                const size_t tile_color_count = state.exportTileColorsByteCountForBank(bank_index);
                std::vector<uint8_t> tile_color_bytes(tile_color_count, State::TILE_COLORS_DEFAULT);
                const size_t copy_count = std::min(tile_color_count, tile_colors.size());
                std::copy_n(tile_colors.begin(), copy_count, tile_color_bytes.begin());
                status = WriteSection8(
                    format,
                    target_path,
                    tile_color_bytes.data(),
                    tile_color_bytes.size(),
                    label,
                    properties.addresses[2],
                    properties.asmDialect);
            }
            if (!status.isOk()) {
                return status;
            }
        }
    }

    if ((properties.features & State::EXPORT_FEATURE_CHAR_COLORS) != 0U) {
        const vchar64::Result<void> status = ExportMapBuffers(
            state,
            format,
            filename,
            properties,
            State::EXPORT_FEATURE_CHAR_COLORS,
            QLatin1String("char_colors"),
            properties.addresses[2],
            false,
            state.colorMaps(),
            state.colorMap());
        if (!status.isOk()) {
            return status;
        }
    }

    if ((properties.features & State::EXPORT_FEATURE_TILES) != 0U) {
        const QString base_tiles_path = State::filenameFixSuffix(filename, State::EXPORT_FEATURE_TILES);

        for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
            const int active_chars = state.activeCharCountForBank(bank_index);
            const bool use_16bit_tiles = (active_chars > 256);
            const State::TileProperties tile_properties = state.tilePropertiesForBank(bank_index);
            const int tile_width = std::max(1, tile_properties.size.width());
            const int tile_height = std::max(1, tile_properties.size.height());
            const size_t tile_area = static_cast<size_t>(tile_width) * static_cast<size_t>(tile_height);
            std::vector<uint16_t> tiles_words;
            if (state.isArbitraryTileLayoutForBank(bank_index)) {
                tiles_words = state.getTileTableForBank(bank_index);
            } else {
                const int num_tiles = std::max(1, state.maxTilesForBank(bank_index));
                tiles_words.resize(static_cast<size_t>(num_tiles) * tile_area, uint16_t { 0U });
                size_t destination_index = 0U;
                for (int tile_index = 0; tile_index < num_tiles; ++tile_index) {
                    for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                        for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                            const int char_index = state.getTileCharIndexForBank(bank_index, tile_index, sub_x, sub_y);
                            tiles_words[destination_index++] = (char_index >= 0 && char_index < active_chars)
                                ? static_cast<uint16_t>(char_index)
                                : uint16_t { 0U };
                        }
                    }
                }
            }

            const QString tiles_filename = multi_bank
                ? AppendBankSuffixToPath(base_tiles_path, bank_index)
                : base_tiles_path;
            const QString tiles_label = multi_bank
                ? QStringLiteral("tiles_b%1").arg(bank_index)
                : QStringLiteral("tiles");
            const std::vector<QString>& bank_tile_names = state.getTileNamesForBank(bank_index);
            const bool has_bank_tile_names = std::any_of(
                bank_tile_names.begin(),
                bank_tile_names.end(),
                [](const QString& s) { return !s.isEmpty(); });
            const bool emit_named_comments = has_bank_tile_names
                && (format == State::EXPORT_FORMAT_ASM || format == State::EXPORT_FORMAT_C);

            vchar64::Result<void> status = vchar64::Result<void>::ok();
            if (use_16bit_tiles) {
                if (emit_named_comments && format == State::EXPORT_FORMAT_ASM) {
                    status = StateExport::saveTilesAsm16(
                        tiles_filename,
                        tiles_words.data(),
                        tiles_words.size(),
                        tile_area,
                        bank_tile_names,
                        tiles_label,
                        properties.asmDialect)
                                 .toVoid();
                } else if (emit_named_comments && format == State::EXPORT_FORMAT_C) {
                    status = StateExport::saveTilesC16(
                        tiles_filename,
                        tiles_words.data(),
                        tiles_words.size(),
                        tile_area,
                        bank_tile_names,
                        tiles_label)
                                 .toVoid();
                } else {
                    status = WriteSection16(
                        format,
                        tiles_filename,
                        tiles_words.data(),
                        tiles_words.size(),
                        tiles_label,
                        properties.addresses[3],
                        properties.asmDialect);
                }
            } else {
                std::vector<uint8_t> tiles_bytes(tiles_words.size(), 0U);
                for (size_t i = 0U; i < tiles_words.size(); ++i) {
                    tiles_bytes[i] = static_cast<uint8_t>(tiles_words[i] & 0xFFU);
                }
                if (emit_named_comments && format == State::EXPORT_FORMAT_ASM) {
                    status = StateExport::saveTilesAsm(
                        tiles_filename,
                        tiles_bytes.data(),
                        tiles_bytes.size(),
                        tile_area,
                        bank_tile_names,
                        tiles_label,
                        properties.asmDialect)
                                 .toVoid();
                } else if (emit_named_comments && format == State::EXPORT_FORMAT_C) {
                    status = StateExport::saveTilesC(
                        tiles_filename,
                        tiles_bytes.data(),
                        tiles_bytes.size(),
                        tile_area,
                        bank_tile_names,
                        tiles_label)
                                 .toVoid();
                } else {
                    status = WriteSection8(
                        format,
                        tiles_filename,
                        tiles_bytes.data(),
                        tiles_bytes.size(),
                        tiles_label,
                        properties.addresses[3],
                        properties.asmDialect);
                }
            }
            if (!status.isOk()) {
                return status;
            }
        }
    }

    if ((properties.features & State::EXPORT_FEATURE_SCREEN_COLORS) != 0U) {
        const QString base_screen_colors_path = State::filenameFixSuffix(
            filename,
            State::EXPORT_FEATURE_SCREEN_COLORS);
        if (!multi_bank) {
            if (state.isBitmapModeForBank(0)) {
                vchar64::Result<void> status = vchar64::Result<void>::ok();
                const State::ForegroundColorMode bank0_fg_mode = state.foregroundColorModeForBank(0);
                if (bank0_fg_mode == State::FOREGROUND_COLOR_PER_CHAR && state.hasAnyScreenColorMap()) {
                    const State::ScreenColorMapBuffer* active_screen_map = state.screenColorMapAt(state.getMapIndex());
                    if (active_screen_map != nullptr) {
                        status = ExportMapBuffers(
                            state,
                            format,
                            filename,
                            properties,
                            State::EXPORT_FEATURE_SCREEN_COLORS,
                            QLatin1String("screen_colors"),
                            properties.addresses[4],
                            false,
                            state.screenColorMaps(),
                            *active_screen_map);
                    }
                } else if (bank0_fg_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
                    const State::CharScreenColorsBuffer& char_screen_colors = state.getCharScreenColorsForBank(0);
                    const size_t screen_colors_count = static_cast<size_t>(state.activeCharCountForBank(0));
                    std::vector<uint8_t> screen_colors_bytes(screen_colors_count, State::kDefaultScreenColor);
                    const size_t copy_count = std::min(screen_colors_count, char_screen_colors.size());
                    std::copy_n(char_screen_colors.begin(), copy_count, screen_colors_bytes.begin());
                    status = WriteSection8(
                        format,
                        base_screen_colors_path,
                        screen_colors_bytes.data(),
                        screen_colors_bytes.size(),
                        QStringLiteral("screen_colors"),
                        properties.addresses[4],
                        properties.asmDialect);
                } else {
                    const State::TileScreenColorsBuffer& tile_screen_colors = state.getTileScreenColorsForBank(0);
                    const size_t screen_colors_count = state.exportTileColorsByteCountForBank(0);
                    std::vector<uint8_t> screen_colors_bytes(screen_colors_count, State::kDefaultScreenColor);
                    const size_t copy_count = std::min(screen_colors_count, tile_screen_colors.size());
                    std::copy_n(tile_screen_colors.begin(), copy_count, screen_colors_bytes.begin());
                    status = WriteSection8(
                        format,
                        base_screen_colors_path,
                        screen_colors_bytes.data(),
                        screen_colors_bytes.size(),
                        QStringLiteral("screen_colors"),
                        properties.addresses[4],
                        properties.asmDialect);
                }
                if (!status.isOk()) {
                    return status;
                }
            }
        } else {
            // Per-bank Screen RAM color tables for Bitmap banks with PER_TILE /
            // PER_CHAR_DEF / GLOBAL foreground color modes.
            for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
                if (!state.isBitmapModeForBank(bank_index)) {
                    continue;
                }
                const State::ForegroundColorMode bank_fg_mode = state.foregroundColorModeForBank(bank_index);
                if (bank_fg_mode == State::FOREGROUND_COLOR_PER_CHAR) {
                    continue;
                }
                const QString target_path = AppendBankSuffixToPath(base_screen_colors_path, bank_index);
                const QString label = QStringLiteral("screen_colors_b%1").arg(bank_index);
                std::vector<uint8_t> screen_colors_bytes;
                if (bank_fg_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
                    const State::CharScreenColorsBuffer& char_screen_colors = state.getCharScreenColorsForBank(bank_index);
                    const size_t screen_colors_count = static_cast<size_t>(state.activeCharCountForBank(bank_index));
                    screen_colors_bytes.assign(screen_colors_count, State::kDefaultScreenColor);
                    const size_t copy_count = std::min(screen_colors_count, char_screen_colors.size());
                    std::copy_n(char_screen_colors.begin(), copy_count, screen_colors_bytes.begin());
                } else {
                    const State::TileScreenColorsBuffer& tile_screen_colors = state.getTileScreenColorsForBank(bank_index);
                    const size_t screen_colors_count = state.exportTileColorsByteCountForBank(bank_index);
                    screen_colors_bytes.assign(screen_colors_count, State::kDefaultScreenColor);
                    const size_t copy_count = std::min(screen_colors_count, tile_screen_colors.size());
                    std::copy_n(tile_screen_colors.begin(), copy_count, screen_colors_bytes.begin());
                }
                const vchar64::Result<void> status = WriteSection8(
                    format,
                    target_path,
                    screen_colors_bytes.data(),
                    screen_colors_bytes.size(),
                    label,
                    properties.addresses[4],
                    properties.asmDialect);
                if (!status.isOk()) {
                    return status;
                }
            }

            // Per-map Screen RAM color planes strictly for Bitmap maps using
            // PER_CHAR color mode.
            const int map_count = state.getMapCount();
            const bool current_only = (map_count <= 1)
                || ((properties.features & State::EXPORT_FEATURE_CURRENT_MAP_ONLY) != 0U);
            const int start_map = current_only ? state.getMapIndex() : 0;
            const int end_map = current_only ? (state.getMapIndex() + 1) : map_count;
            const QSize room_size = state.roomGrid().roomSize;
            for (int map_index = start_map; map_index < end_map; ++map_index) {
                if (!state.isBitmapModeForMap(map_index)
                    || state.foregroundColorModeForMap(map_index) != State::FOREGROUND_COLOR_PER_CHAR) {
                    continue;
                }
                const State::ScreenColorMapBuffer* const screen_plane = state.screenColorMapAt(map_index);
                if (screen_plane == nullptr) {
                    continue;
                }
                const QString target_file = current_only
                    ? base_screen_colors_path
                    : State::mapFilenameFixSuffix(
                          filename,
                          map_index,
                          map_count,
                          State::EXPORT_FEATURE_SCREEN_COLORS);
                const QString label = current_only
                    ? QStringLiteral("screen_colors")
                    : MapExportLabel(map_index, map_count, QLatin1String("screen_colors"));
                const vchar64::Result<void> status = ExportSingleMapPlane(
                    format,
                    target_file,
                    *screen_plane,
                    state.getMapSize(map_index),
                    room_size,
                    properties,
                    label,
                    properties.addresses[4],
                    false);
                if (!status.isOk()) {
                    return status;
                }
            }
        }
    }

    if ((properties.features & State::EXPORT_FEATURE_CHAR_MATERIALS) != 0U) {
        const QString base_materials_path = State::filenameFixSuffix(
            filename,
            State::EXPORT_FEATURE_CHAR_MATERIALS);
        const bool has_named_materials = state.materialPalette().hasAnyNamedMaterial();
        for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
            const size_t char_count = static_cast<size_t>(state.activeCharCountForBank(bank_index));
            std::vector<uint8_t> materials_bytes(char_count, 0U);
            for (size_t char_index = 0U; char_index < char_count; ++char_index) {
                materials_bytes[char_index] = static_cast<uint8_t>(
                    state.getCharMaterialInBank(bank_index, static_cast<int>(char_index))
                    & State::kMaxCharMaterial);
            }
            const QString materials_filename = multi_bank
                ? AppendBankSuffixToPath(base_materials_path, bank_index)
                : base_materials_path;
            const QString materials_label = multi_bank
                ? QStringLiteral("materials_b%1").arg(bank_index)
                : QStringLiteral("materials");
            // In single-file ASM/C bundles, emit `MAT_*` constant definitions only
            // for Bank 0 so subsequent banks never emit duplicate macro/symbol
            // redefinitions.
            const bool emit_material_constants = has_named_materials && (!bundling_active || bank_index == 0);
            vchar64::Result<void> status = vchar64::Result<void>::ok();
            if (format == State::EXPORT_FORMAT_ASM && emit_material_constants) {
                status = StateExport::saveMaterialsAsm(
                    materials_filename,
                    materials_bytes.data(),
                    materials_bytes.size(),
                    state.materialPalette(),
                    materials_label,
                    properties.asmDialect)
                             .toVoid();
            } else if (format == State::EXPORT_FORMAT_C && emit_material_constants) {
                status = StateExport::saveMaterialsC(
                    materials_filename,
                    materials_bytes.data(),
                    materials_bytes.size(),
                    state.materialPalette(),
                    materials_label)
                             .toVoid();
            } else {
                status = WriteSection8(
                    format,
                    materials_filename,
                    materials_bytes.data(),
                    materials_bytes.size(),
                    materials_label,
                    properties.addresses[6],
                    properties.asmDialect);
            }
            if (!status.isOk()) {
                return status;
            }
        }
    }

    if ((properties.features & State::EXPORT_FEATURE_TILE_TAGS) != 0U) {
        const QString base_tags_path = State::filenameFixSuffix(
            filename,
            State::EXPORT_FEATURE_TILE_TAGS);
        for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
            const size_t tile_count = static_cast<size_t>(state.maxTilesForBank(bank_index));
            std::vector<uint8_t> tags_bytes(tile_count, 0U);
            for (size_t tile_index = 0U; tile_index < tile_count; ++tile_index) {
                tags_bytes[tile_index] = state.getTileTagInBank(bank_index, static_cast<int>(tile_index));
            }
            const QString tags_filename = multi_bank
                ? AppendBankSuffixToPath(base_tags_path, bank_index)
                : base_tags_path;
            const QString tags_label = multi_bank
                ? QStringLiteral("tile_tags_b%1").arg(bank_index)
                : QStringLiteral("tile_tags");
            const vchar64::Result<void> status = WriteSection8(
                format,
                tags_filename,
                tags_bytes.data(),
                tags_bytes.size(),
                tags_label,
                properties.addresses[7],
                properties.asmDialect);
            if (!status.isOk()) {
                return status;
            }
        }
    }

    if ((properties.features & State::EXPORT_FEATURE_ENTITIES) != 0U) {
        const int map_count = state.getMapCount();
        const bool current_only = (map_count <= 1)
            || ((properties.features & State::EXPORT_FEATURE_CURRENT_MAP_ONLY) != 0U);
        const int start_map = current_only ? state.getMapIndex() : 0;
        const int end_map = current_only ? (state.getMapIndex() + 1) : map_count;

        for (int map_index = start_map; map_index < end_map; ++map_index) {
            const bool is_first_emitted_map = (map_index == start_map);
            const bool emit_type_constants = !bundling_active || is_first_emitted_map;
            const QString target_file = current_only
                ? State::filenameFixSuffix(filename, State::EXPORT_FEATURE_ENTITIES)
                : State::mapFilenameFixSuffix(filename, map_index, map_count, State::EXPORT_FEATURE_ENTITIES);
            const QString target_label = current_only
                ? QStringLiteral("entities")
                : MapExportLabel(map_index, map_count, QLatin1String("entities"));
            vchar64::Result<qint64> entities_result = vchar64::Result<qint64>::err(
                vchar64::ErrorCode::InvalidExportFormat,
                QStringLiteral("Unknown export format"));
            switch (format) {
            case State::EXPORT_FORMAT_RAW:
                entities_result = StateExport::saveEntitiesRaw(
                    target_file,
                    state.entityLayer(map_index),
                    state.entityTypes(),
                    state.getMapSize(map_index),
                    state.roomGrid().roomSize,
                    properties.entitySortOrder);
                break;
            case State::EXPORT_FORMAT_PRG:
                entities_result = StateExport::saveEntitiesPRG(
                    target_file,
                    state.entityLayer(map_index),
                    state.entityTypes(),
                    state.getMapSize(map_index),
                    state.roomGrid().roomSize,
                    properties.entitySortOrder,
                    properties.entitiesAddress);
                break;
            case State::EXPORT_FORMAT_ASM:
                entities_result = SaveEntitiesAsmImpl(
                    target_file,
                    state.entityLayer(map_index),
                    state.entityTypes(),
                    state.getMapSize(map_index),
                    state.roomGrid().roomSize,
                    properties.entitySortOrder,
                    target_label,
                    properties.asmDialect,
                    emit_type_constants);
                break;
            case State::EXPORT_FORMAT_C:
                entities_result = SaveEntitiesCImpl(
                    target_file,
                    state.entityLayer(map_index),
                    state.entityTypes(),
                    state.getMapSize(map_index),
                    state.roomGrid().roomSize,
                    properties.entitySortOrder,
                    target_label,
                    emit_type_constants);
                break;
            }
            const vchar64::Result<void> status = entities_result.toVoid();
            if (!status.isOk()) {
                return status;
            }
        }
    }

    if ((properties.features & State::EXPORT_FEATURE_KERNING) != 0U) {
        const QString kerning_filename = State::filenameFixSuffix(
            filename,
            State::EXPORT_FEATURE_KERNING);
        // Compute kerning cell dimensions across all banks so the exported
        // 8-byte binary kerning header never depends on which bank is active
        // during export.
        const int tile_width_chars = state.maxTileWidthAcrossBanks();
        int tile_height_chars = 1;
        for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
            tile_height_chars = std::max(tile_height_chars, state.tilePropertiesForBank(bank_index).size.height());
        }
        vchar64::Result<qint64> kerning_result = vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidExportFormat,
            QStringLiteral("Unknown export format"));
        switch (format) {
        case State::EXPORT_FORMAT_RAW:
            kerning_result = StateExport::saveKerningRaw(
                kerning_filename,
                state.fontKerning(),
                tile_width_chars,
                tile_height_chars);
            break;
        case State::EXPORT_FORMAT_PRG:
            kerning_result = StateExport::saveKerningPRG(
                kerning_filename,
                state.fontKerning(),
                tile_width_chars,
                tile_height_chars,
                properties.addresses[5]);
            break;
        case State::EXPORT_FORMAT_ASM:
            kerning_result = StateExport::saveKerningAsm(
                kerning_filename,
                state.fontKerning(),
                tile_width_chars,
                tile_height_chars,
                properties.asmDialect);
            break;
        case State::EXPORT_FORMAT_C:
            kerning_result = StateExport::saveKerningC(
                kerning_filename,
                state.fontKerning(),
                tile_width_chars,
                tile_height_chars);
            break;
        }
        const vchar64::Result<void> status = kerning_result.toVoid();
        if (!status.isOk()) {
            return status;
        }
    }

    if (persist_state_properties) {
        state.setExportedFilenameDirect(filename);
        State::ExportProperties updated_properties = properties;
        updated_properties.format = format;
        state.setExportProperties(updated_properties);
    }
    return vchar64::Result<void>::ok();
}

} // namespace

vchar64::Result<qint64> StateExport::saveVChar64(
    const State& state,
    const QString& filename)
{
    const std::vector<State::MapBuffer>& maps = state.maps();
    const std::vector<State::ColorMapBuffer>& color_maps = state.colorMaps();
    const bool has_uniform_map_sizes = state.hasUniformMapSizes();
    const QSize first_map_size = state.getMapSize(0);
    if (first_map_size.width() < 1 || first_map_size.width() > State::kMaxMapDim
        || first_map_size.height() < 1 || first_map_size.height() > State::kMaxMapDim
        || maps.empty()
        || maps.size() > static_cast<size_t>(State::kMaxMaps)
        || color_maps.size() != maps.size()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Map dimensions or map count out of exportable VChar64 range"));
    }

    uint64_t total_map_cells = 0ULL;
    for (size_t map_index = 0U; map_index < maps.size(); ++map_index) {
        const QSize current_map_size = state.getMapSize(static_cast<int>(map_index));
        if (current_map_size.width() < 1 || current_map_size.width() > State::kMaxMapDim
            || current_map_size.height() < 1 || current_map_size.height() > State::kMaxMapDim) {
            return vchar64::Result<qint64>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Per-map dimensions out of exportable VChar64 range"));
        }
        const uint64_t cells = static_cast<uint64_t>(current_map_size.width())
            * static_cast<uint64_t>(current_map_size.height());
        if (cells > static_cast<uint64_t>(State::kMaxMapCells)
            || static_cast<uint64_t>(maps[map_index].size()) != cells
            || static_cast<uint64_t>(color_maps[map_index].size()) != cells) {
            return vchar64::Result<qint64>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Map or color-map buffer length does not match project map dimensions"));
        }
        total_map_cells += cells;
    }
    if (total_map_cells > static_cast<uint64_t>(State::kMaxTotalMapCells)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Aggregate map cell count exceeds exportable VChar64 maximum"));
    }

    // Always serialize Bank 0 into the primary v6 body regardless of which bank
    // is active in the editor so saved files are canonical and deterministic.
    // Anchor the primary v6 header, primary buffers, and Bank-0 metadata
    // chunks strictly to Bank 0 (never `_activeBankIndex`) so saving while
    // editing Bank 1+ never leaks active-bank state into Bank 0's payload.
    const State::CharacterMode bank0_mode = state.characterModeForBank(0);
    const bool bank0_is_bitmap = State::isBitmapMode(bank0_mode);
    const State::ForegroundColorMode bank0_fg_mode = state.foregroundColorModeForBank(0);
    const State::TileProperties tile_properties = state.tilePropertiesForBank(0);
    const bool is_arbitrary = (tile_properties.layoutMode == State::TILE_LAYOUT_ARBITRARY);
    const int num_tiles = state.maxTilesForBank(0);
    const int max_tiles_across_banks = state.maxTilesAcrossBanks();
    const int active_chars = state.activeCharCountForBank(0);
    const int max_allowed_tiles = state.maxAllowedTilesForBank(0);
    if (tile_properties.size.width() < 1 || tile_properties.size.width() > State::MAX_TILE_WIDTH
        || tile_properties.size.height() < 1 || tile_properties.size.height() > State::MAX_TILE_HEIGHT
        || num_tiles < 1 || num_tiles > max_allowed_tiles
        || active_chars < 1 || active_chars > state.maxCharsForBank(0)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Tile properties or charset size out of exportable VChar64 range"));
    }

    const State::CharsetBuffer& charset_buffer = state.getCharsetBufferForBank(0);
    if (charset_buffer.size() != static_cast<size_t>(active_chars) * 8U) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Charset buffer length does not match active character count"));
    }

    const std::vector<State::ScreenColorMapBuffer>& screen_color_maps = state.screenColorMaps();
    const bool any_screen_color_map = state.hasAnyScreenColorMap();
    if (!screen_color_maps.empty() && screen_color_maps.size() != maps.size()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Screen-color map count does not match project map count"));
    }
    bool any_map_is_bitmap = false;
    for (size_t map_index = 0U; map_index < maps.size(); ++map_index) {
        const bool map_is_bitmap = state.isBitmapModeForMap(static_cast<int>(map_index));
        if (map_is_bitmap) {
            any_map_is_bitmap = true;
        }
        if (map_index < screen_color_maps.size() && !screen_color_maps[map_index].empty()) {
            if (!map_is_bitmap) {
                return vchar64::Result<qint64>::err(
                    vchar64::ErrorCode::InvalidDimensions,
                    QStringLiteral("Unexpected screen-color map buffer on non-Bitmap map"));
            }
            if (screen_color_maps[map_index].size() != maps[map_index].size()) {
                return vchar64::Result<qint64>::err(
                    vchar64::ErrorCode::InvalidDimensions,
                    QStringLiteral("Screen-color map buffer length does not match project map dimensions"));
            }
        }
    }

    const std::vector<uint16_t>& tile_table = state.getTileTableForBank(0);
    const size_t expected_table_entries = is_arbitrary
        ? (static_cast<size_t>(num_tiles)
              * static_cast<size_t>(tile_properties.size.width())
              * static_cast<size_t>(tile_properties.size.height()))
        : 0U;
    if (is_arbitrary && tile_table.size() != expected_table_entries) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Arbitrary tile table length does not match tile properties"));
    }

    const State::ExportProperties export_properties = state.exportProperties();
    const bool has_custom_map_names = state.hasCustomMapNames();
    // Gate "KERN" emission on hasFontKerning() so disabled projects omit the
    // chunk completely and remain byte-identical v6 files.
    const bool has_kerning_chunk = state.hasFontKerning();
    const State::CharColorsBuffer& bank0_char_colors = state.getCharColorsForBank(0);
    const bool bank0_has_non_default_char_colors = std::any_of(
        bank0_char_colors.begin(),
        bank0_char_colors.end(),
        [](uint8_t c) { return (c & 0x0FU) != (State::TILE_COLORS_DEFAULT & 0x0FU); });
    const State::CharScreenColorsBuffer& bank0_char_screen_colors = state.getCharScreenColorsForBank(0);
    const bool bank0_has_non_default_char_screen_colors = std::any_of(
        bank0_char_screen_colors.begin(),
        bank0_char_screen_colors.end(),
        [](uint8_t c) { return c != State::kDefaultScreenColor; });
    const bool has_char_colors_chunk = (bank0_fg_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF)
        || bank0_has_non_default_char_colors
        || (bank0_is_bitmap && bank0_has_non_default_char_screen_colors);
    const std::vector<uint8_t>& bank0_char_materials = state.getCharMaterialsForBank(0);
    const bool bank0_has_non_default_char_materials = std::any_of(
        bank0_char_materials.begin(),
        bank0_char_materials.end(),
        [](uint8_t m) { return (m & State::kMaxCharMaterial) != 0U; });
    const bool has_char_materials_chunk = bank0_has_non_default_char_materials
        || ((export_properties.features & State::EXPORT_FEATURE_CHAR_MATERIALS) != 0U)
        || (export_properties.addresses[6] != 0x5400U);
    const std::vector<uint8_t>& bank0_tile_tags = state.getTileTagsForBank(0);
    const bool bank0_has_non_default_tile_tags = std::any_of(
        bank0_tile_tags.begin(),
        bank0_tile_tags.end(),
        [](uint8_t t) { return t != 0U; });
    const bool has_tile_tags_chunk = bank0_has_non_default_tile_tags
        || ((export_properties.features & State::EXPORT_FEATURE_TILE_TAGS) != 0U)
        || (export_properties.addresses[7] != 0x5800U);
    const std::vector<QString>& bank0_tile_names = state.getTileNamesForBank(0);
    const bool has_tile_names_chunk = std::any_of(
        bank0_tile_names.begin(),
        bank0_tile_names.end(),
        [](const QString& s) { return !s.isEmpty(); });
    const bool has_material_palette_chunk = state.hasCustomMaterialPalette();
    const bool has_terrain_sets_chunk = state.hasTerrainSets();
    const bool has_entities_chunk = state.hasEntityData();
    const bool has_map_color_overrides_chunk = state.hasMapColorOverrides();
    const bool has_room_color_overrides_chunk = state.hasRoomColorOverrides(-2);
    const bool has_room_grid_chunk = state.hasCustomRoomGrid();
    const bool has_export_options_chunk = export_properties.hasExtendedExportOptions();
    const bool has_animations_chunk = state.hasAnimations();
    const bool has_hardware_profile_chunk = state.hasCustomHardwareProfile();
    const bool has_key_map_chunk = state.hasCustomKeyMap();
    const bool has_banks_chunk = state.supportsCharsetBanks()
        && (state.bankCount() > 1 || state.hasCustomBankNames());
    const bool has_map_banks_chunk = state.supportsCharsetBanks() && state.hasNonDefaultMapBanks();
    const bool has_room_banks_chunk = state.supportsCharsetBanks() && state.hasAnyRoomBankOverrides();
    // Single-bank projects keep kV6FlagPerMapScreenColors clear and emit dense
    // primary Screen RAM planes for byte-compatibility with legacy v6 files.
    // Multi-bank projects containing any Bitmap bank set the flag, skip dense
    // primary screen-color planes, and store sparse Bitmap planes in "MSCR".
    const bool any_bank_is_bitmap = state.anyBankIsBitmapMode();
    const bool use_per_map_screen_colors = (state.bankCount() > 1) && any_bank_is_bitmap;
    const bool has_mscr_chunk = use_per_map_screen_colors && any_map_is_bitmap;
    const bool has_metadata_chunks = has_custom_map_names
        || has_kerning_chunk
        || has_char_colors_chunk
        || has_char_materials_chunk
        || has_tile_tags_chunk
        || has_tile_names_chunk
        || has_material_palette_chunk
        || has_terrain_sets_chunk
        || has_entities_chunk
        || has_map_color_overrides_chunk
        || has_room_color_overrides_chunk
        || has_room_grid_chunk
        || has_export_options_chunk
        || has_animations_chunk
        || has_hardware_profile_chunk
        || has_key_map_chunk
        || has_banks_chunk
        || has_map_banks_chunk
        || has_room_banks_chunk
        || has_mscr_chunk;
    const uint8_t map_cell_width = (max_tiles_across_banks > 256) ? 2U : 1U;
    const uint8_t tile_table_cell_width = (active_chars > 256) ? 2U : 1U;
    const bool has_screen_colors = use_per_map_screen_colors
        ? bank0_is_bitmap
        : (bank0_is_bitmap || any_screen_color_map);
    const bool write_dense_screen_color_maps = has_screen_colors && !use_per_map_screen_colors;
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
    // Always write canonical v6 format (0 extra bytes when optional v6 planes
    // and metadata chunks are absent).
    StateImport::VChar64Header header { };
    std::memcpy(header.id, "VChar", 5);
    header.version = 6U;

    for (int pen = 0; pen < 4; ++pen) {
        header.colors[pen] = static_cast<uint8_t>(state.basePenColor(pen) & 0x0FU);
    }

    header.num_chars = qToLittleEndian<quint16>(static_cast<quint16>(active_chars));

    header.tile_width = static_cast<uint8_t>(tile_properties.size.width());
    header.tile_height = static_cast<uint8_t>(tile_properties.size.height());
    header.char_interleaved = static_cast<uint8_t>(tile_properties.interleaved);
    header.vic_res = static_cast<uint8_t>(bank0_mode);
    header.color_mode = static_cast<uint8_t>(bank0_fg_mode);
    header.map_width = qToLittleEndian<quint16>(static_cast<quint16>(first_map_size.width()));
    header.map_height = qToLittleEndian<quint16>(static_cast<quint16>(first_map_size.height()));

    header.address_charset = qToLittleEndian<quint16>(export_properties.addresses[0]);
    header.address_map = qToLittleEndian<quint16>(export_properties.addresses[1]);
    header.address_attribs = qToLittleEndian<quint16>(export_properties.addresses[2]);
    header.export_features = static_cast<uint8_t>(
        export_properties.features & State::EXPORT_FEATURE_V6_VALID_MASK);
    header.export_format = static_cast<uint8_t>(export_properties.format);
    header.keyboard_mapping = static_cast<uint8_t>(state.getKeyboardMapping());
    header.bg_color_3 = static_cast<uint8_t>(state.basePenColor(State::PEN_BACKGROUND3) & 0x0FU);
    header.num_maps = static_cast<uint8_t>(maps.size());

    StateImport::VChar64V5ExtHeader ext_header { };
    ext_header.tile_layout_mode = static_cast<uint8_t>(tile_properties.layoutMode);
    ext_header.map_cell_width = map_cell_width;
    ext_header.num_tiles = qToLittleEndian<quint16>(static_cast<quint16>(num_tiles));
    ext_header.colors_count = qToLittleEndian<quint16>(colors_count);
    ext_header.address_tiles = qToLittleEndian<quint16>(export_properties.addresses[3]);
    ext_header.map_export_width = static_cast<uint8_t>(export_properties.mapWidth);
    ext_header.reserved[0] = tile_table_cell_width;
    ext_header.reserved[1] = has_screen_colors ? 1U : 0U;
    qToLittleEndian<quint16>(export_properties.addresses[4], &ext_header.reserved[2]);
    uint8_t v6_flags = has_metadata_chunks ? StateImport::kV6FlagHasMetadataChunks : 0U;
    if (!has_uniform_map_sizes) {
        v6_flags = static_cast<uint8_t>(v6_flags | StateImport::kV6FlagVariableMapSizes);
    }
    if (use_per_map_screen_colors) {
        v6_flags = static_cast<uint8_t>(v6_flags | StateImport::kV6FlagPerMapScreenColors);
    }
    ext_header.reserved[4] = v6_flags;

    const State::TileColorsBuffer& tile_colors = state.getTileColorsForBank(0);
    std::vector<uint8_t> masked_tile_colors(static_cast<size_t>(colors_count), State::TILE_COLORS_DEFAULT);
    const size_t color_copy_count = std::min(masked_tile_colors.size(), tile_colors.size());
    for (size_t i = 0U; i < color_copy_count; ++i) {
        masked_tile_colors[i] = static_cast<uint8_t>(tile_colors[i] & 0x0FU);
    }

    bool write_ok = WriteAllBytes(save_file, &header, sizeof(header))
        && WriteAllBytes(save_file, &ext_header, sizeof(ext_header))
        && WriteAllBytes(save_file, charset_buffer.data(), charset_buffer.size())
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
    uint64_t variable_map_sizes_bytes = 0ULL;
    if (write_ok && !has_uniform_map_sizes) {
        for (size_t map_index = 0U; map_index < maps.size(); ++map_index) {
            const QSize current_map_size = state.getMapSize(static_cast<int>(map_index));
            std::array<uint8_t, 4> dimensions_bytes { };
            qToLittleEndian<quint16>(static_cast<quint16>(current_map_size.width()), dimensions_bytes.data());
            qToLittleEndian<quint16>(static_cast<quint16>(current_map_size.height()), dimensions_bytes.data() + 2);
            if (!WriteAllBytes(save_file, dimensions_bytes.data(), dimensions_bytes.size())) {
                write_ok = false;
                break;
            }
        }
        variable_map_sizes_bytes = static_cast<uint64_t>(maps.size()) * 4ULL;
    }
    if (write_ok) {
        if (map_cell_width == 2U) {
            for (const State::MapBuffer& map_buffer : maps) {
                if (!WriteLittleEndianWords(save_file, map_buffer.data(), map_buffer.size())) {
                    write_ok = false;
                    break;
                }
            }
        } else {
            std::array<uint8_t, 4096> narrow_chunk { };
            for (const State::MapBuffer& map_buffer : maps) {
                size_t offset = 0U;
                while (offset < map_buffer.size()) {
                    const size_t chunk_size = std::min(narrow_chunk.size(), map_buffer.size() - offset);
                    for (size_t i = 0U; i < chunk_size; ++i) {
                        narrow_chunk[i] = static_cast<uint8_t>(map_buffer[offset + i] & 0xFFU);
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
        for (const State::ColorMapBuffer& color_map_buffer : color_maps) {
            size_t offset = 0U;
            while (offset < color_map_buffer.size()) {
                const size_t chunk_size = std::min(masked_chunk.size(), color_map_buffer.size() - offset);
                for (size_t i = 0U; i < chunk_size; ++i) {
                    masked_chunk[i] = static_cast<uint8_t>(color_map_buffer[offset + i] & 0x0FU);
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
        const State::TileScreenColorsBuffer& tile_screen_colors = state.getTileScreenColorsForBank(0);
        std::vector<uint8_t> staged_tile_screen_colors(
            static_cast<size_t>(colors_count),
            State::kDefaultScreenColor);
        const size_t screen_copy_count = std::min(staged_tile_screen_colors.size(), tile_screen_colors.size());
        std::copy_n(tile_screen_colors.begin(), screen_copy_count, staged_tile_screen_colors.begin());
        write_ok = WriteAllBytes(
            save_file,
            staged_tile_screen_colors.data(),
            staged_tile_screen_colors.size());
        if (write_ok && write_dense_screen_color_maps) {
            if (any_screen_color_map) {
                for (size_t map_index = 0U; map_index < maps.size(); ++map_index) {
                    if (map_index < screen_color_maps.size() && !screen_color_maps[map_index].empty()) {
                        if (!WriteAllBytes(
                                save_file,
                                screen_color_maps[map_index].data(),
                                screen_color_maps[map_index].size())) {
                            write_ok = false;
                            break;
                        }
                    } else {
                        const std::vector<uint8_t> default_screen_plane(
                            maps[map_index].size(),
                            State::kDefaultScreenColor);
                        if (!WriteAllBytes(save_file, default_screen_plane.data(), default_screen_plane.size())) {
                            write_ok = false;
                            break;
                        }
                    }
                }
            } else {
                for (size_t map_index = 0U; map_index < maps.size(); ++map_index) {
                    const std::vector<uint8_t> default_screen_plane(
                        maps[map_index].size(),
                        State::kDefaultScreenColor);
                    if (!WriteAllBytes(save_file, default_screen_plane.data(), default_screen_plane.size())) {
                        write_ok = false;
                        break;
                    }
                }
            }
        }
    }

    uint64_t metadata_bytes = 0ULL;
    bool metadata_chunk_oversized = false;
    if (write_ok && has_custom_map_names) {
        const QByteArray map_names_payload = BuildMapNamesChunkPayload(state);
        write_ok = WriteMetadataChunk(save_file, "MNAM", map_names_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(map_names_payload.size());
    }
    if (write_ok && has_kerning_chunk) {
        const QByteArray kerning_payload = BuildFontKerningChunkPayload(
            state,
            export_properties,
            max_tiles_across_banks);
        write_ok = WriteMetadataChunk(save_file, "KERN", kerning_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(kerning_payload.size());
    }
    if (write_ok && has_char_colors_chunk) {
        const QByteArray char_colors_payload = BuildCharColorsChunkPayload(state);
        write_ok = WriteMetadataChunk(save_file, "CHCL", char_colors_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(char_colors_payload.size());
    }
    if (write_ok && has_char_materials_chunk) {
        const QByteArray char_materials_payload = BuildCharMaterialsChunkPayload(state, export_properties);
        write_ok = WriteMetadataChunk(save_file, "CHMT", char_materials_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(char_materials_payload.size());
    }
    if (write_ok && has_tile_tags_chunk) {
        const QByteArray tile_tags_payload = BuildTileTagsChunkPayload(state, export_properties);
        write_ok = WriteMetadataChunk(save_file, "TLTG", tile_tags_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(tile_tags_payload.size());
    }
    if (write_ok && has_tile_names_chunk) {
        const QByteArray tile_names_payload = BuildTileNamesChunkPayload(state);
        write_ok = WriteMetadataChunk(save_file, "TLNM", tile_names_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(tile_names_payload.size());
    }
    if (write_ok && has_material_palette_chunk) {
        const QByteArray material_palette_payload = state.materialPalette().serializeChunk();
        write_ok = WriteMetadataChunk(save_file, "MTNM", material_palette_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(material_palette_payload.size());
    }
    if (write_ok && has_terrain_sets_chunk) {
        const QByteArray terrain_sets_payload = vchar64::SerializeTerrainSetsChunk(state.terrainSets());
        write_ok = WriteMetadataChunk(save_file, "TRRN", terrain_sets_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(terrain_sets_payload.size());
    }
    if (write_ok && has_entities_chunk) {
        const QByteArray entities_payload = vchar64::SerializeEntityLayerChunk(
            state.entityTypes(),
            state.entityLayers());
        write_ok = WriteMetadataChunk(save_file, "ENTY", entities_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(entities_payload.size());
    }
    if (write_ok && has_map_color_overrides_chunk) {
        const QByteArray map_color_overrides_payload = BuildMapColorOverridesChunkPayload(state);
        write_ok = WriteMetadataChunk(save_file, "MCOL", map_color_overrides_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(map_color_overrides_payload.size());
    }
    if (write_ok && has_room_color_overrides_chunk) {
        const QByteArray room_color_overrides_payload = BuildRoomColorOverridesChunkPayload(state);
        write_ok = WriteMetadataChunk(save_file, "RCOL", room_color_overrides_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(room_color_overrides_payload.size());
    }
    if (write_ok && has_room_grid_chunk) {
        const QByteArray room_grid_payload = BuildRoomGridChunkPayload(state);
        write_ok = WriteMetadataChunk(save_file, "ROOM", room_grid_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(room_grid_payload.size());
    }
    if (write_ok && has_export_options_chunk) {
        const QByteArray export_options_payload = BuildExtendedExportOptionsChunkPayload(export_properties);
        write_ok = WriteMetadataChunk(save_file, "XOPT", export_options_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(export_options_payload.size());
    }
    if (write_ok && has_animations_chunk) {
        const QByteArray animations_payload = vchar64::SerializeAnimationChunk(state.animationSet());
        write_ok = WriteMetadataChunk(save_file, "ANIM", animations_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(animations_payload.size());
    }
    if (write_ok && has_hardware_profile_chunk) {
        const QByteArray hardware_profile_payload = vchar64::SerializeHardwareProfileChunk(state.hardwarePlatform());
        write_ok = WriteMetadataChunk(save_file, "HWP0", hardware_profile_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(hardware_profile_payload.size());
    }
    if (write_ok && has_key_map_chunk) {
        const QByteArray key_map_payload = vchar64::SerializeKeyMapChunk(state.keyMapConfig());
        write_ok = WriteMetadataChunk(save_file, "KMAP", key_map_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(key_map_payload.size());
    }
    if (write_ok && has_banks_chunk) {
        const QByteArray banks_payload = BuildCharsetBanksChunkPayload(state);
        write_ok = WriteMetadataChunk(save_file, "BNKS", banks_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(banks_payload.size());
    }
    if (write_ok && has_map_banks_chunk) {
        const QByteArray map_banks_payload = BuildMapBanksChunkPayload(state);
        write_ok = WriteMetadataChunk(save_file, "MBNK", map_banks_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(map_banks_payload.size());
    }
    if (write_ok && has_room_banks_chunk) {
        const QByteArray room_banks_payload = BuildRoomBanksChunkPayload(state);
        write_ok = WriteMetadataChunk(save_file, "RBNK", room_banks_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(room_banks_payload.size());
    }
    if (write_ok && has_mscr_chunk) {
        const QByteArray map_screen_colors_payload = BuildMapScreenColorsChunkPayload(state);
        write_ok = WriteMetadataChunk(save_file, "MSCR", map_screen_colors_payload, &metadata_chunk_oversized);
        metadata_bytes += 8ULL + static_cast<uint64_t>(map_screen_colors_payload.size());
    }

    if (!write_ok) {
        const QString error_message = metadata_chunk_oversized
            ? QStringLiteral("Metadata chunk exceeds maximum supported size")
            : save_file.errorString();
        save_file.cancelWriting();
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileWriteFailed,
            QStringLiteral("Failed while writing '%1': %2").arg(filename, error_message));
    }

    const uint64_t tile_table_bytes = static_cast<uint64_t>(expected_table_entries)
        * static_cast<uint64_t>(tile_table_cell_width);
    const uint64_t screen_colors_bytes = has_screen_colors
        ? (static_cast<uint64_t>(colors_count) + (write_dense_screen_color_maps ? total_map_cells : 0ULL))
        : 0ULL;
    const uint64_t total_written = static_cast<uint64_t>(sizeof(header))
        + static_cast<uint64_t>(sizeof(ext_header))
        + static_cast<uint64_t>(charset_buffer.size())
        + static_cast<uint64_t>(colors_count)
        + variable_map_sizes_bytes
        + tile_table_bytes
        + (static_cast<uint64_t>(map_cell_width) + 1ULL) * total_map_cells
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
    const QString& label,
    vchar64::AsmDialect dialect)
{
    return SaveAsmImpl<uint8_t>(
        filename,
        buffer,
        buffer_size,
        label,
        QStringLiteral("ASM"),
        QStringLiteral("Null buffer passed to saveAsm"),
        0U,
        nullptr,
        dialect);
}

vchar64::Result<qint64> StateExport::saveAsm16(
    const QString& filename,
    const uint16_t* buffer,
    size_t word_count,
    const QString& label,
    vchar64::AsmDialect dialect)
{
    return SaveAsmImpl<uint16_t>(
        filename,
        buffer,
        word_count,
        label,
        QStringLiteral("ASM16"),
        QStringLiteral("Null buffer passed to saveAsm16"),
        0U,
        nullptr,
        dialect);
}

vchar64::Result<qint64> StateExport::saveTilesAsm(
    const QString& filename,
    const uint8_t* buffer,
    size_t buffer_size,
    size_t tile_area,
    const std::vector<QString>& tile_names,
    const QString& label,
    vchar64::AsmDialect dialect)
{
    return SaveAsmImpl<uint8_t>(
        filename,
        buffer,
        buffer_size,
        label,
        QStringLiteral("ASM"),
        QStringLiteral("Null buffer passed to saveTilesAsm"),
        tile_area,
        &tile_names,
        dialect);
}

vchar64::Result<qint64> StateExport::saveTilesAsm16(
    const QString& filename,
    const uint16_t* buffer,
    size_t word_count,
    size_t tile_area,
    const std::vector<QString>& tile_names,
    const QString& label,
    vchar64::AsmDialect dialect)
{
    return SaveAsmImpl<uint16_t>(
        filename,
        buffer,
        word_count,
        label,
        QStringLiteral("ASM16"),
        QStringLiteral("Null buffer passed to saveTilesAsm16"),
        tile_area,
        &tile_names,
        dialect);
}

QString StateExport::sanitizeCIdentifier(const QString& raw_name)
{
    QString clean;
    clean.reserve(raw_name.size() + 1);

    for (const QChar character : raw_name) {
        const char16_t code_unit = character.unicode();
        const bool is_ascii_alnum_or_underscore = (code_unit >= u'A' && code_unit <= u'Z')
            || (code_unit >= u'a' && code_unit <= u'z')
            || (code_unit >= u'0' && code_unit <= u'9')
            || (code_unit == u'_');
        clean.append(is_ascii_alnum_or_underscore ? character : QLatin1Char('_'));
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
        QStringLiteral("Cannot export empty C byte array"));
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
        QStringLiteral("Cannot export empty C word array"));
}

vchar64::Result<qint64> StateExport::saveTilesC(
    const QString& filename,
    const uint8_t* buffer,
    size_t buffer_size,
    size_t tile_area,
    const std::vector<QString>& tile_names,
    const QString& label)
{
    return SaveCImpl<uint8_t>(
        filename,
        buffer,
        buffer_size,
        label,
        QStringLiteral("C"),
        QStringLiteral("Cannot export empty C byte array"),
        tile_area,
        &tile_names);
}

vchar64::Result<qint64> StateExport::saveTilesC16(
    const QString& filename,
    const uint16_t* buffer,
    size_t word_count,
    size_t tile_area,
    const std::vector<QString>& tile_names,
    const QString& label)
{
    return SaveCImpl<uint16_t>(
        filename,
        buffer,
        word_count,
        label,
        QStringLiteral("C16"),
        QStringLiteral("Cannot export empty C word array"),
        tile_area,
        &tile_names);
}

vchar64::Result<qint64> StateExport::saveMaterialsAsm(
    const QString& filename,
    const uint8_t* buffer,
    size_t buffer_size,
    const vchar64::MaterialPalette& material_palette,
    const QString& label,
    vchar64::AsmDialect dialect)
{
    return SaveAsmImpl<uint8_t>(
        filename,
        buffer,
        buffer_size,
        label,
        QStringLiteral("ASM"),
        QStringLiteral("Null buffer passed to saveMaterialsAsm"),
        0U,
        nullptr,
        dialect,
        &material_palette);
}

vchar64::Result<qint64> StateExport::saveMaterialsC(
    const QString& filename,
    const uint8_t* buffer,
    size_t buffer_size,
    const vchar64::MaterialPalette& material_palette,
    const QString& label)
{
    return SaveCImpl<uint8_t>(
        filename,
        buffer,
        buffer_size,
        label,
        QStringLiteral("C"),
        QStringLiteral("Cannot export empty C materials array"),
        0U,
        nullptr,
        &material_palette);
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

vchar64::Result<qint64> StateExport::saveKerningRaw(
    const QString& filename,
    const vchar64::FontKerningTable& table,
    int tile_width_chars,
    int tile_height_chars)
{
    const vchar64::Result<PreparedKerningExport> prepared = PrepareKerningExport(
        table,
        tile_width_chars,
        tile_height_chars);
    if (!prepared.isOk()) {
        return vchar64::Result<qint64>::err(prepared.error().code, prepared.error().detail);
    }
    const std::vector<uint8_t>& binary = prepared.value().binary;
    return saveRaw(filename, binary.data(), binary.size());
}

vchar64::Result<qint64> StateExport::saveKerningPRG(
    const QString& filename,
    const vchar64::FontKerningTable& table,
    int tile_width_chars,
    int tile_height_chars,
    uint16_t address)
{
    const vchar64::Result<PreparedKerningExport> prepared = PrepareKerningExport(
        table,
        tile_width_chars,
        tile_height_chars);
    if (!prepared.isOk()) {
        return vchar64::Result<qint64>::err(prepared.error().code, prepared.error().detail);
    }
    const std::vector<uint8_t>& binary = prepared.value().binary;
    return savePRG(filename, binary.data(), binary.size(), address);
}

vchar64::Result<qint64> StateExport::saveKerningAsm(
    const QString& filename,
    const vchar64::FontKerningTable& table,
    int tile_width_chars,
    int tile_height_chars,
    vchar64::AsmDialect dialect)
{
    const vchar64::Result<PreparedKerningExport> prepared_result = PrepareKerningExport(
        table,
        tile_width_chars,
        tile_height_chars);
    if (!prepared_result.isOk()) {
        return vchar64::Result<qint64>::err(
            prepared_result.error().code,
            prepared_result.error().detail);
    }

    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open '%1' for kerning ASM export: %2")
                .arg(filename, save_file.errorString()));
    }

    const PreparedKerningExport& prepared = prepared_result.value();
    const vchar64::FontKerningTable& normalized_table = prepared.table;
    const size_t glyph_count = normalized_table.glyphs.size();
    const size_t pair_count = normalized_table.pairs.size();
    const bool uses_16bit_indices = prepared.index_width_16;
    const bool uses_16bit_metrics = prepared.metric_width_16;
    const vchar64::AsmDialectSpec& spec = vchar64::GetAsmDialectSpec(dialect);

    QTextStream out(&save_file);
    out << spec.commentPrefix << "Exported using VChar64 v" << EffectiveAppVersion() << "\n";
    out << spec.commentPrefix << "Kerning: " << glyph_count << " glyphs, " << pair_count << " pairs, "
        << tile_width_chars << "x" << tile_height_chars << " chars, tracking "
        << static_cast<unsigned int>(normalized_table.defaultTrackingPx) << " px ("
        << (uses_16bit_indices ? "16-bit" : "8-bit") << " indices, "
        << (uses_16bit_metrics ? "16-bit" : "8-bit") << " metrics)\n";

    out << vchar64::FormatAsmLabel(dialect, QStringLiteral("kerning_header")) << "\n";
    out << spec.byteDirective;
    for (size_t byte_index = 0U; byte_index < 8U; ++byte_index) {
        if (byte_index != 0U) {
            out << ",";
        }
        out << FormatAsmHexByte(prepared.binary[byte_index]);
    }
    out << "\n";

    const size_t metric_columns = uses_16bit_metrics ? 8U : 16U;
    const char* const metric_directive = uses_16bit_metrics ? spec.wordDirective : spec.byteDirective;

    // Emit unsigned two's-complement hex ($fa or $fffa) so all 6502 assemblers
    // produce bytes identical to serializeKerningBinary().
    out << vchar64::FormatAsmLabel(dialect, QStringLiteral("kerning_left_margins")) << "\n";
    for (size_t offset = 0U; offset < glyph_count;) {
        out << metric_directive;
        size_t col = 0U;
        for (; col < metric_columns && offset < glyph_count; ++col, ++offset) {
            if (col != 0U) {
                out << ",";
            }
            const int16_t left_margin = normalized_table.glyphs[offset].leftMargin;
            if (uses_16bit_metrics) {
                out << FormatAsmHexWord(static_cast<uint16_t>(left_margin));
            } else {
                out << FormatAsmHexByte(static_cast<uint8_t>(static_cast<int8_t>(left_margin)));
            }
        }
        out << "\t" << spec.commentPrefix << (offset - col) << "\n";
    }

    out << vchar64::FormatAsmLabel(dialect, QStringLiteral("kerning_advance_widths")) << "\n";
    for (size_t offset = 0U; offset < glyph_count;) {
        out << metric_directive;
        size_t col = 0U;
        for (; col < metric_columns && offset < glyph_count; ++col, ++offset) {
            if (col != 0U) {
                out << ",";
            }
            const uint16_t advance_width = normalized_table.glyphs[offset].advanceWidth;
            if (uses_16bit_metrics) {
                out << FormatAsmHexWord(advance_width);
            } else {
                out << FormatAsmHexByte(static_cast<uint8_t>(advance_width & 0xFFU));
            }
        }
        out << "\t" << spec.commentPrefix << (offset - col) << "\n";
    }

    out << vchar64::FormatAsmLabel(dialect, QStringLiteral("kerning_pairs")) << "\n";
    if (pair_count == 0U) {
        out << spec.commentPrefix << "(none)\n";
    } else {
        const QString comment_prefix = QString::fromLatin1(spec.commentPrefix);
        for (const vchar64::KerningPair& pair : normalized_table.pairs) {
            const char32_t left_code_point = normalized_table.glyphs[pair.leftTile].codePoint;
            const char32_t right_code_point = normalized_table.glyphs[pair.rightTile].codePoint;
            const QString comment = QStringLiteral("%1%2 + %3 -> %4 px")
                                        .arg(
                                            comment_prefix,
                                            FormatKerningTileAnnotation(pair.leftTile, left_code_point, false),
                                            FormatKerningTileAnnotation(pair.rightTile, right_code_point, false))
                                        .arg(pair.deltaPx);
            if (!uses_16bit_indices && !uses_16bit_metrics) {
                out << spec.byteDirective
                    << FormatAsmHexByte(static_cast<uint8_t>(pair.leftTile & 0xFFU)) << ","
                    << FormatAsmHexByte(static_cast<uint8_t>(pair.rightTile & 0xFFU)) << ","
                    << FormatAsmHexByte(static_cast<uint8_t>(static_cast<int8_t>(pair.deltaPx)))
                    << " " << comment << "\n";
            } else if (!uses_16bit_indices && uses_16bit_metrics) {
                out << spec.byteDirective
                    << FormatAsmHexByte(static_cast<uint8_t>(pair.leftTile & 0xFFU)) << ","
                    << FormatAsmHexByte(static_cast<uint8_t>(pair.rightTile & 0xFFU))
                    << " " << comment << "\n";
                out << spec.wordDirective << FormatAsmHexWord(static_cast<uint16_t>(pair.deltaPx)) << "\n";
            } else if (uses_16bit_indices && !uses_16bit_metrics) {
                out << spec.wordDirective
                    << FormatAsmHexWord(pair.leftTile) << ","
                    << FormatAsmHexWord(pair.rightTile)
                    << " " << comment << "\n";
                out << spec.byteDirective
                    << FormatAsmHexByte(static_cast<uint8_t>(static_cast<int8_t>(pair.deltaPx)))
                    << "\n";
            } else {
                out << spec.wordDirective
                    << FormatAsmHexWord(pair.leftTile) << ","
                    << FormatAsmHexWord(pair.rightTile) << ","
                    << FormatAsmHexWord(static_cast<uint16_t>(pair.deltaPx))
                    << " " << comment << "\n";
            }
        }
    }

    out << vchar64::FormatAsmDecConst(dialect, QStringLiteral("KERNING_GLYPH_COUNT"), glyph_count) << "\n";
    out << vchar64::FormatAsmDecConst(dialect, QStringLiteral("KERNING_PAIR_COUNT"), pair_count) << "\n";
    return CommitTextSaveFile(save_file, out, filename, QStringLiteral("kerning ASM file"));
}

vchar64::Result<qint64> StateExport::saveKerningC(
    const QString& filename,
    const vchar64::FontKerningTable& table,
    int tile_width_chars,
    int tile_height_chars)
{
    const vchar64::Result<PreparedKerningExport> prepared_result = PrepareKerningExport(
        table,
        tile_width_chars,
        tile_height_chars);
    if (!prepared_result.isOk()) {
        return vchar64::Result<qint64>::err(
            prepared_result.error().code,
            prepared_result.error().detail);
    }

    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open '%1' for kerning C export: %2")
                .arg(filename, save_file.errorString()));
    }

    const PreparedKerningExport& prepared = prepared_result.value();
    const vchar64::FontKerningTable& normalized_table = prepared.table;
    const size_t glyph_count = normalized_table.glyphs.size();
    const size_t pair_count = normalized_table.pairs.size();
    const bool uses_16bit_indices = prepared.index_width_16;
    const bool uses_16bit_metrics = prepared.metric_width_16;
    const char* const index_type = uses_16bit_indices ? "uint16_t" : "uint8_t";
    const char* const margin_type = uses_16bit_metrics ? "int16_t" : "int8_t";
    const char* const advance_type = uses_16bit_metrics ? "uint16_t" : "uint8_t";
    const char* const delta_type = uses_16bit_metrics ? "int16_t" : "int8_t";

    QTextStream out(&save_file);
    out << "/* Exported using VChar64 v" << EffectiveAppVersion() << " */\n";
    out << "/* Kerning: " << glyph_count << " glyphs, " << pair_count << " pairs, "
        << tile_width_chars << "x" << tile_height_chars << " chars, tracking "
        << static_cast<unsigned int>(normalized_table.defaultTrackingPx) << " px ("
        << (uses_16bit_indices ? "16-bit" : "8-bit") << " indices, "
        << (uses_16bit_metrics ? "16-bit" : "8-bit") << " metrics) */\n";
    out << "#include <stdint.h>\n\n";

    out << "#define KERNING_GLYPH_COUNT " << glyph_count << "\n";
    out << "#define KERNING_PAIR_COUNT " << pair_count << "\n";
    out << "#define KERNING_DEFAULT_TRACKING " << static_cast<unsigned int>(normalized_table.defaultTrackingPx) << "\n";
    out << "#define KERNING_TILE_WIDTH_CHARS " << tile_width_chars << "\n";
    out << "#define KERNING_TILE_HEIGHT_CHARS " << tile_height_chars << "\n\n";

    out << "const uint8_t kerning_header[8] = {\n    ";
    for (size_t byte_index = 0U; byte_index < 8U; ++byte_index) {
        if (byte_index != 0U) {
            out << ", ";
        }
        out << QStringLiteral("0x%1")
                   .arg(static_cast<unsigned int>(prepared.binary[byte_index]), 2, 16, QLatin1Char('0'));
    }
    out << "\n};\n\n";

    constexpr size_t kCColumns = 16U;
    out << "const " << margin_type << " kerning_left_margins[" << glyph_count << "] = {\n";
    for (size_t glyph_index = 0U; glyph_index < glyph_count; ++glyph_index) {
        if ((glyph_index % kCColumns) == 0U) {
            out << "    ";
        }
        out << normalized_table.glyphs[glyph_index].leftMargin;
        if ((glyph_index + 1U) < glyph_count) {
            out << (((glyph_index % kCColumns) == (kCColumns - 1U)) ? ",\n" : ", ");
        } else {
            out << "\n";
        }
    }
    out << "};\n\n";

    out << "const " << advance_type << " kerning_advance_widths[" << glyph_count << "] = {\n";
    for (size_t glyph_index = 0U; glyph_index < glyph_count; ++glyph_index) {
        if ((glyph_index % kCColumns) == 0U) {
            out << "    ";
        }
        out << normalized_table.glyphs[glyph_index].advanceWidth;
        if ((glyph_index + 1U) < glyph_count) {
            out << (((glyph_index % kCColumns) == (kCColumns - 1U)) ? ",\n" : ", ");
        } else {
            out << "\n";
        }
    }
    out << "};\n\n";

    out << "typedef struct {\n"
        << "    " << index_type << " left;\n"
        << "    " << index_type << " right;\n"
        << "    " << delta_type << " delta;\n"
        << "} kerning_pair_t;\n\n";

    if (pair_count == 0U) {
        out << "/* No kerning pairs (KERNING_PAIR_COUNT == 0); kerning_pairs array omitted for ISO C compliance. */\n";
    } else {
        out << "const kerning_pair_t kerning_pairs[" << pair_count << "] = {\n";
        for (size_t pair_index = 0U; pair_index < pair_count; ++pair_index) {
            const vchar64::KerningPair& pair = normalized_table.pairs[pair_index];
            const char32_t left_code_point = normalized_table.glyphs[pair.leftTile].codePoint;
            const char32_t right_code_point = normalized_table.glyphs[pair.rightTile].codePoint;
            out << "    { " << pair.leftTile << ", " << pair.rightTile << ", " << pair.deltaPx << " }";
            if ((pair_index + 1U) < pair_count) {
                out << ",";
            }
            out << " /* "
                << FormatKerningTileAnnotation(pair.leftTile, left_code_point, true)
                << " + "
                << FormatKerningTileAnnotation(pair.rightTile, right_code_point, true)
                << " */\n";
        }
        out << "};\n";
    }

    return CommitTextSaveFile(save_file, out, filename, QStringLiteral("kerning C file"));
}

vchar64::Result<qint64> StateExport::saveEntitiesRaw(
    const QString& filename,
    const vchar64::MapEntityLayer& layer,
    const std::vector<vchar64::EntityType>& types,
    const QSize& map_size,
    const QSize& room_size,
    vchar64::EntitySortOrder sort_order)
{
    const std::vector<uint8_t> bytes = SerializeEntitiesBinary(layer, types, map_size, room_size, sort_order);
    return saveRaw(filename, bytes.data(), bytes.size());
}

vchar64::Result<qint64> StateExport::saveEntitiesPRG(
    const QString& filename,
    const vchar64::MapEntityLayer& layer,
    const std::vector<vchar64::EntityType>& types,
    const QSize& map_size,
    const QSize& room_size,
    vchar64::EntitySortOrder sort_order,
    uint16_t address)
{
    const std::vector<uint8_t> bytes = SerializeEntitiesBinary(layer, types, map_size, room_size, sort_order);
    return savePRG(filename, bytes.data(), bytes.size(), address);
}

vchar64::Result<qint64> StateExport::saveEntitiesAsm(
    const QString& filename,
    const vchar64::MapEntityLayer& layer,
    const std::vector<vchar64::EntityType>& types,
    const QSize& map_size,
    const QSize& room_size,
    vchar64::EntitySortOrder sort_order,
    const QString& label,
    vchar64::AsmDialect dialect)
{
    return SaveEntitiesAsmImpl(
        filename,
        layer,
        types,
        map_size,
        room_size,
        sort_order,
        label,
        dialect,
        /*emit_type_constants=*/true);
}

vchar64::Result<qint64> StateExport::saveEntitiesC(
    const QString& filename,
    const vchar64::MapEntityLayer& layer,
    const std::vector<vchar64::EntityType>& types,
    const QSize& map_size,
    const QSize& room_size,
    vchar64::EntitySortOrder sort_order,
    const QString& label)
{
    return SaveEntitiesCImpl(
        filename,
        layer,
        types,
        map_size,
        room_size,
        sort_order,
        label,
        /*emit_type_constants=*/true);
}

vchar64::Result<void> StateExport::exportProjectAssets(
    State& state,
    const QString& filename,
    const State::ExportProperties& properties,
    State::ExportFormat format)
{
    if ((properties.features & State::EXPORT_FEATURE_KERNING) != 0U
        && !state.hasFontKerning()) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Cannot export kerning: document has no font kerning table"));
    }

    // When `bundleSingleFile` is active for ASM or C, stage individual section files
    // into a temporary directory and concatenate them atomically into `filename`.
    if (properties.bundleSingleFile
        && (format == State::EXPORT_FORMAT_ASM || format == State::EXPORT_FORMAT_C)) {
        QTemporaryDir temp_dir;
        if (!temp_dir.isValid()) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::FileOpenFailed,
                QStringLiteral("Failed to create temporary staging directory for bundled export"));
        }

        const QString extension = (format == State::EXPORT_FORMAT_ASM) ? QStringLiteral(".asm") : QStringLiteral(".c");
        const QString staged_base = temp_dir.filePath(QStringLiteral("bundle") + extension);
        State::ExportProperties unbundled = properties;
        unbundled.bundleSingleFile = false;

        // Stage individual sections without mutating state or pushing undo commands.
        const vchar64::Result<void> staged_status = ExportProjectAssetsUnbundled(
            state,
            staged_base,
            unbundled,
            format,
            /*persist_state_properties=*/false,
            /*bundling_active=*/true);
        if (!staged_status.isOk()) {
            return staged_status;
        }

        // Collect generated files in stable alphabetical order inside temp_dir and merge cleanly.
        const QDir staging_directory(temp_dir.path());
        const QStringList generated_files = staging_directory.entryList(QDir::Files, QDir::Name);
        QSaveFile out_file(filename);
        if (!out_file.open(QIODevice::WriteOnly)) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::FileOpenFailed,
                QStringLiteral("Failed to open bundled export file '%1': %2")
                    .arg(filename, out_file.errorString()));
        }

        QTextStream out(&out_file);
        if (format == State::EXPORT_FORMAT_C) {
            out << "/* Bundled export generated by VChar64 v" << EffectiveAppVersion() << " */\n";
            out << "#include <stdint.h>\n\n";
        } else {
            const vchar64::AsmDialectSpec& spec = vchar64::GetAsmDialectSpec(properties.asmDialect);
            out << spec.commentPrefix << "Bundled export generated by VChar64 v" << EffectiveAppVersion() << "\n\n";
        }

        for (const QString& part_filename : generated_files) {
            QFile part_file(staging_directory.filePath(part_filename));
            if (!part_file.open(QIODevice::ReadOnly | QIODevice::Text)) {
                const QString error_message = part_file.errorString();
                out_file.cancelWriting();
                return vchar64::Result<void>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Failed to read staged export section '%1': %2")
                        .arg(part_filename, error_message));
            }
            QString text = QString::fromUtf8(part_file.readAll());
            if (part_file.error() != QFileDevice::NoError) {
                const QString error_message = part_file.errorString();
                out_file.cancelWriting();
                return vchar64::Result<void>::err(
                    vchar64::ErrorCode::FileReadFailed,
                    QStringLiteral("Error while reading staged export section '%1': %2")
                        .arg(part_filename, error_message));
            }
            if (format == State::EXPORT_FORMAT_C) {
                text.replace(QStringLiteral("#include <stdint.h>\n"), QString());
            }
            out << text << "\n";
        }
        out.flush();
        if (out.status() != QTextStream::Ok || out_file.error() != QFileDevice::NoError) {
            const QString error_message = out_file.errorString();
            out_file.cancelWriting();
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::FileWriteFailed,
                QStringLiteral("Stream error while writing bundled export '%1': %2").arg(filename, error_message));
        }
        if (!out_file.commit()) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::FileCommitFailed,
                QStringLiteral("Failed to commit bundled export '%1': %2").arg(filename, out_file.errorString()));
        }

        state.setExportedFilenameDirect(filename);
        State::ExportProperties updated_properties = properties;
        updated_properties.format = format;
        state.setExportProperties(updated_properties);
        return vchar64::Result<void>::ok();
    }

    return ExportProjectAssetsUnbundled(
        state,
        filename,
        properties,
        format,
        /*persist_state_properties=*/true,
        /*bundling_active=*/false);
}
