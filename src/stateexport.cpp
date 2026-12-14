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
#include <type_traits>
#include <vector>

#include <QByteArray>
#include <QChar>
#include <QCoreApplication>
#include <QFile>
#include <QFileDevice>
#include <QIODevice>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLatin1Char>
#include <QLatin1String>
#include <QSaveFile>
#include <QSize>
#include <QString>
#include <QTemporaryDir>
#include <QTextStream>
#include <QtEndian>

#include "core/animation.h"
#include "core/asmdialect.h"
#include "core/entitylayer.h"
#include "core/fontkerning.h"
#include "core/hardwareprofile.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/result.h"
#include "core/spritebank.h"
#include "core/terrainset.h"
#include "palette.h"
#include "state.h"
#include "stateimport.h"

namespace {

constexpr uint8_t kKernChunkVersion = 1U;
constexpr uint8_t kKernFlagEnabled = 0x01U;
constexpr uint8_t kKernFlagExportChecked = 0x02U;

[[nodiscard]] constexpr uint8_t MaskNibble(int value) noexcept
{
    return static_cast<uint8_t>(static_cast<unsigned int>(value) & 0x0FU);
}
constexpr uint8_t kKerningBinaryFlagIndexWidth16 = 0x01U;
constexpr uint8_t kKerningBinaryFlagMetricWidth16 = 0x02U;
constexpr size_t kMaxKerningGlyphCount = 65535U;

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

// Encodes the normalized kerning table and kerning export preferences into a
// v6 "KERN" metadata chunk payload. Returns the packed little-endian layout:
//   [0] version (1), [1] flags (bit 0 = enabled, bit 1 = export checked),
//   [2] default_tracking_px, [3] reserved (0), [4..5] uint16 LE address,
//   [6..7] uint16 LE glyph_count, [8..9] uint16 LE pair_count,
//   glyph_count * (int16 LE leftMargin, uint16 LE advanceWidth, uint32 LE cp),
//   pair_count * (uint16 LE leftTile, uint16 LE rightTile, int16 LE deltaPx).
[[nodiscard]] QByteArray BuildFontKerningChunkPayload(
    const State& state,
    const State::ExportProperties& export_props)
{
    vchar64::FontKerningTable normalized = state.fontKerning();
    normalized.normalize(state.maxTiles(), state.tileProperties().size.width() * 8);

    const bool kerning_enabled = normalized.enabled && !normalized.glyphs.empty();
    const bool export_checked = (export_props.features & State::EXPORT_FEATURE_KERNING) != 0U;
    const uint8_t flags = static_cast<uint8_t>(
        (kerning_enabled ? kKernFlagEnabled : 0U)
        | (export_checked ? kKernFlagExportChecked : 0U));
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
    uchar* const dst = reinterpret_cast<uchar*>(payload.data());

    dst[0] = kKernChunkVersion;
    dst[1] = flags;
    dst[2] = normalized.defaultTrackingPx;
    dst[3] = 0U;
    qToLittleEndian<quint16>(export_props.addresses[5], dst + 4);
    qToLittleEndian<quint16>(glyph_count, dst + 6);
    qToLittleEndian<quint16>(pair_count, dst + 8);

    size_t offset = 10U;
    for (size_t i = 0U; i < static_cast<size_t>(glyph_count); ++i) {
        const vchar64::GlyphSpacingMetric& glyph = normalized.glyphs[i];
        qToLittleEndian<quint16>(static_cast<quint16>(glyph.leftMargin), dst + offset);
        qToLittleEndian<quint16>(glyph.advanceWidth, dst + offset + 2U);
        qToLittleEndian<quint32>(static_cast<quint32>(glyph.codePoint), dst + offset + 4U);
        offset += 8U;
    }

    for (size_t i = 0U; i < static_cast<size_t>(pair_count); ++i) {
        const vchar64::KerningPair& pair = normalized.pairs[i];
        qToLittleEndian<quint16>(pair.leftTile, dst + offset);
        qToLittleEndian<quint16>(pair.rightTile, dst + offset + 2U);
        qToLittleEndian<quint16>(static_cast<quint16>(pair.deltaPx), dst + offset + 4U);
        offset += 6U;
    }

    return payload;
}

// Encodes per-character Color RAM and optional Bitmap Screen RAM colors into a
// v6 "CHCL" metadata chunk payload:
//   uint16 LE count, count * (char_color & 0x0F), uint8 has_screen_colors (0|1),
//   optional count * char_screen_color.
[[nodiscard]] QByteArray BuildCharColorsChunkPayload(const State& state)
{
    const int active_chars = state.activeCharCount();
    const uint16_t count = static_cast<uint16_t>(std::max(1, active_chars));
    const State::CharColorsBuffer& char_colors = state.charColors();
    const State::CharScreenColorsBuffer& char_screen_colors = state.charScreenColors();
    const bool has_screen_colors = state.isBitmapMode() || !char_screen_colors.empty();

    const size_t total_size = 2U
        + static_cast<size_t>(count)
        + 1U
        + (has_screen_colors ? static_cast<size_t>(count) : 0U);
    QByteArray payload(static_cast<qsizetype>(total_size), '\0');
    uchar* const dst = reinterpret_cast<uchar*>(payload.data());

    qToLittleEndian<quint16>(count, dst);
    for (size_t i = 0U; i < static_cast<size_t>(count); ++i) {
        const uint8_t color = (i < char_colors.size())
            ? static_cast<uint8_t>(char_colors[i] & 0x0FU)
            : State::TILE_COLORS_DEFAULT;
        dst[2U + i] = color;
    }

    const size_t flag_offset = 2U + static_cast<size_t>(count);
    dst[flag_offset] = has_screen_colors ? 1U : 0U;
    if (has_screen_colors) {
        const size_t screen_offset = flag_offset + 1U;
        for (size_t i = 0U; i < static_cast<size_t>(count); ++i) {
            dst[screen_offset + i] = (i < char_screen_colors.size())
                ? char_screen_colors[i]
                : State::kDefaultScreenColor;
        }
    }

    return payload;
}

// Encodes 4-bit per-character materials and material export preferences into a
// v6 "CHMT" metadata chunk payload:
//   uint8 export_enabled (0|1), uint16 LE address_materials, uint16 LE count,
//   count * (material & 0x0F). Allows count == 0 when only export preferences
//   differ from defaults.
[[nodiscard]] QByteArray BuildCharMaterialsChunkPayload(
    const State& state,
    const State::ExportProperties& export_props)
{
    const bool export_enabled = (export_props.features & State::EXPORT_FEATURE_CHAR_MATERIALS) != 0U;
    const uint16_t count = state.hasNonDefaultCharMaterials()
        ? static_cast<uint16_t>(state.activeCharCount())
        : uint16_t { 0U };

    const size_t total_size = 5U + static_cast<size_t>(count);
    QByteArray payload(static_cast<qsizetype>(total_size), '\0');
    uchar* const dst = reinterpret_cast<uchar*>(payload.data());

    dst[0] = export_enabled ? 1U : 0U;
    qToLittleEndian<quint16>(export_props.addresses[6], dst + 1);
    qToLittleEndian<quint16>(count, dst + 3);
    for (size_t i = 0U; i < static_cast<size_t>(count); ++i) {
        dst[5U + i] = static_cast<uint8_t>(
            state.getCharMaterial(static_cast<int>(i)) & State::kMaxCharMaterial);
    }

    return payload;
}

// Encodes 8-bit per-tile tags and tag export preferences into a v6 "TLTG"
// metadata chunk payload:
//   uint8 export_enabled (0|1), uint16 LE address_tile_tags, uint16 LE count,
//   count * tile_tag. Allows count == 0 when only export preferences differ.
[[nodiscard]] QByteArray BuildTileTagsChunkPayload(
    const State& state,
    const State::ExportProperties& export_props)
{
    const bool export_enabled = (export_props.features & State::EXPORT_FEATURE_TILE_TAGS) != 0U;
    const uint16_t count = state.hasNonDefaultTileTags()
        ? static_cast<uint16_t>(state.maxTiles())
        : uint16_t { 0U };

    const size_t total_size = 5U + static_cast<size_t>(count);
    QByteArray payload(static_cast<qsizetype>(total_size), '\0');
    uchar* const dst = reinterpret_cast<uchar*>(payload.data());

    dst[0] = export_enabled ? 1U : 0U;
    qToLittleEndian<quint16>(export_props.addresses[7], dst + 1);
    qToLittleEndian<quint16>(count, dst + 3);
    for (size_t i = 0U; i < static_cast<size_t>(count); ++i) {
        dst[5U + i] = state.getTileTag(static_cast<int>(i));
    }

    return payload;
}

// Encodes sanitized per-tile ASCII names into a v6 "TLNM" metadata chunk:
//   uint16 LE count, count * (uint16 LE byte_len + UTF-8/ASCII bytes).
[[nodiscard]] QByteArray BuildTileNamesChunkPayload(const State& state)
{
    const int tile_count = state.maxTiles();
    QByteArray payload;
    payload.reserve(2 + tile_count * 12);

    std::array<uint8_t, 2> count_bytes { };
    qToLittleEndian<quint16>(static_cast<quint16>(tile_count), count_bytes.data());
    payload.append(reinterpret_cast<const char*>(count_bytes.data()), 2);

    for (int i = 0; i < tile_count; ++i) {
        const QByteArray utf8 = State::sanitizeTileName(state.getTileName(i)).toUtf8();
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

// Formats code_point for single-line comments in 6502 ASM or ISO C output.
// Escapes control characters, quotes, backslashes, and C comment delimiters
// ('*' and '/') as U+XXXX to prevent line injection or comment breakouts.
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

// Sanitizes a tile name for single-line 6502 ASM or ISO C block comments.
// Enforces printable ASCII (0x20..0x7E) and strips C comment delimiters
// ("/*" and "*/") when is_c_comment is true so comments can never break out.
[[nodiscard]] QString SanitizeTileNameForComment(const QString& raw_name, bool is_c_comment)
{
    QString clean = State::sanitizeTileName(raw_name);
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
// literal (`$xx`/`$xxxx` for ASM, `0xxx`/`0xxxxx` for C) without heap allocation.
template <typename ElementT>
[[nodiscard]] const char* FormatHexLiteral(
    bool c_prefix,
    ElementT value,
    std::array<char, 8>& out_buf) noexcept
{
    size_t pos = 0U;
    if (c_prefix) {
        out_buf[pos++] = '0';
        out_buf[pos++] = 'x';
    } else {
        out_buf[pos++] = '$';
    }
    const unsigned int v = static_cast<unsigned int>(value);
    if constexpr (sizeof(ElementT) == 2U) {
        out_buf[pos++] = kHexChars[(v >> 12U) & 0x0FU];
        out_buf[pos++] = kHexChars[(v >> 8U) & 0x0FU];
    }
    out_buf[pos++] = kHexChars[(v >> 4U) & 0x0FU];
    out_buf[pos++] = kHexChars[v & 0x0FU];
    out_buf[pos] = '\0';
    return out_buf.data();
}

// Atomically writes 8-bit (.byte, 16 per line) or 16-bit (.word, 8 per line)
// 6502 assembly data tables via QSaveFile. When `tile_names` is non-null,
// groups rows by `tile_area` and emits `; Tile N: Name` comments before named tiles.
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
    vchar64::AsmDialect dialect = vchar64::AsmDialect::kDefault)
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
    out << vchar64::FormatAsmLabel(dialect, clean_label) << "\n";

    std::array<char, 8> hex_buf { };
    const size_t block_step = (tile_names != nullptr) ? tile_area : element_count;
    size_t tile_idx = 0U;
    for (size_t block_start = 0U; block_start < element_count; block_start += block_step, ++tile_idx) {
        const size_t block_end = std::min(block_start + block_step, element_count);
        if (tile_names != nullptr && tile_idx < tile_names->size()) {
            const QString safe_name = SanitizeTileNameForComment((*tile_names)[tile_idx], false);
            if (!safe_name.isEmpty()) {
                out << spec.commentPrefix << "Tile " << tile_idx << ": " << safe_name << "\n";
            }
        }
        for (size_t offset = block_start; offset < block_end;) {
            out << directive;
            size_t col = 0U;
            for (; col < kColumns && offset < block_end; ++col, ++offset) {
                if (col != 0U) {
                    out << ",";
                }
                out << FormatHexLiteral(false, buffer[offset], hex_buf);
            }
            out << "\t" << spec.commentPrefix << (offset - col) << "\n";
        }
    }
    out << vchar64::FormatAsmDecConst(dialect, clean_label.toUpper() + QStringLiteral("_COUNT"), element_count) << "\n";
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

// Atomically writes a standalone ISO C17 source file (`#include <stdint.h>` +
// one flat `uint8_t` / `uint16_t` array) via QSaveFile. When `tile_names` is
// non-null, groups rows by `tile_area` and emits sanitized C block comments.
template <typename ElementT>
[[nodiscard]] vchar64::Result<qint64> SaveCImpl(
    const QString& filename,
    const ElementT* buffer,
    size_t element_count,
    const QString& label,
    const QString& format_tag,
    const QString& empty_error_message,
    size_t tile_area = 0U,
    const std::vector<QString>* tile_names = nullptr)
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
    // Emit flat ISO C17 arrays without GNU/Clang `__attribute__` extensions so
    // 6502 C compilers (cc65, oscar64, vbcc, clang-mos) compile directly.
    out << "#define " << macro_prefix << "_COUNT " << element_count << "\n";
    out << "const " << kElementType << " " << identifier << "[" << element_count << "] = {\n";

    std::array<char, 8> hex_buf { };
    const size_t block_step = (tile_names != nullptr) ? tile_area : element_count;
    size_t tile_idx = 0U;
    for (size_t block_start = 0U; block_start < element_count; block_start += block_step, ++tile_idx) {
        const size_t block_end = std::min(block_start + block_step, element_count);
        if (tile_names != nullptr && tile_idx < tile_names->size()) {
            const QString safe_name = SanitizeTileNameForComment((*tile_names)[tile_idx], true);
            if (!safe_name.isEmpty()) {
                out << "    /* Tile " << tile_idx << ": " << safe_name << " */\n";
            }
        }
        for (size_t offset = block_start; offset < block_end;) {
            out << "    ";
            for (size_t col = 0U; col < kColumns && offset < block_end; ++col, ++offset) {
                if (col != 0U) {
                    out << ", ";
                }
                out << FormatHexLiteral(true, buffer[offset], hex_buf);
            }
            out << ((offset < element_count) ? ",\n" : "\n");
        }
    }
    out << "};\n";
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

[[nodiscard]] vchar64::Result<void> ToVoidResult(const vchar64::Result<qint64>& byte_result)
{
    if (!byte_result.isOk()) {
        return vchar64::Result<void>::err(byte_result.error().code, byte_result.error().detail);
    }
    return vchar64::Result<void>::ok();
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
    vchar64::AsmDialect dialect = vchar64::AsmDialect::kDefault)
{
    switch (format) {
    case State::EXPORT_FORMAT_RAW:
        return ToVoidResult(StateExport::saveRaw(target_filename, data, size));
    case State::EXPORT_FORMAT_PRG:
        return ToVoidResult(StateExport::savePRG(target_filename, data, size, load_address));
    case State::EXPORT_FORMAT_ASM:
        return ToVoidResult(StateExport::saveAsm(target_filename, data, size, label, dialect));
    case State::EXPORT_FORMAT_C:
        return ToVoidResult(StateExport::saveC(target_filename, data, size, label));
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
    vchar64::AsmDialect dialect = vchar64::AsmDialect::kDefault)
{
    switch (format) {
    case State::EXPORT_FORMAT_RAW:
        return ToVoidResult(StateExport::saveRaw16(target_filename, data, count));
    case State::EXPORT_FORMAT_PRG:
        return ToVoidResult(StateExport::savePRG16(target_filename, data, count, load_address));
    case State::EXPORT_FORMAT_ASM:
        return ToVoidResult(StateExport::saveAsm16(target_filename, data, count, label, dialect));
    case State::EXPORT_FORMAT_C:
        return ToVoidResult(StateExport::saveC16(target_filename, data, count, label));
    }
    return vchar64::Result<void>::err(
        vchar64::ErrorCode::InvalidExportFormat,
        QStringLiteral("Unknown export format"));
}

// Builds the v6 "MCOL" per-map $D021-$D024 color overrides chunk payload.
[[nodiscard]] QByteArray BuildMapColorOverridesChunkPayload(const State& state)
{
    const std::vector<State::MapColorOverride>& overrides = state.mapColorOverrides();
    QByteArray payload;
    payload.reserve(3 + static_cast<qsizetype>(overrides.size()) * 6);
    payload.append(static_cast<char>(1U));
    std::array<uint8_t, 2> count_le { };
    qToLittleEndian<quint16>(static_cast<quint16>(overrides.size()), count_le.data());
    payload.append(reinterpret_cast<const char*>(count_le.data()), 2);
    for (const State::MapColorOverride& ov : overrides) {
        payload.append(static_cast<char>(ov.enabled ? 1U : 0U));
        for (int p = 0; p < State::PEN_MAX; ++p) {
            payload.append(static_cast<char>(ov.penColors[static_cast<size_t>(p)] & 0x0FU));
        }
    }
    return payload;
}

// Builds the v6 "FGRD" Flexi-Grid configuration chunk payload.
[[nodiscard]] QByteArray BuildFlexiGridChunkPayload(const State& state)
{
    const State::FlexiGridConfig& cfg = state.flexiGrid();
    QByteArray payload(7, '\0');
    uchar* const out = reinterpret_cast<uchar*>(payload.data());
    out[0] = 1U;
    out[1] = cfg.enabled ? 1U : 0U;
    qToLittleEndian<quint16>(static_cast<quint16>(std::clamp(cfg.roomSize.width(), 1, State::kMaxMapDim)), out + 2);
    qToLittleEndian<quint16>(static_cast<quint16>(std::clamp(cfg.roomSize.height(), 1, State::kMaxMapDim)), out + 4);
    out[6] = cfg.showRoomIndices ? 1U : 0U;
    return payload;
}

// Builds the v6 "XOPT" extended export options chunk payload.
[[nodiscard]] QByteArray BuildExtendedExportOptionsChunkPayload(const State::ExportProperties& props)
{
    QByteArray payload(9, '\0');
    uchar* const out = reinterpret_cast<uchar*>(payload.data());
    out[0] = 1U;
    qToLittleEndian<quint16>(props.features, out + 1);
    qToLittleEndian<quint16>(props.entitiesAddress, out + 3);
    out[5] = static_cast<uint8_t>(props.asmDialect);
    out[6] = static_cast<uint8_t>(props.mapExportOrder);
    out[7] = static_cast<uint8_t>((props.rleCompressMap ? 0x01U : 0U) | (props.bundleSingleFile ? 0x02U : 0U));
    out[8] = static_cast<uint8_t>(props.entitySortOrder);
    return payload;
}

// Packs a map's entity layer into compact binary bytes for RAW/PRG export:
// `[x_lo, (x_hi if width>255), y_lo, (y_hi if height>255), typeId, p0..pN]... + 0xFF sentinel`.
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

    auto find_param_count = [&types](uint8_t type_id) -> int {
        for (const vchar64::EntityType& t : types) {
            if (t.typeId == type_id) {
                return std::clamp(static_cast<int>(t.paramCount), 0, vchar64::EntityType::kMaxParams);
            }
        }
        return 2;
    };

    std::vector<uint8_t> out;
    out.reserve(sorted.size() * 8U + 1U);
    for (const vchar64::MapEntity& ent : sorted) {
        if (wide_coords) {
            out.push_back(static_cast<uint8_t>(ent.x & 0xFFU));
            out.push_back(static_cast<uint8_t>((ent.x >> 8U) & 0xFFU));
            out.push_back(static_cast<uint8_t>(ent.y & 0xFFU));
            out.push_back(static_cast<uint8_t>((ent.y >> 8U) & 0xFFU));
        } else {
            out.push_back(static_cast<uint8_t>(ent.x & 0xFFU));
            out.push_back(static_cast<uint8_t>(ent.y & 0xFFU));
        }
        out.push_back(ent.typeId);
        const int pcount = find_param_count(ent.typeId);
        for (int p = 0; p < pcount; ++p) {
            out.push_back(ent.params[static_cast<size_t>(p)]);
        }
    }
    out.push_back(0xFFU);
    return out;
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
    const QSize room_size = state.flexiGrid().roomSize;
    const auto export_single_plane = [&](
                                         const QString& target_filename,
                                         const BufferT& plane,
                                         const QSize& plane_dims,
                                         const QString& label) -> vchar64::Result<void> {
        const BufferT ordered = vchar64::ReorderMapCells(
            plane,
            plane_dims,
            properties.mapExportOrder,
            room_size);
        if constexpr (std::is_same_v<typename BufferT::value_type, uint16_t>) {
            if (use_16bit) {
                if (properties.rleCompressMap) {
                    std::vector<uint8_t> le_bytes(ordered.size() * 2U, 0U);
                    for (size_t i = 0U; i < ordered.size(); ++i) {
                        qToLittleEndian<quint16>(ordered[i], le_bytes.data() + i * 2U);
                    }
                    const std::vector<uint8_t> compressed = vchar64::EncodeRle(le_bytes);
                    return WriteSection8(
                        format,
                        target_filename,
                        compressed.data(),
                        compressed.size(),
                        label,
                        load_address,
                        properties.asmDialect);
                }
                return WriteSection16(
                    format,
                    target_filename,
                    ordered.data(),
                    ordered.size(),
                    label,
                    load_address,
                    properties.asmDialect);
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
                    properties.asmDialect);
            }
            return WriteSection8(
                format,
                target_filename,
                narrow_bytes.data(),
                narrow_bytes.size(),
                label,
                load_address,
                properties.asmDialect);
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
                    properties.asmDialect);
            }
            return WriteSection8(
                format,
                target_filename,
                ordered.data(),
                ordered.size(),
                label,
                load_address,
                properties.asmDialect);
        }
    };

