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

// Project open, save, export orchestration, and export filename-suffix helpers
// for `State` (`vchar64_core`).

#include "state.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QImage>
#include <QLatin1Char>
#include <QLatin1StringView>
#include <QString>
#include <QStringList>
#include <QStringView>
#include <QUndoStack>
#include <QtGlobal>

#include "core/documentimagerenderer.h"
#include "core/fontkerning.h"
#include "core/result.h"
#include "fileutils.h"
#include "stateexport.h"
#include "stateimport.h"

namespace {

enum class ImportedFileType {
    kVChar64,
    kPrg,
    kRaw,
    kCtm,
};

constexpr QLatin1StringView kCharsetSuffix("-charset");
constexpr QLatin1StringView kMapSuffix("-map");
constexpr QLatin1StringView kColorsSuffix("-colors");
constexpr QLatin1StringView kCharColorsSuffix("-char-colors");
constexpr QLatin1StringView kTilesSuffix("-tiles");
constexpr QLatin1StringView kScreenColorsSuffix("-screen-colors");
constexpr QLatin1StringView kKerningSuffix("-kerning");
constexpr QLatin1StringView kMaterialsSuffix("-materials");
constexpr QLatin1StringView kTileTagsSuffix("-tile-tags");
constexpr QLatin1StringView kEntitiesSuffix("-entities");

// Returns `filename` with "-charset", "-map", "-colors", "-char-colors",
// "-tiles", "-screen-colors", "-kerning", "-materials", "-tile-tags",
// "-entities", or zero-padded multi-map variants ("-map01..255",
// "-char-colors01..255", "-screen-colors01..255", "-entities01..255") inserted
// before the file extension. Preserves multi-dot stems, "/" root paths,
// extensionless files inside dotted directories, and non-map trailing digits
// (e.g., "level01") or "-char" stems (e.g., "my-char.raw").
[[nodiscard]] QString BuildSuffixedFilename(
    const QString& filename,
    State::ExportFeature suffix,
    int map_index,
    int map_count)
{
    const QFileInfo info(filename);
    const QString extension = info.suffix();
    const QString directory_path = info.path();
    QString base_name = State::stripExportSuffix(info.completeBaseName());

    if (suffix == State::EXPORT_FEATURE_CHARSET) {
        base_name.append(kCharsetSuffix);
    } else if (suffix == State::EXPORT_FEATURE_MAP) {
        base_name.append(kMapSuffix);
        if (map_count > 1 && map_index >= 0) {
            base_name.append(QStringLiteral("%1").arg(map_index + 1, 2, 10, QLatin1Char('0')));
        }
    } else if (suffix == State::EXPORT_FEATURE_CHAR_COLORS) {
        base_name.append(kCharColorsSuffix);
        if (map_count > 1 && map_index >= 0) {
            base_name.append(QStringLiteral("%1").arg(map_index + 1, 2, 10, QLatin1Char('0')));
        }
    } else if (suffix == State::EXPORT_FEATURE_SCREEN_COLORS) {
        base_name.append(kScreenColorsSuffix);
        if (map_count > 1 && map_index >= 0) {
            base_name.append(QStringLiteral("%1").arg(map_index + 1, 2, 10, QLatin1Char('0')));
        }
    } else if (suffix == State::EXPORT_FEATURE_TILES) {
        base_name.append(kTilesSuffix);
    } else if (suffix == State::EXPORT_FEATURE_KERNING) {
        base_name.append(kKerningSuffix);
    } else if (suffix == State::EXPORT_FEATURE_CHAR_MATERIALS) {
        base_name.append(kMaterialsSuffix);
    } else if (suffix == State::EXPORT_FEATURE_TILE_TAGS) {
        base_name.append(kTileTagsSuffix);
    } else if (suffix == State::EXPORT_FEATURE_ENTITIES) {
        base_name.append(kEntitiesSuffix);
        if (map_count > 1 && map_index >= 0) {
            base_name.append(QStringLiteral("%1").arg(map_index + 1, 2, 10, QLatin1Char('0')));
        }
    } else {
        base_name.append(kColorsSuffix);
    }

    QString prefix;
    if (directory_path == QStringLiteral("/")) {
        prefix = QStringLiteral("/");
    } else if (directory_path == QStringLiteral(".")
        && !filename.startsWith(QStringLiteral("./"))
        && !filename.startsWith(QStringLiteral(".\\"))) {
        prefix = QString();
    } else {
        prefix = directory_path + QLatin1Char('/');
    }

    if (extension.isEmpty()) {
        return prefix + base_name;
    }
    return prefix + base_name + QLatin1Char('.') + extension;
}

// Formats the per-bank tileset PNG path (`<stem>_b<bank_index>.<ext>`) derived
// from `base_charset_path` so `State::exportPNG()` and `State::pngExportPaths()`
// always emit identical paths.
[[nodiscard]] QString FormatBankTilesetPngPath(
    const QString& base_charset_path,
    int bank_index)
{
    const QString normalized_path = QFileInfo(base_charset_path).suffix().isEmpty()
        ? (base_charset_path + QStringLiteral(".png"))
        : base_charset_path;
    return FileUtils::appendSuffixBeforeExtension(
        normalized_path,
        QStringLiteral("_b%1").arg(bank_index));
}

} // namespace