    const int map_count = static_cast<int>(planes.size());
    const bool current_only = (map_count <= 1)
        || ((properties.features & State::EXPORT_FEATURE_CURRENT_MAP_ONLY) != 0U);
    if (current_only) {
        return export_single_plane(
            State::filenameFixSuffix(filename, suffix),
            active_plane,
            state.getMapSize(),
            QString(base_label));
    }

    for (int map_idx = 0; map_idx < map_count; ++map_idx) {
        const BufferT& plane = planes[static_cast<size_t>(map_idx)];
        const vchar64::Result<void> status = export_single_plane(
            State::mapFilenameFixSuffix(filename, map_idx, map_count, suffix),
            plane,
            state.getMapSize(map_idx),
            MapExportLabel(map_idx, map_count, base_label));
        if (!status.isOk()) {
            return status;
        }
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
    const QSize map_dims = state.getMapSize(0);
    if (map_dims.width() < 1 || map_dims.width() > State::kMaxMapDim
        || map_dims.height() < 1 || map_dims.height() > State::kMaxMapDim
        || maps.empty()
        || maps.size() > static_cast<size_t>(State::kMaxMaps)
        || color_maps.size() != maps.size()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Map dimensions or map count out of exportable VChar64 range"));
    }

    uint64_t total_map_bytes = 0ULL;
    for (size_t i = 0U; i < maps.size(); ++i) {
        const QSize sz = state.getMapSize(static_cast<int>(i));
        if (sz.width() < 1 || sz.width() > State::kMaxMapDim
            || sz.height() < 1 || sz.height() > State::kMaxMapDim) {
            return vchar64::Result<qint64>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Per-map dimensions out of exportable VChar64 range"));
        }
        const uint64_t cells = static_cast<uint64_t>(sz.width()) * static_cast<uint64_t>(sz.height());
        if (cells > static_cast<uint64_t>(State::kMaxMapCells)
            || static_cast<uint64_t>(maps[i].size()) != cells
            || static_cast<uint64_t>(color_maps[i].size()) != cells) {
            return vchar64::Result<qint64>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("Map or color-map buffer length does not match project map dimensions"));
        }
        total_map_bytes += cells;
    }
    if (total_map_bytes > static_cast<uint64_t>(State::kMaxTotalMapCells)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Aggregate map cell count exceeds exportable VChar64 maximum"));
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
            if (screen_color_maps[i].size() != maps[i].size()) {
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
    // Gate "KERN" emission on hasFontKerning() so disabled projects omit the
    // chunk completely and remain byte-identical v5/v6 files.
    const bool has_kerning_chunk = state.hasFontKerning();
    const bool has_char_colors_chunk = (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF)
        || state.hasNonDefaultCharColors();
    const bool has_char_materials_chunk = state.hasNonDefaultCharMaterials()
        || ((export_props.features & State::EXPORT_FEATURE_CHAR_MATERIALS) != 0U)
        || (export_props.addresses[6] != 0x5400U);
    const bool has_tile_tags_chunk = state.hasNonDefaultTileTags()
        || ((export_props.features & State::EXPORT_FEATURE_TILE_TAGS) != 0U)
        || (export_props.addresses[7] != 0x5800U);
    const bool has_tile_names_chunk = state.hasNonDefaultTileNames();
    const bool has_material_palette_chunk = state.hasCustomMaterialPalette();
    const bool has_terrain_sets_chunk = state.hasTerrainSets();
    const bool has_entities_chunk = state.hasEntityData();
    const bool has_map_color_overrides_chunk = state.hasMapColorOverrides();
    const bool has_flexi_grid_chunk = state.hasCustomFlexiGrid();
    const bool has_xopt_chunk = export_props.hasExtendedExportOptions();
    const bool has_anim_chunk = state.hasAnimations();
    const bool has_sprt_chunk = state.hasSprites();
    const bool has_hwp0_chunk = state.hasCustomHardwareProfile();
    const bool has_kmap_chunk = state.hasCustomKeyMap();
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
        || has_flexi_grid_chunk
        || has_xopt_chunk
        || has_anim_chunk
        || has_sprt_chunk
        || has_hwp0_chunk
        || has_kmap_chunk;
    const bool needs_v6 = state.isBitmapMode()
        || active_chars > 256
        || !has_uniform_map_sizes
        || !screen_color_maps.empty()
        || ((export_props.features & State::EXPORT_FEATURE_SCREEN_COLORS) != 0U)
        || (export_props.addresses[4] != 0x4C00U)
        || has_metadata_chunks;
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
        header.colors[pen] = static_cast<uint8_t>(state.basePenColor(pen) & 0x0FU);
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
    header.bg_color_3 = static_cast<uint8_t>(state.basePenColor(State::PEN_BACKGROUND3) & 0x0FU);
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
        uint8_t v6_flags = has_metadata_chunks ? StateImport::kV6FlagHasMetadataChunks : 0U;
        if (!has_uniform_map_sizes) {
            v6_flags = static_cast<uint8_t>(v6_flags | StateImport::kV6FlagVariableMapSizes);
        }
        ext_header.reserved[4] = v6_flags;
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
    uint64_t variable_map_sizes_bytes = 0ULL;
    if (write_ok && !has_uniform_map_sizes) {
        for (size_t i = 0U; i < maps.size(); ++i) {
            const QSize sz = state.getMapSize(static_cast<int>(i));
            std::array<uint8_t, 4> dims_le { };
            qToLittleEndian<quint16>(static_cast<quint16>(sz.width()), dims_le.data());
            qToLittleEndian<quint16>(static_cast<quint16>(sz.height()), dims_le.data() + 2);
            if (!WriteAllBytes(save_file, dims_le.data(), dims_le.size())) {
                write_ok = false;
                break;
            }
        }
        variable_map_sizes_bytes = static_cast<uint64_t>(maps.size()) * 4ULL;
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
                for (size_t i = 0U; i < maps.size(); ++i) {
                    const std::vector<uint8_t> default_screen_plane(
                        maps[i].size(),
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
    if (write_ok && has_custom_map_names) {
        const QByteArray map_names_payload = BuildMapNamesChunkPayload(state);
        write_ok = WriteMetadataChunk(save_file, "MNAM", map_names_payload);
        metadata_bytes += 8ULL + static_cast<uint64_t>(map_names_payload.size());
    }
    if (write_ok && has_kerning_chunk) {
        const QByteArray kerning_payload = BuildFontKerningChunkPayload(state, export_props);
        write_ok = WriteMetadataChunk(save_file, "KERN", kerning_payload);
        metadata_bytes += 8ULL + static_cast<uint64_t>(kerning_payload.size());
    }
    if (write_ok && has_char_colors_chunk) {
        const QByteArray char_colors_payload = BuildCharColorsChunkPayload(state);
        write_ok = WriteMetadataChunk(save_file, "CHCL", char_colors_payload);
        metadata_bytes += 8ULL + static_cast<uint64_t>(char_colors_payload.size());
    }
    if (write_ok && has_char_materials_chunk) {
        const QByteArray char_materials_payload = BuildCharMaterialsChunkPayload(state, export_props);
        write_ok = WriteMetadataChunk(save_file, "CHMT", char_materials_payload);
        metadata_bytes += 8ULL + static_cast<uint64_t>(char_materials_payload.size());
    }
    if (write_ok && has_tile_tags_chunk) {
        const QByteArray tile_tags_payload = BuildTileTagsChunkPayload(state, export_props);
        write_ok = WriteMetadataChunk(save_file, "TLTG", tile_tags_payload);
        metadata_bytes += 8ULL + static_cast<uint64_t>(tile_tags_payload.size());
    }
    if (write_ok && has_tile_names_chunk) {
        const QByteArray tile_names_payload = BuildTileNamesChunkPayload(state);
        write_ok = WriteMetadataChunk(save_file, "TLNM", tile_names_payload);
        metadata_bytes += 8ULL + static_cast<uint64_t>(tile_names_payload.size());
    }
    if (write_ok && has_material_palette_chunk) {
        const QByteArray material_palette_payload = state.materialPalette().serializeChunk();
        write_ok = WriteMetadataChunk(save_file, "MTNM", material_palette_payload);
        metadata_bytes += 8ULL + static_cast<uint64_t>(material_palette_payload.size());
    }
    if (write_ok && has_terrain_sets_chunk) {
        const QByteArray terrain_sets_payload = vchar64::SerializeTerrainSetsChunk(state.terrainSets());
        write_ok = WriteMetadataChunk(save_file, "TRRN", terrain_sets_payload);
        metadata_bytes += 8ULL + static_cast<uint64_t>(terrain_sets_payload.size());
    }
    if (write_ok && has_entities_chunk) {
        const QByteArray entities_payload = vchar64::SerializeEntityLayerChunk(
            state.entityTypes(),
            state.entityLayers());
        write_ok = WriteMetadataChunk(save_file, "ENTY", entities_payload);
        metadata_bytes += 8ULL + static_cast<uint64_t>(entities_payload.size());
    }
    if (write_ok && has_map_color_overrides_chunk) {
        const QByteArray mcol_payload = BuildMapColorOverridesChunkPayload(state);
        write_ok = WriteMetadataChunk(save_file, "MCOL", mcol_payload);
        metadata_bytes += 8ULL + static_cast<uint64_t>(mcol_payload.size());
    }
    if (write_ok && has_flexi_grid_chunk) {
        const QByteArray fgrd_payload = BuildFlexiGridChunkPayload(state);
        write_ok = WriteMetadataChunk(save_file, "FGRD", fgrd_payload);
        metadata_bytes += 8ULL + static_cast<uint64_t>(fgrd_payload.size());
    }
    if (write_ok && has_xopt_chunk) {
        const QByteArray xopt_payload = BuildExtendedExportOptionsChunkPayload(export_props);
        write_ok = WriteMetadataChunk(save_file, "XOPT", xopt_payload);
        metadata_bytes += 8ULL + static_cast<uint64_t>(xopt_payload.size());
    }
    if (write_ok && has_anim_chunk) {
        const QByteArray anim_payload = vchar64::SerializeAnimationChunk(state.animationSet());
        write_ok = WriteMetadataChunk(save_file, "ANIM", anim_payload);
        metadata_bytes += 8ULL + static_cast<uint64_t>(anim_payload.size());
    }
    if (write_ok && has_sprt_chunk) {
        const QByteArray sprt_payload = vchar64::SerializeSpriteBankChunk(state.spriteBank());
        write_ok = WriteMetadataChunk(save_file, "SPRT", sprt_payload);
        metadata_bytes += 8ULL + static_cast<uint64_t>(sprt_payload.size());
    }
    if (write_ok && has_hwp0_chunk) {
        const QByteArray hwp0_payload = vchar64::SerializeHardwareProfileChunk(state.hardwarePlatform());
        write_ok = WriteMetadataChunk(save_file, "HWP0", hwp0_payload);
        metadata_bytes += 8ULL + static_cast<uint64_t>(hwp0_payload.size());
    }
    if (write_ok && has_kmap_chunk) {
        const QByteArray kmap_payload = vchar64::SerializeKeyMapChunk(state.keyMapConfig());
        write_ok = WriteMetadataChunk(save_file, "KMAP", kmap_payload);
        metadata_bytes += 8ULL + static_cast<uint64_t>(kmap_payload.size());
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
        + variable_map_sizes_bytes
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
    if (buffer == nullptr && buffer_size > 0U) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Null buffer passed to saveMaterialsAsm"));
    }

    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open ASM file '%1' for writing: %2")
                .arg(filename, save_file.errorString()));
    }

    const QString clean_label = sanitizeCIdentifier(label);
    const vchar64::AsmDialectSpec& spec = vchar64::GetAsmDialectSpec(dialect);
    QTextStream out(&save_file);
    out << spec.commentPrefix << "Exported using VChar64 v" << EffectiveAppVersion() << "\n";
    out << spec.commentPrefix << "Total bytes: " << buffer_size << "\n";

    std::vector<QString> used_macros;
    bool wrote_macro_header = false;
    for (int id = 0; id < vchar64::MaterialPalette::kMaterialCount; ++id) {
        QString macro = material_palette.macroIdentifier(id);
        if (macro.isEmpty()) {
            continue;
        }
        if (std::find(used_macros.begin(), used_macros.end(), macro) != used_macros.end()) {
            macro += QStringLiteral("_%1").arg(id);
        }
        used_macros.push_back(macro);
        if (!wrote_macro_header) {
            out << spec.commentPrefix << "Material IDs\n";
            wrote_macro_header = true;
        }
        out << vchar64::FormatAsmHexConst(dialect, macro, static_cast<uint32_t>(id), 2) << "\n";
    }
    if (wrote_macro_header) {
        out << "\n";
    }

    out << vchar64::FormatAsmLabel(dialect, clean_label) << "\n";
    std::array<char, 8> hex_buf { };
    constexpr size_t kCols = 16U;
    for (size_t offset = 0U; offset < buffer_size;) {
        out << spec.byteDirective;
        size_t col = 0U;
        for (; col < kCols && offset < buffer_size; ++col, ++offset) {
            if (col != 0U) {
                out << ",";
            }
            out << FormatHexLiteral(false, buffer[offset], hex_buf);
        }
        out << "\t" << spec.commentPrefix << (offset - col) << "\n";
    }
    out << vchar64::FormatAsmDecConst(dialect, clean_label.toUpper() + QStringLiteral("_COUNT"), buffer_size) << "\n";
    out.flush();

    if (out.status() != QTextStream::Ok || save_file.error() != QFileDevice::NoError) {
        const QString err = save_file.errorString();
        save_file.cancelWriting();
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileWriteFailed,
            QStringLiteral("Stream error while writing ASM file '%1': %2").arg(filename, err));
    }
    const qint64 bytes_written = save_file.pos();
    if (!save_file.commit()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileCommitFailed,
            QStringLiteral("Failed to commit ASM file '%1': %2").arg(filename, save_file.errorString()));
    }
    return vchar64::Result<qint64>::ok(bytes_written);
}

vchar64::Result<qint64> StateExport::saveMaterialsC(
    const QString& filename,
    const uint8_t* buffer,
    size_t buffer_size,
    const vchar64::MaterialPalette& material_palette,
    const QString& label)
{
    if (buffer == nullptr && buffer_size > 0U) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Null buffer passed to saveMaterialsC"));
    }

    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open C file '%1' for writing: %2")
                .arg(filename, save_file.errorString()));
    }

    QTextStream out(&save_file);
    out << "/* Exported by VChar64 " << VCHAR64_VERSION << " */\n";
    out << "#include <stdint.h>\n\n";

    std::vector<QString> used_macros;
    bool wrote_macro_header = false;
    for (int id = 0; id < vchar64::MaterialPalette::kMaterialCount; ++id) {
        QString macro = material_palette.macroIdentifier(id);
        if (macro.isEmpty()) {
            continue;
        }
        if (std::find(used_macros.begin(), used_macros.end(), macro) != used_macros.end()) {
            macro += QStringLiteral("_%1").arg(id);
        }
        used_macros.push_back(macro);
        if (!wrote_macro_header) {
            out << "/* Material IDs */\n";
            wrote_macro_header = true;
        }
        out << "#define " << macro << " " << id << "U\n";
    }
    if (wrote_macro_header) {
        out << "\n";
    }

    const QString id_name = sanitizeCIdentifier(label);
    out << "const uint8_t " << id_name << "[" << buffer_size << "] = {\n";
    constexpr size_t kCols = 16U;
    for (size_t offset = 0U; offset < buffer_size; offset += kCols) {
        const size_t row_count = std::min(kCols, buffer_size - offset);
        out << "    ";
        for (size_t i = 0U; i < row_count; ++i) {
            out << "0x" << QString::number(buffer[offset + i], 16).rightJustified(2, QLatin1Char('0'));
            if (offset + i + 1U < buffer_size) {
                out << ", ";
            }
        }
        out << "\n";
    }
    out << "};\n";
    out.flush();

    if (out.status() != QTextStream::Ok || save_file.error() != QFileDevice::NoError) {
        const QString err = save_file.errorString();
        save_file.cancelWriting();
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileWriteFailed,
            QStringLiteral("Stream error while writing C file '%1': %2").arg(filename, err));
    }
    const qint64 bytes_written = save_file.pos();
    if (!save_file.commit()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileCommitFailed,
            QStringLiteral("Failed to commit C file '%1': %2").arg(filename, save_file.errorString()));
    }
    return vchar64::Result<qint64>::ok(bytes_written);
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
    int tile_height_chars)
{
    const vchar64::Result<PreparedKerningExport> prepared_res = PrepareKerningExport(
        table,
        tile_width_chars,
        tile_height_chars);
    if (!prepared_res.isOk()) {
        return vchar64::Result<qint64>::err(prepared_res.error().code, prepared_res.error().detail);
    }

    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open '%1' for kerning ASM export: %2")
                .arg(filename, save_file.errorString()));
    }

    const PreparedKerningExport& prepared = prepared_res.value();
    const vchar64::FontKerningTable& norm = prepared.table;
    const size_t glyph_count = norm.glyphs.size();
    const size_t pair_count = norm.pairs.size();
    const bool index_16 = prepared.index_width_16;
    const bool metric_16 = prepared.metric_width_16;

    QTextStream out(&save_file);
    out << "; Exported using VChar64 v" << EffectiveAppVersion() << "\n";
    out << "; Kerning: " << glyph_count << " glyphs, " << pair_count << " pairs, "
        << tile_width_chars << "x" << tile_height_chars << " chars, tracking "
        << static_cast<unsigned int>(norm.defaultTrackingPx) << " px ("
        << (index_16 ? "16-bit" : "8-bit") << " indices, "
        << (metric_16 ? "16-bit" : "8-bit") << " metrics)\n";

    out << "kerning_header:\n.byte ";
    for (size_t i = 0U; i < 8U; ++i) {
        if (i != 0U) {
            out << ",";
        }
        out << FormatAsmHexByte(prepared.binary[i]);
    }
    out << "\n";

    const size_t metric_cols = metric_16 ? 8U : 16U;
    const char* const metric_directive = metric_16 ? ".word " : ".byte ";

    // Emit unsigned two's-complement hex ($fa or $fffa) so all 6502 assemblers
    // produce bytes identical to serializeKerningBinary().
    out << "kerning_left_margins:\n";
    for (size_t offset = 0U; offset < glyph_count;) {
        out << metric_directive;
        size_t col = 0U;
        for (; col < metric_cols && offset < glyph_count; ++col, ++offset) {
            if (col != 0U) {
                out << ",";
            }
            const int16_t left_margin = norm.glyphs[offset].leftMargin;
            if (metric_16) {
                out << FormatAsmHexWord(static_cast<uint16_t>(left_margin));
            } else {
                out << FormatAsmHexByte(static_cast<uint8_t>(static_cast<int8_t>(left_margin)));
            }
        }
        out << "\t; " << (offset - col) << "\n";
    }

    out << "kerning_advance_widths:\n";
    for (size_t offset = 0U; offset < glyph_count;) {
        out << metric_directive;
        size_t col = 0U;
        for (; col < metric_cols && offset < glyph_count; ++col, ++offset) {
            if (col != 0U) {
                out << ",";
            }
            const uint16_t advance_width = norm.glyphs[offset].advanceWidth;
            if (metric_16) {
                out << FormatAsmHexWord(advance_width);
            } else {
                out << FormatAsmHexByte(static_cast<uint8_t>(advance_width & 0xFFU));
            }
        }
        out << "\t; " << (offset - col) << "\n";
    }

    out << "kerning_pairs:\n";
    if (pair_count == 0U) {
        out << "; (none)\n";
    } else {
        for (const vchar64::KerningPair& pair : norm.pairs) {
            const char32_t left_cp = norm.glyphs[pair.leftTile].codePoint;
            const char32_t right_cp = norm.glyphs[pair.rightTile].codePoint;
            const QString comment = QStringLiteral("; %1 + %2 -> %3 px")
                                        .arg(
                                            FormatKerningTileAnnotation(pair.leftTile, left_cp, false),
                                            FormatKerningTileAnnotation(pair.rightTile, right_cp, false))
                                        .arg(pair.deltaPx);
            if (!index_16 && !metric_16) {
                out << ".byte "
                    << FormatAsmHexByte(static_cast<uint8_t>(pair.leftTile & 0xFFU)) << ","
                    << FormatAsmHexByte(static_cast<uint8_t>(pair.rightTile & 0xFFU)) << ","
                    << FormatAsmHexByte(static_cast<uint8_t>(static_cast<int8_t>(pair.deltaPx)))
                    << " " << comment << "\n";
            } else if (!index_16 && metric_16) {
                out << ".byte "
                    << FormatAsmHexByte(static_cast<uint8_t>(pair.leftTile & 0xFFU)) << ","
                    << FormatAsmHexByte(static_cast<uint8_t>(pair.rightTile & 0xFFU))
                    << " " << comment << "\n";
                out << ".word " << FormatAsmHexWord(static_cast<uint16_t>(pair.deltaPx)) << "\n";
            } else if (index_16 && !metric_16) {
                out << ".word "
                    << FormatAsmHexWord(pair.leftTile) << ","
                    << FormatAsmHexWord(pair.rightTile)
                    << " " << comment << "\n";
                out << ".byte "
                    << FormatAsmHexByte(static_cast<uint8_t>(static_cast<int8_t>(pair.deltaPx)))
                    << "\n";
            } else {
                out << ".word "
                    << FormatAsmHexWord(pair.leftTile) << ","
                    << FormatAsmHexWord(pair.rightTile) << ","
                    << FormatAsmHexWord(static_cast<uint16_t>(pair.deltaPx))
                    << " " << comment << "\n";
            }
        }
    }

    out << "KERNING_GLYPH_COUNT = " << glyph_count << "\n";
    out << "KERNING_PAIR_COUNT = " << pair_count << "\n";
    out.flush();

    if (out.status() != QTextStream::Ok || save_file.error() != QFileDevice::NoError) {
        const QString error_message = save_file.errorString();
        save_file.cancelWriting();
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileWriteFailed,
            QStringLiteral("Stream error while writing kerning ASM file '%1': %2")
                .arg(filename, error_message));
    }

    const qint64 bytes_written = save_file.pos();
    if (!save_file.commit()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileCommitFailed,
            QStringLiteral("Failed to commit kerning ASM file '%1': %2")
                .arg(filename, save_file.errorString()));
    }

    return vchar64::Result<qint64>::ok(bytes_written);
}