vchar64::Result<vchar64::ImportReport> State::openFile(const QString& filename)
{
    QFile file(filename);
    if (!file.open(QIODevice::ReadOnly)) {
        return vchar64::Result<vchar64::ImportReport>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("Failed to open file '%1': %2").arg(filename, file.errorString()));
    }

    quint16 loaded_address = 0;
    ImportedFileType file_type = ImportedFileType::kRaw;

    const QFileInfo info(file);
    const QString suffix = info.suffix().toLower();

    vchar64::Result<vchar64::ImportReport> result = vchar64::Result<vchar64::ImportReport>::err(
        vchar64::ErrorCode::FileReadFailed);

    if (suffix == QStringLiteral("vchar64proj")) {
        file_type = ImportedFileType::kVChar64;
        result = StateImport::loadVChar64(*this, file);
    } else if (suffix == QStringLiteral("64c") || suffix == QStringLiteral("prg")) {
        file_type = ImportedFileType::kPrg;
        result = StateImport::loadPRG(*this, file, &loaded_address);
    } else if (suffix == QStringLiteral("ctm")) {
        file_type = ImportedFileType::kCtm;
        result = StateImport::loadCTM(*this, file);
    } else {
        file_type = ImportedFileType::kRaw;
        result = StateImport::loadRaw(*this, file);
    }

    file.close();

    if (!result.isOk()) {
        return result;
    }

    if (file_type != ImportedFileType::kVChar64) {
        _keyboardMapping = (file_type == ImportedFileType::kRaw && suffix == QStringLiteral("fnt"))
            ? KEYBOARD_MAPPING_ATARI8
            : KEYBOARD_MAPPING_C64;
    }

    // Built-in Qt resource files (":/...") do not bind save/export paths.
    if (!filename.startsWith(QLatin1Char(':'))) {
        _loadedFilename = filename;
        _savedFilename.clear();
        _exportedFilename.clear();

        if (file_type == ImportedFileType::kVChar64) {
            _savedFilename = filename;
        } else if (file_type == ImportedFileType::kRaw || file_type == ImportedFileType::kPrg) {
            _exportedFilename = filename;
            _exportProperties.features = EXPORT_FEATURE_CHARSET;
            if (file_type == ImportedFileType::kPrg) {
                _exportProperties.addresses[0] = loaded_address;
                _exportProperties.format = EXPORT_FORMAT_PRG;
            } else {
                _exportProperties.format = EXPORT_FORMAT_RAW;
            }
        }
    }

    _undoStack->clear();
    return result;
}

vchar64::Result<void> State::saveProject(const QString& filename)
{
    if (_undoStack->isClean() && _savedFilename == filename && QFileInfo::exists(filename)) {
        return vchar64::Result<void>::ok();
    }

    const vchar64::Result<void> save_result = StateExport::saveVChar64(*this, filename).toVoid();
    if (!save_result.isOk()) {
        return save_result;
    }

    _loadedFilename = filename;
    _savedFilename = filename;
    _undoStack->setClean();
    emit contentsChanged();
    return vchar64::Result<void>::ok();
}

vchar64::Result<void> State::exportRaw(const QString& filename, const ExportProperties& properties)
{
    return StateExport::exportProjectAssets(*this, filename, properties, EXPORT_FORMAT_RAW);
}

vchar64::Result<void> State::exportPRG(const QString& filename, const ExportProperties& properties)
{
    return StateExport::exportProjectAssets(*this, filename, properties, EXPORT_FORMAT_PRG);
}

vchar64::Result<void> State::exportAsm(const QString& filename, const ExportProperties& properties)
{
    return StateExport::exportProjectAssets(*this, filename, properties, EXPORT_FORMAT_ASM);
}

vchar64::Result<void> State::exportC(const QString& filename, const ExportProperties& properties)
{
    return StateExport::exportProjectAssets(*this, filename, properties, EXPORT_FORMAT_C);
}