vchar64::Result<qint64> StateExport::saveKerningC(
    const QString& filename,
    const vchar64::FontKerningTable& table,
    int tile_width_chars,
    int tile_height_chars)
{
    const vchar64::Result<PreparedKerningExport> prepared_res = PrepareKerningExport(
        table,
        tile_width_chars,
        tile_height_chars);
    if (!prepared_res.isOk()) {
        return vchar64::Result<qint64>::err(prepared_res.error().code, prepared_res.error().detail);
    }

    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open '%1' for kerning C export: %2")
                .arg(filename, save_file.errorString()));
    }

    const PreparedKerningExport& prepared = prepared_res.value();
    const vchar64::FontKerningTable& norm = prepared.table;
    const size_t glyph_count = norm.glyphs.size();
    const size_t pair_count = norm.pairs.size();
    const bool index_16 = prepared.index_width_16;
    const bool metric_16 = prepared.metric_width_16;
    const char* const index_type = index_16 ? "uint16_t" : "uint8_t";
    const char* const margin_type = metric_16 ? "int16_t" : "int8_t";
    const char* const advance_type = metric_16 ? "uint16_t" : "uint8_t";
    const char* const delta_type = metric_16 ? "int16_t" : "int8_t";

    QTextStream out(&save_file);
    out << "/* Exported using VChar64 v" << EffectiveAppVersion() << " */\n";
    out << "/* Kerning: " << glyph_count << " glyphs, " << pair_count << " pairs, "
        << tile_width_chars << "x" << tile_height_chars << " chars, tracking "
        << static_cast<unsigned int>(norm.defaultTrackingPx) << " px ("
        << (index_16 ? "16-bit" : "8-bit") << " indices, "
        << (metric_16 ? "16-bit" : "8-bit") << " metrics) */\n";
    out << "#include <stdint.h>\n\n";

    out << "#define KERNING_GLYPH_COUNT " << glyph_count << "\n";
    out << "#define KERNING_PAIR_COUNT " << pair_count << "\n";
    out << "#define KERNING_DEFAULT_TRACKING " << static_cast<unsigned int>(norm.defaultTrackingPx) << "\n";
    out << "#define KERNING_TILE_WIDTH_CHARS " << tile_width_chars << "\n";
    out << "#define KERNING_TILE_HEIGHT_CHARS " << tile_height_chars << "\n\n";

    out << "const uint8_t kerning_header[8] = {\n    ";
    for (size_t i = 0U; i < 8U; ++i) {
        if (i != 0U) {
            out << ", ";
        }
        out << QStringLiteral("0x%1").arg(static_cast<unsigned int>(prepared.binary[i]), 2, 16, QLatin1Char('0'));
    }
    out << "\n};\n\n";

    constexpr size_t kCColumns = 16U;
    out << "const " << margin_type << " kerning_left_margins[" << glyph_count << "] = {\n";
    for (size_t i = 0U; i < glyph_count; ++i) {
        if ((i % kCColumns) == 0U) {
            out << "    ";
        }
        out << norm.glyphs[i].leftMargin;
        if ((i + 1U) < glyph_count) {
            out << (((i % kCColumns) == (kCColumns - 1U)) ? ",\n" : ", ");
        } else {
            out << "\n";
        }
    }
    out << "};\n\n";

    out << "const " << advance_type << " kerning_advance_widths[" << glyph_count << "] = {\n";
    for (size_t i = 0U; i < glyph_count; ++i) {
        if ((i % kCColumns) == 0U) {
            out << "    ";
        }
        out << norm.glyphs[i].advanceWidth;
        if ((i + 1U) < glyph_count) {
            out << (((i % kCColumns) == (kCColumns - 1U)) ? ",\n" : ", ");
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
        for (size_t i = 0U; i < pair_count; ++i) {
            const vchar64::KerningPair& pair = norm.pairs[i];
            const char32_t left_cp = norm.glyphs[pair.leftTile].codePoint;
            const char32_t right_cp = norm.glyphs[pair.rightTile].codePoint;
            out << "    { " << pair.leftTile << ", " << pair.rightTile << ", " << pair.deltaPx << " }";
            if ((i + 1U) < pair_count) {
                out << ",";
            }
            out << " /* "
                << FormatKerningTileAnnotation(pair.leftTile, left_cp, true)
                << " + "
                << FormatKerningTileAnnotation(pair.rightTile, right_cp, true)
                << " */\n";
        }
        out << "};\n";
    }

    out.flush();

    if (out.status() != QTextStream::Ok || save_file.error() != QFileDevice::NoError) {
        const QString error_message = save_file.errorString();
        save_file.cancelWriting();
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileWriteFailed,
            QStringLiteral("Stream error while writing kerning C file '%1': %2")
                .arg(filename, error_message));
    }

    const qint64 bytes_written = save_file.pos();
    if (!save_file.commit()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileCommitFailed,
            QStringLiteral("Failed to commit kerning C file '%1': %2")
                .arg(filename, save_file.errorString()));
    }

    return vchar64::Result<qint64>::ok(bytes_written);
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
    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open ASM entities file '%1' for writing: %2")
                .arg(filename, save_file.errorString()));
    }

    const QString clean_label = sanitizeCIdentifier(label);
    const vchar64::AsmDialectSpec& spec = vchar64::GetAsmDialectSpec(dialect);
    const std::vector<vchar64::MapEntity> sorted = vchar64::SortEntitiesForExport(
        layer.entities, sort_order, map_size, room_size);
    const bool wide_coords = (map_size.width() > 255 || map_size.height() > 255);

    QTextStream out(&save_file);
    out << spec.commentPrefix << "Exported using VChar64 v" << EffectiveAppVersion() << "\n";
    out << spec.commentPrefix << "Entities: " << sorted.size()
        << ", Trigger Zones: " << layer.zones.size() << "\n";

    std::vector<QString> used_macros;
    std::vector<std::pair<uint8_t, QString>> type_macros;
    if (!types.empty()) {
        out << spec.commentPrefix << "Entity Type IDs\n";
        for (const vchar64::EntityType& t : types) {
            QString macro = t.macroIdentifier();
            if (std::find(used_macros.begin(), used_macros.end(), macro) != used_macros.end()) {
                macro += QStringLiteral("_%1").arg(static_cast<int>(t.typeId));
            }
            used_macros.push_back(macro);
            type_macros.emplace_back(t.typeId, macro);
            out << vchar64::FormatAsmHexConst(dialect, macro, t.typeId, 2) << "\n";
        }
        out << "\n";
    }

    auto macro_for_type = [&type_macros](uint8_t type_id) -> QString {
        for (const auto& [id, macro] : type_macros) {
            if (id == type_id) {
                return macro;
            }
        }
        return QStringLiteral("$%1").arg(QString::number(type_id, 16).rightJustified(2, QLatin1Char('0')));
    };
    auto param_count_for_type = [&types](uint8_t type_id) -> int {
        for (const vchar64::EntityType& t : types) {
            if (t.typeId == type_id) {
                return std::clamp(static_cast<int>(t.paramCount), 0, vchar64::EntityType::kMaxParams);
            }
        }
        return 2;
    };

    out << vchar64::FormatAsmLabel(dialect, clean_label) << "\n";
    for (const vchar64::MapEntity& ent : sorted) {
        if (wide_coords) {
            out << spec.wordDirective
                << "$" << QString::number(ent.x, 16).rightJustified(4, QLatin1Char('0'))
                << ", $" << QString::number(ent.y, 16).rightJustified(4, QLatin1Char('0')) << "\n";
            out << spec.byteDirective << macro_for_type(ent.typeId);
        } else {
            out << spec.byteDirective
                << "$" << QString::number(ent.x & 0xFFU, 16).rightJustified(2, QLatin1Char('0'))
                << ", $" << QString::number(ent.y & 0xFFU, 16).rightJustified(2, QLatin1Char('0'))
                << ", " << macro_for_type(ent.typeId);
        }
        const int pcount = param_count_for_type(ent.typeId);
        for (int p = 0; p < pcount; ++p) {
            out << ", $" << QString::number(ent.params[static_cast<size_t>(p)], 16).rightJustified(2, QLatin1Char('0'));
        }
        out << "\n";
    }
    out << spec.byteDirective << "$ff\t" << spec.commentPrefix << "end sentinel\n";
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
                out << "\t" << spec.commentPrefix << SanitizeTileNameForComment(zone.name, false);
            }
            out << "\n";
        }
        out << vchar64::FormatAsmDecConst(
            dialect, clean_label.toUpper() + QStringLiteral("_ZONES_COUNT"), layer.zones.size())
            << "\n";
    }

    out.flush();
    if (out.status() != QTextStream::Ok || save_file.error() != QFileDevice::NoError) {
        const QString err = save_file.errorString();
        save_file.cancelWriting();
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileWriteFailed,
            QStringLiteral("Stream error while writing ASM entities '%1': %2").arg(filename, err));
    }
    const qint64 written = save_file.pos();
    if (!save_file.commit()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileCommitFailed,
            QStringLiteral("Failed to commit ASM entities '%1': %2").arg(filename, save_file.errorString()));
    }
    return vchar64::Result<qint64>::ok(written);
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
    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open C entities file '%1' for writing: %2")
                .arg(filename, save_file.errorString()));
    }

    const QString clean_label = sanitizeCIdentifier(label);
    const std::vector<vchar64::MapEntity> sorted = vchar64::SortEntitiesForExport(
        layer.entities, sort_order, map_size, room_size);

    QTextStream out(&save_file);
    out << "/* Exported using VChar64 v" << EffectiveAppVersion() << " */\n";
    out << "#include <stdint.h>\n\n";

    std::vector<QString> used_macros;
    std::vector<std::pair<uint8_t, QString>> type_macros;
    for (const vchar64::EntityType& t : types) {
        QString macro = t.macroIdentifier();
        if (std::find(used_macros.begin(), used_macros.end(), macro) != used_macros.end()) {
            macro += QStringLiteral("_%1").arg(static_cast<int>(t.typeId));
        }
        used_macros.push_back(macro);
        type_macros.emplace_back(t.typeId, macro);
        out << "#define " << macro << " " << static_cast<unsigned int>(t.typeId) << "U\n";
    }
    if (!type_macros.empty()) {
        out << "\n";
    }

    auto macro_for_type = [&type_macros](uint8_t type_id) -> QString {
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
        for (size_t i = 0U; i < sorted.size(); ++i) {
            const vchar64::MapEntity& e = sorted[i];
            out << "    { " << e.x << "U, " << e.y << "U, " << macro_for_type(e.typeId)
                << ", { " << static_cast<unsigned int>(e.params[0]) << "U, "
                << static_cast<unsigned int>(e.params[1]) << "U, "
                << static_cast<unsigned int>(e.params[2]) << "U, "
                << static_cast<unsigned int>(e.params[3]) << "U } }";
            if (i + 1U < sorted.size()) {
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
        for (size_t i = 0U; i < layer.zones.size(); ++i) {
            const vchar64::MapTriggerZone& z = layer.zones[i];
            out << "    { " << z.x << "U, " << z.y << "U, " << z.width << "U, " << z.height << "U, "
                << static_cast<unsigned int>(z.tag) << "U }";
            if (i + 1U < layer.zones.size()) {
                out << ",";
            }
            out << "\n";
        }
        out << "};\n";
    }

    out.flush();
    if (out.status() != QTextStream::Ok || save_file.error() != QFileDevice::NoError) {
        const QString err = save_file.errorString();
        save_file.cancelWriting();
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileWriteFailed,
            QStringLiteral("Stream error while writing C entities '%1': %2").arg(filename, err));
    }
    const qint64 written = save_file.pos();
    if (!save_file.commit()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileCommitFailed,
            QStringLiteral("Failed to commit C entities '%1': %2").arg(filename, save_file.errorString()));
    }
    return vchar64::Result<qint64>::ok(written);
}

vchar64::Result<qint64> StateExport::saveJson(const State& state, const QString& filename)
{
    QJsonObject root;
    root.insert(QStringLiteral("version"), 6);
    root.insert(QStringLiteral("generator"), QStringLiteral("VChar64 v") + EffectiveAppVersion());
    root.insert(QStringLiteral("characterMode"), static_cast<int>(state.characterMode()));
    root.insert(QStringLiteral("foregroundColorMode"), static_cast<int>(state.getForegroundColorMode()));
    const vchar64::HardwareProfile& hw_profile = state.hardwareProfile();
    QJsonObject hw_obj;
    hw_obj.insert(QStringLiteral("id"), QString::fromLatin1(hw_profile.cliName));
    hw_obj.insert(QStringLiteral("name"), QString::fromLatin1(hw_profile.displayName));
    hw_obj.insert(QStringLiteral("cpuFamily"), QString::fromLatin1(hw_profile.cpuFamily));
    hw_obj.insert(QStringLiteral("screenColumns"), hw_profile.defaultScreenChars.width());
    hw_obj.insert(QStringLiteral("screenRows"), hw_profile.defaultScreenChars.height());
    hw_obj.insert(QStringLiteral("defaultCharsetSize"), hw_profile.defaultCharsetSize);
    hw_obj.insert(QStringLiteral("nativePaletteSize"), hw_profile.nativePaletteSize);
    hw_obj.insert(QStringLiteral("usesBit7ColorSelect"), hw_profile.usesBit7ColorSelect);
    root.insert(QStringLiteral("hardwareProfile"), hw_obj);

    QJsonObject kmap_obj;
    kmap_obj.insert(QStringLiteral("preset"), static_cast<int>(state.keyMapConfig().preset));
    kmap_obj.insert(QStringLiteral("presetName"), vchar64::KeyMapPresetDisplayName(state.keyMapConfig().preset));
    root.insert(QStringLiteral("keyMap"), kmap_obj);

    QJsonArray base_pens;
    for (int p = 0; p < State::PEN_MAX; ++p) {
        base_pens.append(static_cast<int>(state.basePenColor(p)));
    }
    root.insert(QStringLiteral("penColors"), base_pens);

    const State::TileProperties tile_props = state.tileProperties();
    QJsonObject tile_obj;
    tile_obj.insert(QStringLiteral("width"), tile_props.size.width());
    tile_obj.insert(QStringLiteral("height"), tile_props.size.height());
    tile_obj.insert(QStringLiteral("interleaved"), tile_props.interleaved);
    tile_obj.insert(QStringLiteral("layoutMode"), static_cast<int>(tile_props.layoutMode));
    tile_obj.insert(QStringLiteral("tileCount"), state.maxTiles());
    tile_obj.insert(QStringLiteral("charCount"), state.activeCharCount());
    root.insert(QStringLiteral("tiles"), tile_obj);

    const State::FlexiGridConfig& fg = state.flexiGrid();
    QJsonObject fg_obj;
    fg_obj.insert(QStringLiteral("enabled"), fg.enabled);
    fg_obj.insert(QStringLiteral("roomWidth"), fg.roomSize.width());
    fg_obj.insert(QStringLiteral("roomHeight"), fg.roomSize.height());
    fg_obj.insert(QStringLiteral("showRoomIndices"), fg.showRoomIndices);
    root.insert(QStringLiteral("flexiGrid"), fg_obj);

    const State::CharsetBuffer& cs = state.charset();
    root.insert(
        QStringLiteral("charsetHex"),
        QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(cs.data()), static_cast<qsizetype>(cs.size())).toHex()));

    QJsonArray mat_palette_arr;
    for (int id = 0; id < vchar64::MaterialPalette::kMaterialCount; ++id) {
        QJsonObject entry;
        entry.insert(QStringLiteral("id"), id);
        entry.insert(QStringLiteral("name"), state.materialPalette().nameForId(id));
        entry.insert(QStringLiteral("color"), state.materialPalette().colorForId(id).name(QColor::HexArgb));
        mat_palette_arr.append(entry);
    }
    root.insert(QStringLiteral("materialPalette"), mat_palette_arr);

    QJsonArray ent_types_arr;
    for (const vchar64::EntityType& t : state.entityTypes()) {
        QJsonObject t_obj;
        t_obj.insert(QStringLiteral("id"), static_cast<int>(t.typeId));
        t_obj.insert(QStringLiteral("name"), t.name);
        t_obj.insert(QStringLiteral("macro"), t.macroIdentifier());
        t_obj.insert(QStringLiteral("paramCount"), static_cast<int>(t.paramCount));
        t_obj.insert(QStringLiteral("spriteIndex"), static_cast<int>(t.spriteIndex));
        ent_types_arr.append(t_obj);
    }
    root.insert(QStringLiteral("entityTypes"), ent_types_arr);

    QJsonArray maps_arr;
    for (int m = 0; m < state.getMapCount(); ++m) {
        const QSize sz = state.getMapSize(m);
        QJsonObject map_obj;
        map_obj.insert(QStringLiteral("index"), m);
        map_obj.insert(QStringLiteral("name"), state.getMapName(m));
        map_obj.insert(QStringLiteral("width"), sz.width());
        map_obj.insert(QStringLiteral("height"), sz.height());

        const State::MapColorOverride& ov = state.mapColorOverride(m);
        if (ov.enabled) {
            QJsonArray ov_pens;
            for (int p = 0; p < State::PEN_MAX; ++p) {
                ov_pens.append(static_cast<int>(ov.penColors[static_cast<size_t>(p)]));
            }
            map_obj.insert(QStringLiteral("colorOverride"), ov_pens);
        }

        QJsonArray cells_arr;
        for (const uint16_t tile : state.mapAt(m)) {
            cells_arr.append(static_cast<int>(tile));
        }
        map_obj.insert(QStringLiteral("cells"), cells_arr);

        const vchar64::MapEntityLayer& layer = state.entityLayer(m);
        QJsonArray ents_arr;
        for (const vchar64::MapEntity& e : layer.entities) {
            QJsonObject e_obj;
            e_obj.insert(QStringLiteral("x"), static_cast<int>(e.x));
            e_obj.insert(QStringLiteral("y"), static_cast<int>(e.y));
            e_obj.insert(QStringLiteral("typeId"), static_cast<int>(e.typeId));
            QJsonArray params_arr;
            for (const uint8_t p : e.params) {
                params_arr.append(static_cast<int>(p));
            }
            e_obj.insert(QStringLiteral("params"), params_arr);
            ents_arr.append(e_obj);
        }
        map_obj.insert(QStringLiteral("entities"), ents_arr);

        QJsonArray zones_arr;
        for (const vchar64::MapTriggerZone& z : layer.zones) {
            QJsonObject z_obj;
            z_obj.insert(QStringLiteral("x"), static_cast<int>(z.x));
            z_obj.insert(QStringLiteral("y"), static_cast<int>(z.y));
            z_obj.insert(QStringLiteral("width"), static_cast<int>(z.width));
            z_obj.insert(QStringLiteral("height"), static_cast<int>(z.height));
            z_obj.insert(QStringLiteral("tag"), static_cast<int>(z.tag));
            z_obj.insert(QStringLiteral("name"), z.name);
            zones_arr.append(z_obj);
        }
        map_obj.insert(QStringLiteral("zones"), zones_arr);
        maps_arr.append(map_obj);
    }
    root.insert(QStringLiteral("maps"), maps_arr);

    const vchar64::AnimationSet& anims = state.animationSet();
    QJsonObject anim_obj;
    anim_obj.insert(
        QStringLiteral("videoStandard"),
        anims.videoStandard == vchar64::VideoStandard::kNtsc60Hz
            ? QStringLiteral("NTSC")
            : QStringLiteral("PAL"));
    QJsonArray tile_anims_arr;
    for (const vchar64::TileAnimation& anim : anims.tileAnimations) {
        QJsonObject a_obj;
        a_obj.insert(QStringLiteral("name"), anim.name);
        a_obj.insert(QStringLiteral("sourceTile"), static_cast<int>(anim.sourceTile));
        a_obj.insert(QStringLiteral("pingPong"), anim.pingPong);
        QJsonArray frames_arr;
        for (const vchar64::TileAnimationFrame& fr : anim.frames) {
            QJsonObject f_obj;
            f_obj.insert(QStringLiteral("tileIndex"), static_cast<int>(fr.tileIndex));
            f_obj.insert(QStringLiteral("durationFrames"), static_cast<int>(fr.durationFrames));
            frames_arr.append(f_obj);
        }
        a_obj.insert(QStringLiteral("frames"), frames_arr);
        tile_anims_arr.append(a_obj);
    }
    anim_obj.insert(QStringLiteral("tileAnimations"), tile_anims_arr);
    QJsonArray char_cycles_arr;
    for (const vchar64::CharCycleAnimation& cyc : anims.charCycles) {
        QJsonObject c_obj;
        c_obj.insert(QStringLiteral("name"), cyc.name);
        c_obj.insert(QStringLiteral("charIndex"), static_cast<int>(cyc.charIndex));
        c_obj.insert(QStringLiteral("direction"), static_cast<int>(cyc.direction));
        c_obj.insert(QStringLiteral("intervalFrames"), static_cast<int>(cyc.intervalFrames));
        c_obj.insert(QStringLiteral("multicolor"), cyc.multicolor);
        char_cycles_arr.append(c_obj);
    }
    anim_obj.insert(QStringLiteral("charCycles"), char_cycles_arr);
    root.insert(QStringLiteral("animations"), anim_obj);

    const vchar64::SpriteBank& sbank = state.spriteBank();
    QJsonObject spr_obj;
    spr_obj.insert(QStringLiteral("multicolor0"), static_cast<int>(sbank.multicolor0));
    spr_obj.insert(QStringLiteral("multicolor1"), static_cast<int>(sbank.multicolor1));
    QJsonArray spr_arr;
    for (const vchar64::HardwareSprite& sp : sbank.sprites) {
        QJsonObject sp_obj;
        sp_obj.insert(QStringLiteral("name"), sp.name);
        sp_obj.insert(QStringLiteral("multicolor"), sp.multicolor);
        sp_obj.insert(QStringLiteral("color"), static_cast<int>(sp.color));
        sp_obj.insert(QStringLiteral("overlaySpriteIndex"), static_cast<int>(sp.overlaySpriteIndex));
        sp_obj.insert(
            QStringLiteral("pixelsHex"),
            QString::fromLatin1(
                QByteArray(reinterpret_cast<const char*>(sp.pixels.data()), static_cast<qsizetype>(sp.pixels.size())).toHex()));
        spr_arr.append(sp_obj);
    }
    spr_obj.insert(QStringLiteral("sprites"), spr_arr);
    root.insert(QStringLiteral("sprites"), spr_obj);

    const QByteArray json_bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    return saveRaw(
        filename,
        reinterpret_cast<const uint8_t*>(json_bytes.constData()),
        static_cast<size_t>(json_bytes.size()));
}