vchar64::Result<void> State::exportPNG(
    const QString& filename,
    bool export_tileset,
    bool export_map,
    bool transparent_background,
    bool export_all_maps)
{
    if (!export_tileset && !export_map) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidDimensions,
            QStringLiteral("No PNG export target selected"));
    }

    if (export_tileset) {
        const int total_banks = bankCount();
        const QString base_charset_path = filenameFixSuffix(filename, EXPORT_FEATURE_CHARSET);
        if (total_banks <= 1) {
            const QImage tileset_image = DocumentImageRenderer::renderTileset(*this, transparent_background);
            const vchar64::Result<void> status = StateExport::savePNG(
                base_charset_path,
                tileset_image)
                                                     .toVoid();
            if (!status.isOk()) {
                return status;
            }
        } else {
            for (int bank_index = 0; bank_index < total_banks; ++bank_index) {
                const QImage tileset_image = DocumentImageRenderer::renderTileset(
                    *this,
                    transparent_background,
                    bank_index);
                const QString bank_path = FormatBankTilesetPngPath(base_charset_path, bank_index);
                const vchar64::Result<void> status = StateExport::savePNG(
                    bank_path,
                    tileset_image)
                                                         .toVoid();
                if (!status.isOk()) {
                    return status;
                }
            }
        }
    }

    if (export_map) {
        // Export a single "-map.png" for single-map projects or when exporting only
        // the active map; otherwise write one zero-padded "-mapNN.png" per map.
        const int map_count = getMapCount();
        if (!export_all_maps || map_count <= 1) {
            const QImage map_image = DocumentImageRenderer::renderMap(*this, _mapIndex, transparent_background);
            const vchar64::Result<void> status = StateExport::savePNG(
                filenameFixSuffix(filename, EXPORT_FEATURE_MAP),
                map_image)
                                                     .toVoid();
            if (!status.isOk()) {
                return status;
            }
        } else {
            for (int map_index = 0; map_index < map_count; ++map_index) {
                const QImage map_image = DocumentImageRenderer::renderMap(*this, map_index, transparent_background);
                const vchar64::Result<void> status = StateExport::savePNG(
                    mapFilenameFixSuffix(filename, map_index, map_count),
                    map_image)
                                                         .toVoid();
                if (!status.isOk()) {
                    return status;
                }
            }
        }
    }

    return vchar64::Result<void>::ok();
}

QStringList State::pngExportPaths(
    const QString& base_filename,
    bool export_tileset,
    bool export_map,
    bool export_all_maps) const
{
    QStringList targets;
    if (export_tileset) {
        const QString base_charset_path = filenameFixSuffix(base_filename, EXPORT_FEATURE_CHARSET);
        const int total_banks = bankCount();
        if (total_banks <= 1) {
            targets.append(base_charset_path);
        } else {
            for (int bank_index = 0; bank_index < total_banks; ++bank_index) {
                targets.append(FormatBankTilesetPngPath(base_charset_path, bank_index));
            }
        }
    }
    if (export_map) {
        const int map_count = getMapCount();
        if (!export_all_maps || map_count <= 1) {
            targets.append(filenameFixSuffix(base_filename, EXPORT_FEATURE_MAP));
        } else {
            for (int map_index = 0; map_index < map_count; ++map_index) {
                targets.append(mapFilenameFixSuffix(base_filename, map_index, map_count));
            }
        }
    }
    return targets;
}

vchar64::Result<void> State::export_()
{
    if (_exportedFilename.isEmpty()) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::FileOpenFailed,
            QStringLiteral("No export filename configured"));
    }

    switch (_exportProperties.format) {
    case EXPORT_FORMAT_RAW:
        return exportRaw(_exportedFilename, _exportProperties);
    case EXPORT_FORMAT_PRG:
        return exportPRG(_exportedFilename, _exportProperties);
    case EXPORT_FORMAT_ASM:
        return exportAsm(_exportedFilename, _exportProperties);
    case EXPORT_FORMAT_C:
        return exportC(_exportedFilename, _exportProperties);
    }

    return vchar64::Result<void>::err(
        vchar64::ErrorCode::InvalidExportFormat,
        QStringLiteral("Unknown export format"));
}

size_t State::exportTilesByteCount() const noexcept
{
    return exportTilesByteCountForBank(_activeBankIndex);
}

size_t State::exportCharsetByteCountForBank(int bank_index, const ExportProperties& properties) const noexcept
{
    const CharacterMode mode = characterModeForBank(bank_index);
    if (mode != CHARACTER_MODE_EXTENDED_COLOR
        || (properties.features & EXPORT_FEATURE_ECM_FULL_CHARSET) != 0U) {
        return getCharsetBufferForBank(bank_index).size();
    }
    return static_cast<size_t>(ECM_CHAR_BUFFER_SIZE);
}

size_t State::exportTileColorsByteCountForBank(int bank_index) const noexcept
{
    const int bank_tiles = maxTilesForBank(bank_index);
    if (isArbitraryTileLayoutForBank(bank_index)) {
        return static_cast<size_t>(bank_tiles);
    }
    return static_cast<size_t>(std::max(kLegacyTileColorsCount, bank_tiles));
}