vchar64::Result<qint64> StateExport::saveKoala(
    const State& state,
    const QString& filename,
    uint16_t load_address)
{
    std::array<uint8_t, KoalaBitmapData::kBitmapSize> bitmap { };
    std::array<uint8_t, KoalaBitmapData::kScreenRamSize> screen_ram { };
    std::array<uint8_t, KoalaBitmapData::kColorRamSize> color_ram { };
    const uint8_t bg_color = MaskNibble(state.getGlobalColorForPen(State::PEN_BACKGROUND));

    const QSize map_size = state.getMapSize();
    const State::TileProperties tile_props = state.tileProperties();
    const int tw = std::max(1, tile_props.size.width());
    const int th = std::max(1, tile_props.size.height());
    const State::CharsetBuffer& charset = state.charset();
    const State::ForegroundColorMode fg_mode = state.getForegroundColorMode();
    const bool is_bitmap = state.isBitmapMode();

    for (int cy = 0; cy < 25; ++cy) {
        for (int cx = 0; cx < 40; ++cx) {
            const size_t cell_idx = static_cast<size_t>(cy) * 40U + static_cast<size_t>(cx);
            const int tx = cx / tw;
            const int ty = cy / th;
            const int sx = cx % tw;
            const int sy = cy % th;
            if (tx >= map_size.width() || ty >= map_size.height()) {
                screen_ram[cell_idx] = State::kDefaultScreenColor;
                color_ram[cell_idx] = State::TILE_COLORS_DEFAULT;
                continue;
            }
            const QPoint map_coord(tx, ty);
            const int tile_idx = state.getTileIndexFromMap(map_coord);
            const int char_idx = state.getTileCharIndex(tile_idx, sx, sy);
            if (char_idx >= 0 && static_cast<size_t>(char_idx) * 8U + 8U <= charset.size()) {
                std::copy_n(charset.data() + static_cast<size_t>(char_idx) * 8U, 8U, bitmap.data() + cell_idx * 8U);
            }

            if (is_bitmap) {
                uint8_t sc = State::kDefaultScreenColor;
                uint8_t cr = State::TILE_COLORS_DEFAULT;
                if (fg_mode == State::FOREGROUND_COLOR_PER_CHAR) {
                    sc = static_cast<uint8_t>(state.getScreenColorFromMap(map_coord));
                    cr = MaskNibble(state.getColorFromMap(map_coord));
                } else if (fg_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF && char_idx >= 0) {
                    sc = state.getScreenColorForChar(char_idx);
                    cr = MaskNibble(state.getColorForPenForChar(State::PEN_FOREGROUND, char_idx));
                } else if (fg_mode == State::FOREGROUND_COLOR_PER_TILE) {
                    sc = state.getScreenColorForTile(tile_idx);
                    cr = MaskNibble(state.getColorForPen(State::PEN_FOREGROUND, tile_idx));
                } else {
                    const uint8_t hi = MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR1));
                    const uint8_t lo = MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR2));
                    sc = static_cast<uint8_t>((hi << 4U) | lo);
                    cr = MaskNibble(state.getGlobalColorForPen(State::PEN_FOREGROUND));
                }
                screen_ram[cell_idx] = sc;
                color_ram[cell_idx] = cr;
            } else {
                const uint8_t mc1 = MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR1));
                const uint8_t mc2 = MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR2));
                const uint8_t fg = (fg_mode == State::FOREGROUND_COLOR_PER_CHAR)
                    ? MaskNibble(state.getColorFromMap(map_coord))
                    : MaskNibble(state.getColorForPen(State::PEN_FOREGROUND, tile_idx));
                screen_ram[cell_idx] = static_cast<uint8_t>((mc1 << 4U) | mc2);
                color_ram[cell_idx] = static_cast<uint8_t>(fg & 0x07U);
            }
        }
    }

    std::vector<uint8_t> payload;
    payload.reserve(KoalaBitmapData::kBitmapSize + KoalaBitmapData::kScreenRamSize + KoalaBitmapData::kColorRamSize + 1U);
    payload.insert(payload.end(), bitmap.begin(), bitmap.end());
    payload.insert(payload.end(), screen_ram.begin(), screen_ram.end());
    payload.insert(payload.end(), color_ram.begin(), color_ram.end());
    payload.push_back(bg_color);
    return savePRG(filename, payload.data(), payload.size(), load_address);
}

vchar64::Result<qint64> StateExport::saveArtStudio(
    const State& state,
    const QString& filename,
    bool multicolor)
{
    std::array<uint8_t, ArtStudioImageData::kBitmapSize> bitmap { };
    std::array<uint8_t, ArtStudioImageData::kScreenRamSize> screen_ram { };
    std::array<uint8_t, ArtStudioImageData::kColorRamSize> color_ram { };
    const uint8_t bg_color = MaskNibble(state.getGlobalColorForPen(State::PEN_BACKGROUND));

    const QSize map_size = state.getMapSize();
    const State::TileProperties tile_props = state.tileProperties();
    const int tw = std::max(1, tile_props.size.width());
    const int th = std::max(1, tile_props.size.height());
    const State::CharsetBuffer& charset = state.charset();
    const State::ForegroundColorMode fg_mode = state.getForegroundColorMode();
    const bool is_bitmap = state.isBitmapMode();

    for (int cy = 0; cy < 25; ++cy) {
        for (int cx = 0; cx < 40; ++cx) {
            const size_t cell_idx = static_cast<size_t>(cy) * 40U + static_cast<size_t>(cx);
            const int tx = cx / tw;
            const int ty = cy / th;
            const int sx = cx % tw;
            const int sy = cy % th;
            if (tx >= map_size.width() || ty >= map_size.height()) {
                screen_ram[cell_idx] = State::kDefaultScreenColor;
                color_ram[cell_idx] = State::TILE_COLORS_DEFAULT;
                continue;
            }
            const QPoint map_coord(tx, ty);
            const int tile_idx = state.getTileIndexFromMap(map_coord);
            const int char_idx = state.getTileCharIndex(tile_idx, sx, sy);
            if (char_idx >= 0 && static_cast<size_t>(char_idx) * 8U + 8U <= charset.size()) {
                std::copy_n(charset.data() + static_cast<size_t>(char_idx) * 8U, 8U, bitmap.data() + cell_idx * 8U);
            }
            if (is_bitmap) {
                uint8_t sc = State::kDefaultScreenColor;
                uint8_t cr = State::TILE_COLORS_DEFAULT;
                if (fg_mode == State::FOREGROUND_COLOR_PER_CHAR) {
                    sc = static_cast<uint8_t>(state.getScreenColorFromMap(map_coord));
                    cr = MaskNibble(state.getColorFromMap(map_coord));
                } else if (fg_mode == State::FOREGROUND_COLOR_PER_CHAR_DEF && char_idx >= 0) {
                    sc = state.getScreenColorForChar(char_idx);
                    cr = MaskNibble(state.getColorForPenForChar(State::PEN_FOREGROUND, char_idx));
                } else if (fg_mode == State::FOREGROUND_COLOR_PER_TILE) {
                    sc = state.getScreenColorForTile(tile_idx);
                    cr = MaskNibble(state.getColorForPen(State::PEN_FOREGROUND, tile_idx));
                } else {
                    const uint8_t hi = MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR1));
                    const uint8_t lo = MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR2));
                    sc = static_cast<uint8_t>((hi << 4U) | lo);
                    cr = MaskNibble(state.getGlobalColorForPen(State::PEN_FOREGROUND));
                }
                screen_ram[cell_idx] = sc;
                color_ram[cell_idx] = cr;
            } else {
                const uint8_t fg = (fg_mode == State::FOREGROUND_COLOR_PER_CHAR)
                    ? MaskNibble(state.getColorFromMap(map_coord))
                    : MaskNibble(state.getColorForPen(State::PEN_FOREGROUND, tile_idx));
                screen_ram[cell_idx] = static_cast<uint8_t>((fg << 4U) | bg_color);
                color_ram[cell_idx] = fg;
            }
        }
    }

    std::vector<uint8_t> payload;
    if (multicolor) {
        // Advanced Art Studio (.ocp): 8000B bitmap + 1000B screen + 1B border + 1B bg + 14B zeroed + 1000B color RAM = 10,016B (+ 2B PRG addr = 10,018B).
        payload.reserve(10016U);
        payload.insert(payload.end(), bitmap.begin(), bitmap.end());
        payload.insert(payload.end(), screen_ram.begin(), screen_ram.end());
        payload.push_back(bg_color);
        payload.push_back(bg_color);
        payload.insert(payload.end(), 14U, 0U);
        payload.insert(payload.end(), color_ram.begin(), color_ram.end());
    } else {
        // OCP Art Studio Hi-Res (.art): 8000B bitmap + 1000B screen + 7B trailer (border, bg, 5 zero bytes) = 9,007B (+ 2B PRG addr = 9,009B).
        payload.reserve(9007U);
        payload.insert(payload.end(), bitmap.begin(), bitmap.end());
        payload.insert(payload.end(), screen_ram.begin(), screen_ram.end());
        payload.push_back(bg_color);
        payload.push_back(bg_color);
        payload.insert(payload.end(), 5U, 0U);
    }
    return savePRG(filename, payload.data(), payload.size(), 0x2000U);
}