size_t State::exportTilesByteCountForBank(int bank_index) const noexcept
{
    const size_t element_size = (activeCharCountForBank(bank_index) > 256) ? 2U : 1U;
    if (isArbitraryTileLayoutForBank(bank_index)) {
        return getTileTableForBank(bank_index).size() * element_size;
    }
    const TileProperties properties = tilePropertiesForBank(bank_index);
    const size_t tile_width = static_cast<size_t>(std::max(1, properties.size.width()));
    const size_t tile_height = static_cast<size_t>(std::max(1, properties.size.height()));
    const size_t num_tiles = static_cast<size_t>(std::max(1, maxTilesForBank(bank_index)));
    return num_tiles * tile_width * tile_height * element_size;
}

size_t State::exportScreenColorsByteCount() const noexcept
{
    if (!isBitmapMode()) {
        return 0U;
    }
    if (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR && hasAnyScreenColorMap()) {
        const ScreenColorMapBuffer* const active_screen_map = screenColorMapAt(_mapIndex);
        return (active_screen_map != nullptr) ? active_screen_map->size() : 0U;
    }
    if (_foregroundColorMode == FOREGROUND_COLOR_PER_CHAR_DEF) {
        return static_cast<size_t>(activeCharCount());
    }
    return exportTileColorsByteCount();
}

size_t State::exportKerningByteCount() const
{
    if (!hasFontKerning()) {
        return 0U;
    }
    vchar64::FontKerningTable normalized = _fontKerning;
    const int glyph_count = static_cast<int>(
        std::min<size_t>(normalized.glyphs.size(), static_cast<size_t>(kMaxBitmapTiles)));
    const int max_tile_width = maxTileWidthAcrossBanks();
    int max_tile_height = 1;
    for (int bank_index = 0; bank_index < bankCount(); ++bank_index) {
        max_tile_height = std::max(max_tile_height, tilePropertiesForBank(bank_index).size.height());
    }
    normalized.normalize(glyph_count, max_tile_width * 8);
    if (!normalized.enabled || normalized.glyphs.empty()) {
        return 0U;
    }
    return vchar64::serializeKerningBinary(
        normalized,
        max_tile_width,
        max_tile_height)
        .size();
}

QString State::filenameFixSuffix(const QString& filename, ExportFeature suffix)
{
    return BuildSuffixedFilename(filename, suffix, -1, 1);
}

QString State::mapFilenameFixSuffix(
    const QString& filename,
    int map_index,
    int map_count,
    ExportFeature suffix)
{
    const int safe_index = (map_count > 1)
        ? std::clamp(map_index, 0, map_count - 1)
        : 0;
    return BuildSuffixedFilename(filename, suffix, safe_index, map_count);
}

QString State::stripExportSuffix(QString base_name)
{
    // Strip longest/numbered suffixes first ("-screen-colors\d*",
    // "-char-colors\d*", "-entities\d*", and "-map\d*") before unnumbered
    // suffixes ("-charset", "-colors", "-tiles", "-kerning", "-materials", and
    // "-tile-tags") so multi-word stems never leave a dangling prefix, while
    // preserving non-map trailing digits and user "-char" stems.
    qsizetype stem_end = base_name.size();
    while (stem_end > 0 && base_name.at(stem_end - 1).isDigit()) {
        --stem_end;
    }

    const QStringView prefix = QStringView(base_name).first(stem_end);
    if (prefix.endsWith(kScreenColorsSuffix)) {
        base_name.truncate(stem_end - kScreenColorsSuffix.size());
    } else if (prefix.endsWith(kCharColorsSuffix)) {
        base_name.truncate(stem_end - kCharColorsSuffix.size());
    } else if (prefix.endsWith(kEntitiesSuffix)) {
        base_name.truncate(stem_end - kEntitiesSuffix.size());
    } else if (prefix.endsWith(kMapSuffix)) {
        base_name.truncate(stem_end - kMapSuffix.size());
    } else if (base_name.endsWith(kCharsetSuffix)) {
        base_name.chop(kCharsetSuffix.size());
    } else if (base_name.endsWith(kColorsSuffix)) {
        base_name.chop(kColorsSuffix.size());
    } else if (base_name.endsWith(kTilesSuffix)) {
        base_name.chop(kTilesSuffix.size());
    } else if (base_name.endsWith(kKerningSuffix)) {
        base_name.chop(kKerningSuffix.size());
    } else if (base_name.endsWith(kMaterialsSuffix)) {
        base_name.chop(kMaterialsSuffix.size());
    } else if (base_name.endsWith(kTileTagsSuffix)) {
        base_name.chop(kTileTagsSuffix.size());
    }
    return base_name;
}