vchar64::Result<qint64> StateExport::saveCTM9(const State& state, const QString& filename)
{
    const int num_chars = state.activeCharCount();
    const int num_tiles = state.maxTiles();
    const State::TileProperties tile_props = state.tileProperties();
    const int tile_w = std::max(1, tile_props.size.width());
    const int tile_h = std::max(1, tile_props.size.height());
    const QSize map_size = state.getMapSize();
    const bool is_bitmap = state.isBitmapMode();
    const bool is_bitmap_mc = (state.characterMode() == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    const bool has_tile_system = state.isArbitraryTileLayout()
        || (tile_w > 1)
        || (tile_h > 1)
        || state.hasNonDefaultTileTags()
        || state.hasNonDefaultTileNames();

    uint8_t color_method = 0U;
    if (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_TILE && has_tile_system) {
        color_method = 1U;
    } else if (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
        color_method = 2U;
    }

    StateImport::CTMHeader9 header { };
    header.id[0] = 'C';
    header.id[1] = 'T';
    header.id[2] = 'M';
    header.version = 9U;
    header.display_mode = static_cast<uint8_t>(state.characterMode());
    header.color_method = color_method;
    header.keymap_and_flags = has_tile_system ? 0x01U : 0x00U;
    const State::FlexiGridConfig& fg = state.flexiGrid();
    header.flexi_grid_width = qToLittleEndian<quint16>(static_cast<quint16>(std::clamp(fg.roomSize.width(), 1, State::kMaxMapDim)));
    header.flexi_grid_height = qToLittleEndian<quint16>(static_cast<quint16>(std::clamp(fg.roomSize.height(), 1, State::kMaxMapDim)));
    header.flexi_grid_config = fg.enabled ? 0x80U : 0x00U;
    header.bg_colors[0] = MaskNibble(state.getGlobalColorForPen(State::PEN_BACKGROUND));
    header.bg_colors[1] = MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR1));
    header.bg_colors[2] = MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR2));
    header.bg_colors[3] = MaskNibble(state.getGlobalColorForPen(State::PEN_BACKGROUND3));
    header.proj_colors[0] = MaskNibble(state.getGlobalColorForPen(State::PEN_FOREGROUND));
    header.proj_colors[1] = MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR2));
    header.proj_colors[2] = MaskNibble(state.getGlobalColorForPen(State::PEN_MULTICOLOR1));

    QSaveFile save_file(filename);
    if (!save_file.open(QIODevice::WriteOnly)) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open CTM v9 file '%1' for writing: %2")
                .arg(filename, save_file.errorString()));
    }

    uint8_t block_index = 0U;
    auto write_marker = [&]() -> bool {
        const std::array<uint8_t, 2> marker { 0xDAU, static_cast<uint8_t>(0xB0U + (block_index++)) };
        return WriteAllBytes(save_file, marker.data(), marker.size());
    };

    bool write_ok = WriteAllBytes(save_file, &header, sizeof(header));

    // Block 0: Charset data.
    if (write_ok) {
        std::array<uint8_t, 2> count_le { };
        qToLittleEndian<quint16>(static_cast<quint16>(std::max(1, num_chars) - 1), count_le.data());
        write_ok = write_marker()
            && WriteAllBytes(save_file, count_le.data(), 2U)
            && WriteAllBytes(save_file, state.charset().data(), static_cast<size_t>(num_chars) * 8U);
    }

    // Block 1: Charset materials (num_chars bytes, 4-bit).
    if (write_ok) {
        std::vector<uint8_t> mats(static_cast<size_t>(num_chars), 0U);
        for (int c = 0; c < num_chars; ++c) {
            mats[static_cast<size_t>(c)] = static_cast<uint8_t>(state.getCharMaterial(c) & State::kMaxCharMaterial);
        }
        write_ok = write_marker() && WriteAllBytes(save_file, mats.data(), mats.size());
    }

    // Optional Block: Charset colours (color_method == 2).
    if (write_ok && color_method == 2U) {
        write_ok = write_marker();
        if (write_ok) {
            if (is_bitmap) {
                std::vector<uint8_t> buf;
                buf.reserve(static_cast<size_t>(num_chars) * (is_bitmap_mc ? 3U : 2U));
                for (int c = 0; c < num_chars; ++c) {
                    const uint8_t sc = state.getScreenColorForChar(c);
                    const uint8_t vmx_hi = static_cast<uint8_t>((sc >> 4U) & 0x0FU);
                    const uint8_t vmx_lo = static_cast<uint8_t>(sc & 0x0FU);
                    const uint8_t cmx_lo = MaskNibble(state.getColorForPenForChar(State::PEN_FOREGROUND, c));
                    if (is_bitmap_mc) {
                        buf.push_back(cmx_lo);
                        buf.push_back(vmx_lo);
                        buf.push_back(vmx_hi);
                    } else {
                        buf.push_back(vmx_lo);
                        buf.push_back(vmx_hi);
                    }
                }
                write_ok = WriteAllBytes(save_file, buf.data(), buf.size());
            } else {
                std::vector<uint8_t> buf(static_cast<size_t>(num_chars), 0U);
                for (int c = 0; c < num_chars; ++c) {
                    buf[static_cast<size_t>(c)] = MaskNibble(
                        state.getColorForPenForChar(State::PEN_FOREGROUND, c));
                }
                write_ok = WriteAllBytes(save_file, buf.data(), buf.size());
            }
        }
    }

    // Optional Tile System blocks.
    if (write_ok && has_tile_system) {
        std::array<uint8_t, 4> tile_hdr { };
        qToLittleEndian<quint16>(static_cast<quint16>(std::max(1, num_tiles) - 1), tile_hdr.data());
        tile_hdr[2] = static_cast<uint8_t>(tile_w);
        tile_hdr[3] = static_cast<uint8_t>(tile_h);
        std::vector<uint16_t> tile_cells;
        tile_cells.reserve(static_cast<size_t>(num_tiles) * static_cast<size_t>(tile_w) * static_cast<size_t>(tile_h));
        for (int t = 0; t < num_tiles; ++t) {
            for (int sy = 0; sy < tile_h; ++sy) {
                for (int sx = 0; sx < tile_w; ++sx) {
                    const int c = state.getTileCharIndex(t, sx, sy);
                    tile_cells.push_back(static_cast<uint16_t>(std::clamp(c, 0, std::max(0, num_chars - 1))));
                }
            }
        }
        write_ok = write_marker()
            && WriteAllBytes(save_file, tile_hdr.data(), tile_hdr.size())
            && WriteLittleEndianWords(save_file, tile_cells.data(), tile_cells.size());

        if (write_ok && color_method == 1U) {
            write_ok = write_marker();
            if (write_ok) {
                if (is_bitmap) {
                    std::vector<uint8_t> buf;
                    buf.reserve(static_cast<size_t>(num_tiles) * (is_bitmap_mc ? 3U : 2U));
                    for (int t = 0; t < num_tiles; ++t) {
                        const uint8_t sc = state.getScreenColorForTile(t);
                        const uint8_t vmx_hi = static_cast<uint8_t>((sc >> 4U) & 0x0FU);
                        const uint8_t vmx_lo = static_cast<uint8_t>(sc & 0x0FU);
                        const uint8_t cmx_lo = MaskNibble(state.getColorForPen(State::PEN_FOREGROUND, t));
                        if (is_bitmap_mc) {
                            buf.push_back(cmx_lo);
                            buf.push_back(vmx_lo);
                            buf.push_back(vmx_hi);
                        } else {
                            buf.push_back(vmx_lo);
                            buf.push_back(vmx_hi);
                        }
                    }
                    write_ok = WriteAllBytes(save_file, buf.data(), buf.size());
                } else {
                    std::vector<uint8_t> buf(static_cast<size_t>(num_tiles), 0U);
                    for (int t = 0; t < num_tiles; ++t) {
                        buf[static_cast<size_t>(t)] = MaskNibble(
                            state.getColorForPen(State::PEN_FOREGROUND, t));
                    }
                    write_ok = WriteAllBytes(save_file, buf.data(), buf.size());
                }
            }
        }

        // Tile tags block.
        if (write_ok) {
            std::vector<uint8_t> tags(static_cast<size_t>(num_tiles), 0U);
            for (int t = 0; t < num_tiles; ++t) {
                tags[static_cast<size_t>(t)] = state.getTileTag(t);
            }
            write_ok = write_marker() && WriteAllBytes(save_file, tags.data(), tags.size());
        }

        // Tile names block (num_tiles NUL-terminated ASCII strings).
        if (write_ok) {
            QByteArray names_buf;
            for (int t = 0; t < num_tiles; ++t) {
                const QByteArray ascii = State::sanitizeTileName(state.getTileName(t)).toLatin1();
                names_buf.append(ascii);
                names_buf.append('\0');
            }
            write_ok = write_marker()
                && WriteAllBytes(save_file, names_buf.constData(), static_cast<size_t>(names_buf.size()));
        }
    }

    // Final Block: Active Map data (16-bit LE width, height, cells).
    if (write_ok) {
        std::array<uint8_t, 4> map_hdr { };
        qToLittleEndian<quint16>(static_cast<quint16>(map_size.width()), map_hdr.data());
        qToLittleEndian<quint16>(static_cast<quint16>(map_size.height()), map_hdr.data() + 2);
        const State::MapBuffer& active_map = state.map();
        write_ok = write_marker()
            && WriteAllBytes(save_file, map_hdr.data(), map_hdr.size())
            && WriteLittleEndianWords(save_file, active_map.data(), active_map.size());
    }

    if (!write_ok) {
        const QString err = save_file.errorString();
        save_file.cancelWriting();
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileWriteFailed,
            QStringLiteral("Failed while writing CTM v9 file '%1': %2").arg(filename, err));
    }
    const qint64 written = save_file.pos();
    if (!save_file.commit()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::FileCommitFailed,
            QStringLiteral("Failed to commit CTM v9 file '%1': %2").arg(filename, save_file.errorString()));
    }
    return vchar64::Result<qint64>::ok(written);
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

        const QString ext = (format == State::EXPORT_FORMAT_ASM) ? QStringLiteral(".asm") : QStringLiteral(".c");
        const QString staged_base = temp_dir.filePath(QStringLiteral("bundle") + ext);
        State::ExportProperties unbundled = properties;
        unbundled.bundleSingleFile = false;

        // Track filenames in deterministic section order by running the unbundled export into temp_dir.
        const State::ExportProperties saved_props = state.exportProperties();
        const QString saved_exported = state.getExportedFilename();
        const vchar64::Result<void> staged_status = exportProjectAssets(state, staged_base, unbundled, format);
        state.setExportPropertiesDirect(saved_props);
        state.setExportedFilenameDirect(saved_exported);
        if (!staged_status.isOk()) {
            return staged_status;
        }

        // Collect generated files in stable alphabetical order inside temp_dir and merge cleanly.
        const QDir dir(temp_dir.path());
        const QStringList generated_files = dir.entryList(QDir::Files, QDir::Name);
        QSaveFile out_file(filename);
        if (!out_file.open(QIODevice::WriteOnly | QIODevice::Text)) {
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

        for (const QString& part_name : generated_files) {
            QFile part_file(dir.filePath(part_name));
            if (!part_file.open(QIODevice::ReadOnly | QIODevice::Text)) {
                continue;
            }
            QString text = QString::fromUtf8(part_file.readAll());
            if (format == State::EXPORT_FORMAT_C) {
                text.replace(QStringLiteral("#include <stdint.h>\n"), QString());
            }
            out << text << "\n";
        }
        out.flush();
        if (out.status() != QTextStream::Ok || out_file.error() != QFileDevice::NoError) {
            const QString err = out_file.errorString();
            out_file.cancelWriting();
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::FileWriteFailed,
                QStringLiteral("Stream error while writing bundled export '%1': %2").arg(filename, err));
        }
        if (!out_file.commit()) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::FileCommitFailed,
                QStringLiteral("Failed to commit bundled export '%1': %2").arg(filename, out_file.errorString()));
        }

        state.setExportedFilenameDirect(filename);
        State::ExportProperties updated_props = properties;
        updated_props.format = format;
        state.setExportProperties(updated_props);
        return vchar64::Result<void>::ok();
    }

    if ((properties.features & State::EXPORT_FEATURE_CHARSET) != 0U) {
        const vchar64::Result<void> status = WriteSection8(
            format,
            State::filenameFixSuffix(filename, State::EXPORT_FEATURE_CHARSET),
            state.charset().data(),
            state.exportCharsetByteCount(properties),
            QStringLiteral("charset"),
            properties.addresses[0],
            properties.asmDialect);
        if (!status.isOk()) {
            return status;
        }
    }

    if ((properties.features & State::EXPORT_FEATURE_MAP) != 0U) {
        const bool use_16bit_map = (properties.mapWidth == State::MapExportWidth::k16Bit)
            || (properties.mapWidth == State::MapExportWidth::kAuto && state.maxTiles() > 256);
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
    }

    if ((properties.features & State::EXPORT_FEATURE_COLORS) != 0U) {
        vchar64::Result<void> status = vchar64::Result<void>::ok();
        if (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
            const size_t char_color_count = static_cast<size_t>(state.activeCharCount());
            const State::CharColorsBuffer& char_colors = state.charColors();
            std::vector<uint8_t> char_color_bytes(char_color_count, State::TILE_COLORS_DEFAULT);
            const size_t copy_count = std::min(char_color_count, char_colors.size());
            for (size_t i = 0U; i < copy_count; ++i) {
                char_color_bytes[i] = static_cast<uint8_t>(char_colors[i] & 0x0FU);
            }
            status = WriteSection8(
                format,
                State::filenameFixSuffix(filename, State::EXPORT_FEATURE_COLORS),
                char_color_bytes.data(),
                char_color_bytes.size(),
                QStringLiteral("colors"),
                properties.addresses[2],
                properties.asmDialect);
        } else {
            status = WriteSection8(
                format,
                State::filenameFixSuffix(filename, State::EXPORT_FEATURE_COLORS),
                state.tileColors().data(),
                state.exportTileColorsByteCount(),
                QStringLiteral("colors"),
                properties.addresses[2],
                properties.asmDialect);
        }
        if (!status.isOk()) {
            return status;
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
        const bool use_16bit_tiles = (state.activeCharCount() > 256);
        std::vector<uint16_t> tiles_words;
        if (state.isArbitraryTileLayout()) {
            tiles_words = state.tileTable();
        } else {
            const State::TileProperties tile_props = state.tileProperties();
            const int tile_width = std::max(1, tile_props.size.width());
            const int tile_height = std::max(1, tile_props.size.height());
            const int num_tiles = std::max(1, state.maxTiles());
            const int active_chars = state.activeCharCount();
            tiles_words.resize(
                static_cast<size_t>(num_tiles) * static_cast<size_t>(tile_width) * static_cast<size_t>(tile_height),
                uint16_t { 0U });
            size_t dst_idx = 0U;
            for (int tile_idx = 0; tile_idx < num_tiles; ++tile_idx) {
                for (int sub_y = 0; sub_y < tile_height; ++sub_y) {
                    for (int sub_x = 0; sub_x < tile_width; ++sub_x) {
                        const int char_idx = state.getTileCharIndex(tile_idx, sub_x, sub_y);
                        tiles_words[dst_idx++] = (char_idx >= 0 && char_idx < active_chars)
                            ? static_cast<uint16_t>(char_idx)
                            : uint16_t { 0U };
                    }
                }
            }
        }

        const State::TileProperties tile_props = state.tileProperties();
        const size_t tile_area = static_cast<size_t>(std::max(1, tile_props.size.width()))
            * static_cast<size_t>(std::max(1, tile_props.size.height()));
        const QString tiles_filename = State::filenameFixSuffix(filename, State::EXPORT_FEATURE_TILES);
        const bool emit_named_comments = state.hasNonDefaultTileNames()
            && (format == State::EXPORT_FORMAT_ASM || format == State::EXPORT_FORMAT_C);

        vchar64::Result<void> status = vchar64::Result<void>::ok();
        if (use_16bit_tiles) {
            if (emit_named_comments && format == State::EXPORT_FORMAT_ASM) {
                status = ToVoidResult(saveTilesAsm16(
                    tiles_filename,
                    tiles_words.data(),
                    tiles_words.size(),
                    tile_area,
                    state.tileNames(),
                    QStringLiteral("tiles"),
                    properties.asmDialect));
            } else if (emit_named_comments && format == State::EXPORT_FORMAT_C) {
                status = ToVoidResult(saveTilesC16(
                    tiles_filename,
                    tiles_words.data(),
                    tiles_words.size(),
                    tile_area,
                    state.tileNames(),
                    QStringLiteral("tiles")));
            } else {
                status = WriteSection16(
                    format,
                    tiles_filename,
                    tiles_words.data(),
                    tiles_words.size(),
                    QStringLiteral("tiles"),
                    properties.addresses[3],
                    properties.asmDialect);
            }
        } else {
            std::vector<uint8_t> tiles_bytes(tiles_words.size(), 0U);
            for (size_t i = 0U; i < tiles_words.size(); ++i) {
                tiles_bytes[i] = static_cast<uint8_t>(tiles_words[i] & 0xFFU);
            }
            if (emit_named_comments && format == State::EXPORT_FORMAT_ASM) {
                status = ToVoidResult(saveTilesAsm(
                    tiles_filename,
                    tiles_bytes.data(),
                    tiles_bytes.size(),
                    tile_area,
                    state.tileNames(),
                    QStringLiteral("tiles"),
                    properties.asmDialect));
            } else if (emit_named_comments && format == State::EXPORT_FORMAT_C) {
                status = ToVoidResult(saveTilesC(
                    tiles_filename,
                    tiles_bytes.data(),
                    tiles_bytes.size(),
                    tile_area,
                    state.tileNames(),
                    QStringLiteral("tiles")));
            } else {
                status = WriteSection8(
                    format,
                    tiles_filename,
                    tiles_bytes.data(),
                    tiles_bytes.size(),
                    QStringLiteral("tiles"),
                    properties.addresses[3],
                    properties.asmDialect);
            }
        }
        if (!status.isOk()) {
            return status;
        }
    }

    if ((properties.features & State::EXPORT_FEATURE_SCREEN_COLORS) != 0U) {
        vchar64::Result<void> status = vchar64::Result<void>::ok();
        if (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR
            && !state.screenColorMaps().empty()) {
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
        } else if (state.getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
            const State::CharScreenColorsBuffer& char_screen_colors = state.charScreenColors();
            const size_t screen_colors_count = static_cast<size_t>(state.activeCharCount());
            std::vector<uint8_t> screen_colors_bytes(screen_colors_count, State::kDefaultScreenColor);
            const size_t copy_count = std::min(screen_colors_count, char_screen_colors.size());
            std::copy_n(char_screen_colors.begin(), copy_count, screen_colors_bytes.begin());
            status = WriteSection8(
                format,
                State::filenameFixSuffix(filename, State::EXPORT_FEATURE_SCREEN_COLORS),
                screen_colors_bytes.data(),
                screen_colors_bytes.size(),
                QStringLiteral("screen_colors"),
                properties.addresses[4],
                properties.asmDialect);
        } else {
            const State::TileScreenColorsBuffer& tile_screen_colors = state.tileScreenColors();
            const size_t screen_colors_count = state.exportTileColorsByteCount();
            std::vector<uint8_t> screen_colors_bytes(screen_colors_count, State::kDefaultScreenColor);
            const size_t copy_count = std::min(screen_colors_count, tile_screen_colors.size());
            std::copy_n(tile_screen_colors.begin(), copy_count, screen_colors_bytes.begin());
            status = WriteSection8(
                format,
                State::filenameFixSuffix(filename, State::EXPORT_FEATURE_SCREEN_COLORS),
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

    if ((properties.features & State::EXPORT_FEATURE_CHAR_MATERIALS) != 0U) {
        const size_t char_count = static_cast<size_t>(state.activeCharCount());
        std::vector<uint8_t> materials_bytes(char_count, 0U);
        for (size_t i = 0U; i < char_count; ++i) {
            materials_bytes[i] = static_cast<uint8_t>(
                state.getCharMaterial(static_cast<int>(i)) & State::kMaxCharMaterial);
        }
        const QString mat_filename = State::filenameFixSuffix(
            filename,
            State::EXPORT_FEATURE_CHAR_MATERIALS);
        vchar64::Result<void> status = vchar64::Result<void>::ok();
        if (format == State::EXPORT_FORMAT_ASM && state.materialPalette().hasAnyNamedMaterial()) {
            status = ToVoidResult(saveMaterialsAsm(
                mat_filename,
                materials_bytes.data(),
                materials_bytes.size(),
                state.materialPalette(),
                QStringLiteral("materials"),
                properties.asmDialect));
        } else if (format == State::EXPORT_FORMAT_C && state.materialPalette().hasAnyNamedMaterial()) {
            status = ToVoidResult(saveMaterialsC(
                mat_filename,
                materials_bytes.data(),
                materials_bytes.size(),
                state.materialPalette(),
                QStringLiteral("materials")));
        } else {
            status = WriteSection8(
                format,
                mat_filename,
                materials_bytes.data(),
                materials_bytes.size(),
                QStringLiteral("materials"),
                properties.addresses[6],
                properties.asmDialect);
        }
        if (!status.isOk()) {
            return status;
        }
    }

    if ((properties.features & State::EXPORT_FEATURE_TILE_TAGS) != 0U) {
        const size_t tile_count = static_cast<size_t>(state.maxTiles());
        std::vector<uint8_t> tags_bytes(tile_count, 0U);
        for (size_t i = 0U; i < tile_count; ++i) {
            tags_bytes[i] = state.getTileTag(static_cast<int>(i));
        }
        const vchar64::Result<void> status = WriteSection8(
            format,
            State::filenameFixSuffix(filename, State::EXPORT_FEATURE_TILE_TAGS),
            tags_bytes.data(),
            tags_bytes.size(),
            QStringLiteral("tile_tags"),
            properties.addresses[7],
            properties.asmDialect);
        if (!status.isOk()) {
            return status;
        }
    }

    if ((properties.features & State::EXPORT_FEATURE_ENTITIES) != 0U) {
        const int map_count = state.getMapCount();
        const bool current_only = (map_count <= 1)
            || ((properties.features & State::EXPORT_FEATURE_CURRENT_MAP_ONLY) != 0U);
        const int start_map = current_only ? state.getMapIndex() : 0;
        const int end_map = current_only ? (state.getMapIndex() + 1) : map_count;

        for (int m = start_map; m < end_map; ++m) {
            const QString target_file = current_only
                ? State::filenameFixSuffix(filename, State::EXPORT_FEATURE_ENTITIES)
                : State::mapFilenameFixSuffix(filename, m, map_count, State::EXPORT_FEATURE_ENTITIES);
            const QString target_label = current_only
                ? QStringLiteral("entities")
                : MapExportLabel(m, map_count, QLatin1String("entities"));
            vchar64::Result<qint64> ent_res = vchar64::Result<qint64>::err(
                vchar64::ErrorCode::InvalidExportFormat,
                QStringLiteral("Unknown export format"));
            switch (format) {
            case State::EXPORT_FORMAT_RAW:
                ent_res = saveEntitiesRaw(
                    target_file,
                    state.entityLayer(m),
                    state.entityTypes(),
                    state.getMapSize(m),
                    state.flexiGrid().roomSize,
                    properties.entitySortOrder);
                break;
            case State::EXPORT_FORMAT_PRG:
                ent_res = saveEntitiesPRG(
                    target_file,
                    state.entityLayer(m),
                    state.entityTypes(),
                    state.getMapSize(m),
                    state.flexiGrid().roomSize,
                    properties.entitySortOrder,
                    properties.entitiesAddress);
                break;
            case State::EXPORT_FORMAT_ASM:
                ent_res = saveEntitiesAsm(
                    target_file,
                    state.entityLayer(m),
                    state.entityTypes(),
                    state.getMapSize(m),
                    state.flexiGrid().roomSize,
                    properties.entitySortOrder,
                    target_label,
                    properties.asmDialect);
                break;
            case State::EXPORT_FORMAT_C:
                ent_res = saveEntitiesC(
                    target_file,
                    state.entityLayer(m),
                    state.entityTypes(),
                    state.getMapSize(m),
                    state.flexiGrid().roomSize,
                    properties.entitySortOrder,
                    target_label);
                break;
            }
            const vchar64::Result<void> status = ToVoidResult(ent_res);
            if (!status.isOk()) {
                return status;
            }
        }
    }

    if ((properties.features & State::EXPORT_FEATURE_KERNING) != 0U) {
        const QString kerning_filename = State::filenameFixSuffix(
            filename,
            State::EXPORT_FEATURE_KERNING);
        const State::TileProperties tile_props = state.tileProperties();
        const int tile_width_chars = tile_props.size.width();
        const int tile_height_chars = tile_props.size.height();
        vchar64::Result<qint64> kerning_result = vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidExportFormat,
            QStringLiteral("Unknown export format"));
        switch (format) {
        case State::EXPORT_FORMAT_RAW:
            kerning_result = saveKerningRaw(
                kerning_filename,
                state.fontKerning(),
                tile_width_chars,
                tile_height_chars);
            break;
        case State::EXPORT_FORMAT_PRG:
            kerning_result = saveKerningPRG(
                kerning_filename,
                state.fontKerning(),
                tile_width_chars,
                tile_height_chars,
                properties.addresses[5]);
            break;
        case State::EXPORT_FORMAT_ASM:
            kerning_result = saveKerningAsm(
                kerning_filename,
                state.fontKerning(),
                tile_width_chars,
                tile_height_chars);
            break;
        case State::EXPORT_FORMAT_C:
            kerning_result = saveKerningC(
                kerning_filename,
                state.fontKerning(),
                tile_width_chars,
                tile_height_chars);
            break;
        }
        const vchar64::Result<void> status = ToVoidResult(kerning_result);
        if (!status.isOk()) {
            return status;
        }
    }

    state.setExportedFilenameDirect(filename);
    State::ExportProperties updated_props = properties;
    updated_props.format = format;
    state.setExportProperties(updated_props);
    return vchar64::Result<void>::ok();
}

vchar64::Result<qint64> StateExport::saveSpritesRaw(
    const vchar64::SpriteBank& bank,
    const QString& filename)
{
    if (bank.sprites.empty()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Sprite bank contains no sprites to export"));
    }
    const std::vector<uint8_t> packed = vchar64::PackSpritesAligned64(bank);
    return saveRaw(filename, packed.data(), packed.size());
}

vchar64::Result<qint64> StateExport::saveSpritesPRG(
    const vchar64::SpriteBank& bank,
    const QString& filename,
    uint16_t address)
{
    if (bank.sprites.empty()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Sprite bank contains no sprites to export"));
    }
    const std::vector<uint8_t> packed = vchar64::PackSpritesAligned64(bank);
    return savePRG(filename, packed.data(), packed.size(), address);
}

vchar64::Result<qint64> StateExport::saveSpritesAsm(
    const vchar64::SpriteBank& bank,
    const QString& filename,
    const QString& label,
    vchar64::AsmDialect dialect)
{
    if (bank.sprites.empty()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Sprite bank contains no sprites to export"));
    }
    const QString text = vchar64::FormatSpritesAsm(bank, sanitizeCIdentifier(label), dialect);
    const QByteArray utf8 = text.toUtf8();
    return saveRaw(
        filename,
        reinterpret_cast<const uint8_t*>(utf8.constData()),
        static_cast<size_t>(utf8.size()));
}

vchar64::Result<qint64> StateExport::saveSpritesC(
    const vchar64::SpriteBank& bank,
    const QString& filename,
    const QString& label)
{
    if (bank.sprites.empty()) {
        return vchar64::Result<qint64>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("Sprite bank contains no sprites to export"));
    }
    const QString text = vchar64::FormatSpritesC(bank, sanitizeCIdentifier(label));
    const QByteArray utf8 = text.toUtf8();
    return saveRaw(
        filename,
        reinterpret_cast<const uint8_t*>(utf8.constData()),
        static_cast<size_t>(utf8.size()));
}
