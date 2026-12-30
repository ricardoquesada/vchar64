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

// Headless CLI exporter and inspector (`vchar64-cli`) linked strictly against
// `vchar64_core` (zero Qt6::Widgets or display-server dependencies) for
// Makefiles, CI pipelines, and External Commands.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QChar>
#include <QColor>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLatin1Char>
#include <QLatin1StringView>
#include <QSize>
#include <QString>
#include <QStringList>
#include <Qt>
#include <QtGlobal>

#include "core/animation.h"
#include "core/asmdialect.h"
#include "core/entitylayer.h"
#include "core/fontkerning.h"
#include "core/hardwareprofile.h"
#include "core/keymap.h"
#include "core/materialpalette.h"
#include "core/result.h"
#include "core/terrainset.h"
#include "state.h"
#include "stateexport.h"

namespace {

// Returns the CLI/JSON identifier string for `mode`, or "unknown" if unrecognized.
[[nodiscard]] const char* CharacterModeName(State::CharacterMode mode) noexcept
{
    switch (mode) {
    case State::CHARACTER_MODE_HIRES:
        return "text_hires";
    case State::CHARACTER_MODE_MULTICOLOR:
        return "text_multicolor";
    case State::CHARACTER_MODE_EXTENDED_COLOR:
        return "ecm";
    case State::CHARACTER_MODE_BITMAP_HIRES:
        return "bitmap_hires";
    case State::CHARACTER_MODE_BITMAP_MULTICOLOR:
        return "bitmap_multicolor";
    }
    return "unknown";
}

// Returns the CLI/JSON identifier string for `mode`, or "unknown" if unrecognized.
[[nodiscard]] const char* ForegroundColorModeName(State::ForegroundColorMode mode) noexcept
{
    switch (mode) {
    case State::FOREGROUND_COLOR_GLOBAL:
        return "global";
    case State::FOREGROUND_COLOR_PER_TILE:
        return "per_tile";
    case State::FOREGROUND_COLOR_PER_CHAR:
        return "per_char";
    case State::FOREGROUND_COLOR_PER_CHAR_DEF:
        return "per_char_def";
    }
    return "unknown";
}

// Returns the CLI/JSON identifier string for `mode`, or "unknown" if unrecognized.
[[nodiscard]] const char* TileLayoutModeName(State::TileLayoutMode mode) noexcept
{
    switch (mode) {
    case State::TILE_LAYOUT_FORMULA:
        return "formulaic";
    case State::TILE_LAYOUT_ARBITRARY:
        return "arbitrary";
    case State::TILE_LAYOUT_FORMULA_SHEET:
        return "formulaic-sheet";
    }
    return "unknown";
}

// Returns the CLI/JSON identifier string for `format`, or "unknown" if unrecognized.
[[nodiscard]] const char* ExportFormatName(State::ExportFormat format) noexcept
{
    switch (format) {
    case State::EXPORT_FORMAT_RAW:
        return "raw";
    case State::EXPORT_FORMAT_PRG:
        return "prg";
    case State::EXPORT_FORMAT_ASM:
        return "asm";
    case State::EXPORT_FORMAT_C:
        return "c";
    }
    return "unknown";
}

// Returns the CLI/JSON identifier string for `order`, or "unknown" if unrecognized.
[[nodiscard]] const char* MapExportOrderName(vchar64::MapExportOrder order) noexcept
{
    switch (order) {
    case vchar64::MapExportOrder::kRowMajor:
        return "row-major";
    case vchar64::MapExportOrder::kColumnMajor:
        return "column-major";
    case vchar64::MapExportOrder::kRoomSliced:
        return "room-sliced";
    }
    return "unknown";
}

// Returns the CLI/JSON identifier string for `width`, or "unknown" if unrecognized.
[[nodiscard]] const char* MapExportWidthName(State::MapExportWidth width) noexcept
{
    switch (width) {
    case State::MapExportWidth::kAuto:
        return "auto";
    case State::MapExportWidth::k8Bit:
        return "8";
    case State::MapExportWidth::k16Bit:
        return "16";
    }
    return "unknown";
}

// Returns the CLI/JSON identifier string for `order`, or "unknown" if unrecognized.
[[nodiscard]] const char* EntitySortOrderName(vchar64::EntitySortOrder order) noexcept
{
    switch (order) {
    case vchar64::EntitySortOrder::kNone:
        return "none";
    case vchar64::EntitySortOrder::kByX:
        return "x";
    case vchar64::EntitySortOrder::kByY:
        return "y";
    case vchar64::EntitySortOrder::kByRoom:
        return "room";
    }
    return "unknown";
}

// Returns the CLI/JSON identifier string for `preset`, or "unknown" if unrecognized.
[[nodiscard]] const char* KeyMapPresetCliName(vchar64::KeyMapPreset preset) noexcept
{
    switch (preset) {
    case vchar64::KeyMapPreset::kC64UpperScreen:
        return "c64_upper";
    case vchar64::KeyMapPreset::kC64LowerScreen:
        return "c64_lower";
    case vchar64::KeyMapPreset::kPetsciiUnshifted:
        return "petscii_unshifted";
    case vchar64::KeyMapPreset::kPetsciiShifted:
        return "petscii_shifted";
    case vchar64::KeyMapPreset::kAtari8BitInternal:
        return "atari8";
    case vchar64::KeyMapPreset::kAsciiIdentity:
        return "ascii";
    case vchar64::KeyMapPreset::kUserCustom:
        return "custom";
    }
    return "unknown";
}

// Returns the CLI/JSON identifier string for legacy `mapping`.
[[nodiscard]] const char* KeyboardMappingName(State::KeyboardMapping mapping) noexcept
{
    switch (mapping) {
    case State::KEYBOARD_MAPPING_C64:
        return "c64";
    case State::KEYBOARD_MAPPING_ATARI8:
        return "atari8";
    }
    return "unknown";
}

// Returns the CLI/JSON identifier string for `match_type`.
[[nodiscard]] const char* TerrainMatchTypeName(vchar64::TerrainMatchType match_type) noexcept
{
    switch (match_type) {
    case vchar64::TerrainMatchType::kEdge4:
        return "edge4";
    case vchar64::TerrainMatchType::kCorner4:
        return "corner4";
    }
    return "unknown";
}

// Returns the CLI/JSON identifier string for `standard`.
[[nodiscard]] const char* VideoStandardCliName(vchar64::VideoStandard standard) noexcept
{
    switch (standard) {
    case vchar64::VideoStandard::kPal50Hz:
        return "pal";
    case vchar64::VideoStandard::kNtsc60Hz:
        return "ntsc";
    }
    return "unknown";
}

// Returns a human-readable label for `standard`.
[[nodiscard]] const char* VideoStandardDisplayName(vchar64::VideoStandard standard) noexcept
{
    switch (standard) {
    case vchar64::VideoStandard::kPal50Hz:
        return "PAL 50 Hz";
    case vchar64::VideoStandard::kNtsc60Hz:
        return "NTSC 60 Hz";
    }
    return "Unknown";
}

// Returns the CLI/JSON identifier string for `direction`.
[[nodiscard]] const char* CycleDirectionName(vchar64::CycleDirection direction) noexcept
{
    switch (direction) {
    case vchar64::CycleDirection::kUp:
        return "up";
    case vchar64::CycleDirection::kDown:
        return "down";
    case vchar64::CycleDirection::kLeft:
        return "left";
    case vchar64::CycleDirection::kRight:
        return "right";
    }
    return "unknown";
}

// Formats a 16-bit C64 address as `$XXXX` (uppercase hex, 4 digits).
[[nodiscard]] QString FormatHexAddress(uint16_t address)
{
    return QStringLiteral("$%1").arg(address, 4, 16, QLatin1Char('0')).toUpper();
}

// Formats an unsigned integer as `0x` followed by `digits` uppercase hex digits.
[[nodiscard]] QString FormatHexMask(uint32_t value, int digits)
{
    return QStringLiteral("0x")
        + QStringLiteral("%1").arg(value, digits, 16, QLatin1Char('0')).toUpper();
}

// Formats `color` as `#RRGGBB` or `#RRGGBBAA` when `include_alpha` is true.
[[nodiscard]] QString FormatHexColor(const QColor& color, bool include_alpha)
{
    if (include_alpha) {
        return QStringLiteral("#%1%2%3%4")
            .arg(color.red(), 2, 16, QLatin1Char('0'))
            .arg(color.green(), 2, 16, QLatin1Char('0'))
            .arg(color.blue(), 2, 16, QLatin1Char('0'))
            .arg(color.alpha(), 2, 16, QLatin1Char('0'))
            .toUpper();
    }
    return QStringLiteral("#%1%2%3")
        .arg(color.red(), 2, 16, QLatin1Char('0'))
        .arg(color.green(), 2, 16, QLatin1Char('0'))
        .arg(color.blue(), 2, 16, QLatin1Char('0'))
        .toUpper();
}

// Expands `features` into an ordered list of enabled export section/flag names.
[[nodiscard]] QStringList EnabledExportFeatureNames(uint16_t features)
{
    struct FlagSpec {
        uint16_t mask;
        const char* name;
    };
    static constexpr std::array<FlagSpec, 12> kExportFeatureFlags { {
        { static_cast<uint16_t>(State::EXPORT_FEATURE_CHARSET), "charset" },
        { static_cast<uint16_t>(State::EXPORT_FEATURE_MAP), "map" },
        { static_cast<uint16_t>(State::EXPORT_FEATURE_COLORS), "colors" },
        { static_cast<uint16_t>(State::EXPORT_FEATURE_ECM_FULL_CHARSET), "ecm-full-charset" },
        { static_cast<uint16_t>(State::EXPORT_FEATURE_CURRENT_MAP_ONLY), "current-map-only" },
        { static_cast<uint16_t>(State::EXPORT_FEATURE_CHAR_COLORS), "char-colors" },
        { static_cast<uint16_t>(State::EXPORT_FEATURE_TILES), "tiles" },
        { static_cast<uint16_t>(State::EXPORT_FEATURE_SCREEN_COLORS), "screen-colors" },
        { static_cast<uint16_t>(State::EXPORT_FEATURE_KERNING), "kerning" },
        { static_cast<uint16_t>(State::EXPORT_FEATURE_CHAR_MATERIALS), "materials" },
        { static_cast<uint16_t>(State::EXPORT_FEATURE_TILE_TAGS), "tile-tags" },
        { static_cast<uint16_t>(State::EXPORT_FEATURE_ENTITIES), "entities" },
    } };

    QStringList names;
    for (const FlagSpec& spec : kExportFeatureFlags) {
        if ((features & spec.mask) != 0U) {
            names.append(QString::fromLatin1(spec.name));
        }
    }
    return names;
}

// Aggregated metadata counts for a single Charset/Tileset bank.
struct BankMetrics {
    int non_default_char_colors = 0;
    int non_default_char_screen_colors = 0;
    int non_default_tile_colors = 0;
    int non_default_tile_screen_colors = 0;
    int assigned_materials = 0;
    std::array<int, vchar64::MaterialPalette::kMaterialCount> material_counts { };
    int assigned_tile_tags = 0;
    int unique_tile_tags = 0;
    std::vector<std::pair<int, QString>> named_tiles;
};

// Computes detailed per-bank color, material, tile-tag, and tile-name metrics
// for `bank_index` in `state`.
[[nodiscard]] BankMetrics ComputeBankMetrics(const State& state, int bank_index)
{
    BankMetrics metrics;
    const bool is_bitmap = state.isBitmapModeForBank(bank_index);
    const int char_count = state.activeCharCountForBank(bank_index);
    const int tile_count = state.maxTilesForBank(bank_index);

    const State::CharColorsBuffer& char_colors = state.getCharColorsForBank(bank_index);
    const size_t char_color_limit = std::min(char_colors.size(), static_cast<size_t>(char_count));
    for (size_t i = 0U; i < char_color_limit; ++i) {
        if ((char_colors[i] & 0x0FU) != (State::TILE_COLORS_DEFAULT & 0x0FU)) {
            ++metrics.non_default_char_colors;
        }
    }
    if (is_bitmap) {
        const State::CharScreenColorsBuffer& char_screen = state.getCharScreenColorsForBank(bank_index);
        const size_t char_screen_limit = std::min(char_screen.size(), static_cast<size_t>(char_count));
        for (size_t i = 0U; i < char_screen_limit; ++i) {
            if (char_screen[i] != State::kDefaultScreenColor) {
                ++metrics.non_default_char_screen_colors;
            }
        }
    }

    const State::TileColorsBuffer& tile_colors = state.getTileColorsForBank(bank_index);
    const size_t tile_color_limit = std::min(tile_colors.size(), static_cast<size_t>(tile_count));
    for (size_t i = 0U; i < tile_color_limit; ++i) {
        if ((tile_colors[i] & 0x0FU) != (State::TILE_COLORS_DEFAULT & 0x0FU)) {
            ++metrics.non_default_tile_colors;
        }
    }
    if (is_bitmap) {
        const State::TileScreenColorsBuffer& tile_screen = state.getTileScreenColorsForBank(bank_index);
        const size_t tile_screen_limit = std::min(tile_screen.size(), static_cast<size_t>(tile_count));
        for (size_t i = 0U; i < tile_screen_limit; ++i) {
            if (tile_screen[i] != State::kDefaultScreenColor) {
                ++metrics.non_default_tile_screen_colors;
            }
        }
    }

    const std::vector<uint8_t>& materials = state.getCharMaterialsForBank(bank_index);
    const size_t material_limit = std::min(materials.size(), static_cast<size_t>(char_count));
    for (size_t i = 0U; i < material_limit; ++i) {
        const uint8_t material_id = static_cast<uint8_t>(materials[i] & State::kMaxCharMaterial);
        if (material_id != 0U) {
            ++metrics.assigned_materials;
            ++metrics.material_counts[material_id];
        }
    }

    const std::vector<uint8_t>& tile_tags = state.getTileTagsForBank(bank_index);
    const size_t tag_limit = std::min(tile_tags.size(), static_cast<size_t>(tile_count));
    std::set<uint8_t> unique_tags;
    for (size_t i = 0U; i < tag_limit; ++i) {
        if (tile_tags[i] != 0U) {
            ++metrics.assigned_tile_tags;
            unique_tags.insert(tile_tags[i]);
        }
    }
    metrics.unique_tile_tags = static_cast<int>(unique_tags.size());

    const std::vector<QString>& tile_names = state.getTileNamesForBank(bank_index);
    const size_t name_limit = std::min(tile_names.size(), static_cast<size_t>(tile_count));
    for (size_t i = 0U; i < name_limit; ++i) {
        if (!tile_names[i].isEmpty()) {
            metrics.named_tiles.emplace_back(static_cast<int>(i), tile_names[i]);
        }
    }

    return metrics;
}

// Formats a 5-entry VIC-II pen color array (`BG0, MC1, MC2, FG, BG3`) as a JSON array.
[[nodiscard]] QJsonArray PenColorsToJsonArray(const std::array<uint8_t, State::PEN_MAX>& pens)
{
    QJsonArray array;
    for (int pen = 0; pen < State::PEN_MAX; ++pen) {
        array.append(static_cast<int>(pens[static_cast<size_t>(pen)] & 0x0FU));
    }
    return array;
}

// Formats a 5-entry VIC-II pen color array for plain-text display.
[[nodiscard]] std::string FormatPenColorsCompact(const std::array<uint8_t, State::PEN_MAX>& pens)
{
    return "["
        + std::to_string(pens[0] & 0x0FU) + ","
        + std::to_string(pens[1] & 0x0FU) + ","
        + std::to_string(pens[2] & 0x0FU) + ","
        + std::to_string(pens[3] & 0x0FU) + ","
        + std::to_string(pens[4] & 0x0FU) + "]";
}

// Resolves a display name for entity `type_id` using `state`'s archetype table.
[[nodiscard]] QString ResolveEntityTypeName(const State& state, uint8_t type_id)
{
    const vchar64::EntityType* entity_type = state.findEntityType(type_id);
    if (entity_type != nullptr && !entity_type->name.isEmpty()) {
        return entity_type->name;
    }
    return QStringLiteral("Type %1").arg(type_id);
}

// Parses a PRG load address from `$XXXX`, `0xXXXX`/`0XXXXX`, or decimal
// `0..65535` into `*out_address`. Returns false on empty input, negative signs,
// non-digit characters, or values exceeding 65535.
[[nodiscard]] bool ParseLoadAddress(const QString& raw, uint16_t* out_address)
{
    if (out_address == nullptr) {
        return false;
    }
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        return false;
    }

    int base = 10;
    QString digits = trimmed;
    if (trimmed.startsWith(QLatin1Char('$'))) {
        base = 16;
        digits = trimmed.mid(1);
    } else if (trimmed.startsWith(QLatin1StringView("0x"), Qt::CaseInsensitive)) {
        base = 16;
        digits = trimmed.mid(2);
    }
    if (digits.isEmpty()) {
        return false;
    }

    for (const QChar character : digits) {
        const char16_t code_unit = character.unicode();
        const bool is_decimal_digit = (code_unit >= u'0' && code_unit <= u'9');
        const bool is_hex_letter = (code_unit >= u'a' && code_unit <= u'f')
            || (code_unit >= u'A' && code_unit <= u'F');
        if (!is_decimal_digit && !(base == 16 && is_hex_letter)) {
            return false;
        }
    }

    bool parsed_ok = false;
    const qulonglong parsed_value = digits.toULongLong(&parsed_ok, base);
    if (!parsed_ok || parsed_value > 0xFFFFULL) {
        return false;
    }
    *out_address = static_cast<uint16_t>(parsed_value);
    return true;
}

// Parses a comma-separated `--sections` specification into a bitmask of
// `State::EXPORT_FEATURE_*` flags stored in `*out_mask`, resolving `"all"`
// against `state` so Bitmap screen colors and font kerning are included when
// applicable. Returns false and writes a diagnostic to `*out_error` when empty,
// any section name is unrecognized, or no sections remain after parsing.
[[nodiscard]] bool ParseSectionsFlag(
    const QString& spec,
    const State& state,
    uint16_t* out_mask,
    QString* out_error)
{
    if (out_mask == nullptr) {
        return false;
    }
    const QString trimmed = spec.trimmed().toLower();
    if (trimmed.isEmpty()) {
        if (out_error != nullptr) {
            *out_error = QStringLiteral("No export sections specified.");
        }
        return false;
    }
    if (trimmed == QLatin1StringView("all")) {
        uint16_t mask = static_cast<uint16_t>(
            State::EXPORT_FEATURE_CHARSET
            | State::EXPORT_FEATURE_MAP
            | State::EXPORT_FEATURE_COLORS
            | State::EXPORT_FEATURE_CHAR_COLORS
            | State::EXPORT_FEATURE_TILES
            | State::EXPORT_FEATURE_CHAR_MATERIALS
            | State::EXPORT_FEATURE_TILE_TAGS
            | State::EXPORT_FEATURE_ENTITIES);
        if (state.anyBankIsBitmapMode() || state.hasAnyScreenColorMap()) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_SCREEN_COLORS);
        }
        if (state.hasFontKerning()) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_KERNING);
        }
        *out_mask = mask;
        return true;
    }

    uint16_t mask = 0U;
    const QStringList tokens = trimmed.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString& raw_token : tokens) {
        const QString token = raw_token.trimmed();
        if (token.isEmpty()) {
            continue;
        }
        if (token == QLatin1StringView("charset")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_CHARSET);
        } else if (token == QLatin1StringView("map")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_MAP);
        } else if (token == QLatin1StringView("colors")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_COLORS);
        } else if (token == QLatin1StringView("char-colors")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_CHAR_COLORS);
        } else if (token == QLatin1StringView("tiles")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_TILES);
        } else if (token == QLatin1StringView("screen-colors")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_SCREEN_COLORS);
        } else if (token == QLatin1StringView("kerning")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_KERNING);
        } else if (token == QLatin1StringView("materials")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_CHAR_MATERIALS);
        } else if (token == QLatin1StringView("tile-tags")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_TILE_TAGS);
        } else if (token == QLatin1StringView("entities")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_ENTITIES);
        } else {
            if (out_error != nullptr) {
                *out_error = QStringLiteral("Unknown section name: '%1'").arg(token);
            }
            return false;
        }
    }
    if (mask == 0U) {
        if (out_error != nullptr) {
            *out_error = QStringLiteral("No export sections specified.");
        }
        return false;
    }
    *out_mask = mask;
    return true;
}

// Aggregated project-wide summary metrics shared by JSON and plain-text info
// formatters so both views stay strictly consistent.
struct ProjectInfoSummary {
    qint64 file_size = 0;
    std::array<uint8_t, State::PEN_MAX> base_pens { };
    int bank_count = 0;
    std::vector<BankMetrics> bank_metrics;
    int total_chars = 0;
    qint64 total_charset_bytes = 0;
    int total_tiles = 0;
    int total_assigned_materials = 0;
    int total_assigned_tile_tags = 0;
    int total_named_tiles = 0;
    std::array<int, vchar64::MaterialPalette::kMaterialCount> total_material_counts { };
    int map_count = 0;
    qint64 total_map_cells = 0;
    int total_entities = 0;
    int total_zones = 0;
    int labeled_kerning_glyphs = 0;
    int named_materials = 0;
    qint64 total_chunk_bytes = 0;
    QStringList enabled_sections;
};

// Collects aggregate project-wide metrics across all banks, maps, chunks, and
// metadata structures for `state` and `report`.
[[nodiscard]] ProjectInfoSummary CollectProjectInfoSummary(
    const State& state,
    const QString& project_path,
    const vchar64::ImportReport& report)
{
    ProjectInfoSummary summary;
    const QFileInfo file_info(project_path);
    summary.file_size = file_info.exists() ? file_info.size() : report.bytesRead;

    for (int pen = 0; pen < State::PEN_MAX; ++pen) {
        summary.base_pens[static_cast<size_t>(pen)] = static_cast<uint8_t>(state.basePenColor(pen) & 0x0FU);
    }

    summary.bank_count = state.bankCount();
    summary.bank_metrics.reserve(static_cast<size_t>(summary.bank_count));
    for (int bank_index = 0; bank_index < summary.bank_count; ++bank_index) {
        BankMetrics metrics = ComputeBankMetrics(state, bank_index);
        summary.total_chars += state.activeCharCountForBank(bank_index);
        summary.total_charset_bytes += static_cast<qint64>(state.getCharsetBufferForBank(bank_index).size());
        summary.total_tiles += state.maxTilesForBank(bank_index);
        summary.total_assigned_materials += metrics.assigned_materials;
        summary.total_assigned_tile_tags += metrics.assigned_tile_tags;
        summary.total_named_tiles += static_cast<int>(metrics.named_tiles.size());
        for (size_t mat = 0U; mat < summary.total_material_counts.size(); ++mat) {
            summary.total_material_counts[mat] += metrics.material_counts[mat];
        }
        summary.bank_metrics.push_back(std::move(metrics));
    }

    summary.map_count = state.getMapCount();
    for (int map_index = 0; map_index < summary.map_count; ++map_index) {
        const QSize map_size = state.getMapSize(map_index);
        summary.total_map_cells += static_cast<qint64>(map_size.width()) * static_cast<qint64>(map_size.height());
        const vchar64::MapEntityLayer& layer = state.entityLayer(map_index);
        summary.total_entities += static_cast<int>(layer.entities.size());
        summary.total_zones += static_cast<int>(layer.zones.size());
    }

    const vchar64::FontKerningTable& kerning = state.fontKerning();
    for (const vchar64::GlyphSpacingMetric& glyph : kerning.glyphs) {
        if (glyph.codePoint != 0U) {
            ++summary.labeled_kerning_glyphs;
        }
    }

    const vchar64::MaterialPalette& material_palette = state.materialPalette();
    for (int id = 0; id < vchar64::MaterialPalette::kMaterialCount; ++id) {
        if (!material_palette.nameForId(id).isEmpty()) {
            ++summary.named_materials;
        }
    }

    for (const vchar64::MetadataChunkInfo& chunk : report.container.chunks) {
        summary.total_chunk_bytes += 8LL + static_cast<qint64>(chunk.payloadBytes);
    }

    summary.enabled_sections = EnabledExportFeatureNames(state.exportProperties().features);
    return summary;
}

// Serializes complete project and container metadata into a `QJsonObject` while
// preserving all existing top-level keys and types.
[[nodiscard]] QJsonObject BuildInfoJsonObject(
    const State& state,
    const QString& project_path,
    const vchar64::ImportReport& report,
    const ProjectInfoSummary& summary)
{
    const vchar64::ContainerInfo& container = report.container;
    const vchar64::HardwareProfile& hardware = state.hardwareProfile();
    const vchar64::KeyMapConfig& keymap = state.keyMapConfig();
    const State::RoomGridConfig& room_grid = state.roomGrid();
    const State::ExportProperties export_properties = state.exportProperties();
    const vchar64::FontKerningTable& kerning = state.fontKerning();
    const vchar64::MaterialPalette& material_palette = state.materialPalette();
    const std::vector<vchar64::TerrainSet>& terrain_sets = state.terrainSets();
    const std::vector<vchar64::EntityType>& entity_types = state.entityTypes();
    const vchar64::AnimationSet& animations = state.animationSet();

    QJsonObject json_object;
    // Preserve all existing top-level keys and types for backward compatibility.
    json_object.insert(QStringLiteral("file"), project_path);
    json_object.insert(QStringLiteral("fileSize"), summary.file_size);
    json_object.insert(QStringLiteral("bytesRead"), report.bytesRead);
    json_object.insert(QStringLiteral("mode"), QString::fromLatin1(CharacterModeName(state.characterMode())));
    json_object.insert(
        QStringLiteral("colorMode"),
        QString::fromLatin1(ForegroundColorModeName(state.getForegroundColorMode())));
    json_object.insert(QStringLiteral("hardwareProfile"), QString::fromLatin1(hardware.cliName));
    json_object.insert(QStringLiteral("keyMap"), vchar64::KeyMapPresetDisplayName(keymap.preset));
    json_object.insert(QStringLiteral("chars"), state.activeCharCount());
    json_object.insert(QStringLiteral("tiles"), state.maxTiles());
    json_object.insert(QStringLiteral("tileWidth"), state.tileProperties().size.width());
    json_object.insert(QStringLiteral("tileHeight"), state.tileProperties().size.height());
    json_object.insert(QStringLiteral("arbitraryLayout"), state.isArbitraryTileLayout());
    json_object.insert(
        QStringLiteral("tileLayoutMode"),
        QString::fromLatin1(TileLayoutModeName(state.tileProperties().layoutMode)));
    json_object.insert(QStringLiteral("tileInterleaved"), state.tileProperties().interleaved);
    json_object.insert(QStringLiteral("tileAnimations"), static_cast<int>(animations.tileAnimations.size()));
    json_object.insert(QStringLiteral("charCycles"), static_cast<int>(animations.charCycles.size()));
    json_object.insert(QStringLiteral("bankCount"), summary.bank_count);
    json_object.insert(QStringLiteral("mapCount"), summary.map_count);

    QJsonArray warnings_array;
    for (const QString& warning : report.warnings) {
        warnings_array.append(warning);
    }
    json_object.insert(QStringLiteral("warnings"), warnings_array);

    // Container / binary format details.
    QJsonObject container_object;
    container_object.insert(
        QStringLiteral("format"),
        container.format.isEmpty() ? QStringLiteral("unknown") : container.format);
    container_object.insert(QStringLiteral("formatVersion"), static_cast<int>(container.formatVersion));
    container_object.insert(QStringLiteral("hasVChar64Header"), container.hasVChar64Header);
    if (container.hasVChar64Header) {
        container_object.insert(QStringLiteral("mapCellWidth"), static_cast<int>(container.mapCellWidth));
        container_object.insert(
            QStringLiteral("tileTableCellWidth"),
            static_cast<int>(container.tileTableCellWidth));
        container_object.insert(QStringLiteral("colorsCount"), static_cast<int>(container.colorsCount));
        container_object.insert(QStringLiteral("hasScreenColors"), container.hasScreenColors);
        container_object.insert(QStringLiteral("v6Flags"), static_cast<int>(container.v6Flags));
        container_object.insert(QStringLiteral("v6FlagsHex"), FormatHexMask(container.v6Flags, 2));
        container_object.insert(QStringLiteral("variableMapSizes"), container.variableMapSizes);
        container_object.insert(QStringLiteral("perMapScreenColors"), container.perMapScreenColors);
    }
    if (container.format == QLatin1StringView("prg")) {
        container_object.insert(QStringLiteral("prgLoadAddress"), static_cast<int>(container.prgLoadAddress));
        container_object.insert(
            QStringLiteral("prgLoadAddressHex"),
            FormatHexAddress(container.prgLoadAddress));
    }
    container_object.insert(QStringLiteral("chunkCount"), static_cast<int>(container.chunks.size()));
    container_object.insert(QStringLiteral("totalChunkBytes"), summary.total_chunk_bytes);
    QJsonArray chunks_array;
    for (const vchar64::MetadataChunkInfo& chunk : container.chunks) {
        QJsonObject chunk_object;
        chunk_object.insert(QStringLiteral("id"), chunk.id);
        chunk_object.insert(QStringLiteral("payloadBytes"), static_cast<qint64>(chunk.payloadBytes));
        chunk_object.insert(QStringLiteral("totalBytes"), 8LL + static_cast<qint64>(chunk.payloadBytes));
        chunk_object.insert(QStringLiteral("recognized"), chunk.recognized);
        chunks_array.append(chunk_object);
    }
    container_object.insert(QStringLiteral("chunks"), chunks_array);
    json_object.insert(QStringLiteral("container"), container_object);

    // Hardware profile details (`HWP0`).
    QJsonObject hardware_object;
    hardware_object.insert(QStringLiteral("platform"), static_cast<int>(hardware.platform));
    hardware_object.insert(QStringLiteral("cliName"), QString::fromLatin1(hardware.cliName));
    hardware_object.insert(QStringLiteral("displayName"), QString::fromLatin1(hardware.displayName));
    hardware_object.insert(QStringLiteral("cpuFamily"), QString::fromLatin1(hardware.cpuFamily));
    hardware_object.insert(QStringLiteral("defaultScreenWidth"), hardware.defaultScreenChars.width());
    hardware_object.insert(QStringLiteral("defaultScreenHeight"), hardware.defaultScreenChars.height());
    hardware_object.insert(QStringLiteral("defaultCharsetSize"), hardware.defaultCharsetSize);
    hardware_object.insert(QStringLiteral("nativePaletteSize"), hardware.nativePaletteSize);
    hardware_object.insert(QStringLiteral("usesBit7ColorSelect"), hardware.usesBit7ColorSelect);
    hardware_object.insert(QStringLiteral("supportsMulticolorBit3"), hardware.supportsMulticolorBit3);
    hardware_object.insert(QStringLiteral("isCustom"), state.hasCustomHardwareProfile());
    json_object.insert(QStringLiteral("hardware"), hardware_object);

    // KeyMap details (`KMAP` & legacy header mapping).
    QJsonObject keymap_object;
    keymap_object.insert(QStringLiteral("preset"), static_cast<int>(keymap.preset));
    keymap_object.insert(QStringLiteral("presetName"), QString::fromLatin1(KeyMapPresetCliName(keymap.preset)));
    keymap_object.insert(QStringLiteral("displayName"), QString::fromLatin1(vchar64::KeyMapPresetDisplayName(keymap.preset)));
    keymap_object.insert(QStringLiteral("customName"), keymap.customName);
    keymap_object.insert(QStringLiteral("isCustom"), state.hasCustomKeyMap());
    keymap_object.insert(
        QStringLiteral("legacyKeyboardMapping"),
        QString::fromLatin1(KeyboardMappingName(state.getKeyboardMapping())));
    json_object.insert(QStringLiteral("keyMapConfig"), keymap_object);

    // Base VIC-II pen colors (`VChar64Header::colors[0..3]` and `bg_color_3`).
    QJsonObject colors_object;
    colors_object.insert(QStringLiteral("bg0"), static_cast<int>(summary.base_pens[0]));
    colors_object.insert(QStringLiteral("mc1"), static_cast<int>(summary.base_pens[1]));
    colors_object.insert(QStringLiteral("mc2"), static_cast<int>(summary.base_pens[2]));
    colors_object.insert(QStringLiteral("fg"), static_cast<int>(summary.base_pens[3]));
    colors_object.insert(QStringLiteral("bg3"), static_cast<int>(summary.base_pens[4]));
    colors_object.insert(QStringLiteral("pens"), PenColorsToJsonArray(summary.base_pens));
    json_object.insert(QStringLiteral("baseColors"), colors_object);

    // Room Grid configuration (`ROOM`).
    QJsonObject room_grid_object;
    room_grid_object.insert(QStringLiteral("enabled"), room_grid.enabled);
    room_grid_object.insert(QStringLiteral("roomWidth"), room_grid.roomSize.width());
    room_grid_object.insert(QStringLiteral("roomHeight"), room_grid.roomSize.height());
    room_grid_object.insert(QStringLiteral("showRoomIndices"), room_grid.showRoomIndices);
    room_grid_object.insert(QStringLiteral("isCustom"), state.hasCustomRoomGrid());
    json_object.insert(QStringLiteral("roomGrid"), room_grid_object);

    // Aggregate project totals.
    QJsonObject totals_object;
    totals_object.insert(QStringLiteral("banks"), summary.bank_count);
    totals_object.insert(QStringLiteral("chars"), summary.total_chars);
    totals_object.insert(QStringLiteral("charsetBytes"), summary.total_charset_bytes);
    totals_object.insert(QStringLiteral("tiles"), summary.total_tiles);
    totals_object.insert(QStringLiteral("maps"), summary.map_count);
    totals_object.insert(QStringLiteral("uniformMapSizes"), state.hasUniformMapSizes());
    totals_object.insert(QStringLiteral("mapCells"), summary.total_map_cells);
    totals_object.insert(QStringLiteral("entities"), summary.total_entities);
    totals_object.insert(QStringLiteral("zones"), summary.total_zones);
    totals_object.insert(QStringLiteral("entityTypes"), static_cast<int>(entity_types.size()));
    totals_object.insert(QStringLiteral("terrainSets"), static_cast<int>(terrain_sets.size()));
    totals_object.insert(QStringLiteral("tileAnimations"), static_cast<int>(animations.tileAnimations.size()));
    totals_object.insert(QStringLiteral("charCycles"), static_cast<int>(animations.charCycles.size()));
    totals_object.insert(QStringLiteral("assignedMaterials"), summary.total_assigned_materials);
    totals_object.insert(QStringLiteral("assignedTileTags"), summary.total_assigned_tile_tags);
    totals_object.insert(QStringLiteral("namedTiles"), summary.total_named_tiles);
    json_object.insert(QStringLiteral("totals"), totals_object);

    // Export configuration (`VChar64Header`, `VChar64V5ExtHeader`, `XOPT`, `KERN`/`CHMT`/`TLTG`).
    QJsonObject export_object;
    export_object.insert(QStringLiteral("format"), QString::fromLatin1(ExportFormatName(export_properties.format)));
    export_object.insert(
        QStringLiteral("asmDialect"),
        QString::fromLatin1(vchar64::GetAsmDialectSpec(export_properties.asmDialect).cliName));
    export_object.insert(
        QStringLiteral("mapExportOrder"),
        QString::fromLatin1(MapExportOrderName(export_properties.mapExportOrder)));
    export_object.insert(
        QStringLiteral("mapWidth"),
        QString::fromLatin1(MapExportWidthName(export_properties.mapWidth)));
    export_object.insert(QStringLiteral("rleCompressMap"), export_properties.rleCompressMap);
    export_object.insert(QStringLiteral("bundleSingleFile"), export_properties.bundleSingleFile);
    export_object.insert(
        QStringLiteral("entitySortOrder"),
        QString::fromLatin1(EntitySortOrderName(export_properties.entitySortOrder)));
    export_object.insert(QStringLiteral("featuresMask"), static_cast<int>(export_properties.features));
    export_object.insert(QStringLiteral("featuresMaskHex"), FormatHexMask(export_properties.features, 4));
    QJsonArray sections_array;
    for (const QString& section_name : summary.enabled_sections) {
        sections_array.append(section_name);
    }
    export_object.insert(QStringLiteral("enabledSections"), sections_array);
    QJsonObject addresses_object;
    addresses_object.insert(QStringLiteral("charset"), static_cast<int>(export_properties.addresses[0]));
    addresses_object.insert(QStringLiteral("map"), static_cast<int>(export_properties.addresses[1]));
    addresses_object.insert(QStringLiteral("colors"), static_cast<int>(export_properties.addresses[2]));
    addresses_object.insert(QStringLiteral("tiles"), static_cast<int>(export_properties.addresses[3]));
    addresses_object.insert(QStringLiteral("screenColors"), static_cast<int>(export_properties.addresses[4]));
    addresses_object.insert(QStringLiteral("kerning"), static_cast<int>(export_properties.addresses[5]));
    addresses_object.insert(QStringLiteral("materials"), static_cast<int>(export_properties.addresses[6]));
    addresses_object.insert(QStringLiteral("tileTags"), static_cast<int>(export_properties.addresses[7]));
    addresses_object.insert(QStringLiteral("entities"), static_cast<int>(export_properties.entitiesAddress));
    export_object.insert(QStringLiteral("addresses"), addresses_object);
    QJsonObject addresses_hex_object;
    addresses_hex_object.insert(QStringLiteral("charset"), FormatHexAddress(export_properties.addresses[0]));
    addresses_hex_object.insert(QStringLiteral("map"), FormatHexAddress(export_properties.addresses[1]));
    addresses_hex_object.insert(QStringLiteral("colors"), FormatHexAddress(export_properties.addresses[2]));
    addresses_hex_object.insert(QStringLiteral("tiles"), FormatHexAddress(export_properties.addresses[3]));
    addresses_hex_object.insert(QStringLiteral("screenColors"), FormatHexAddress(export_properties.addresses[4]));
    addresses_hex_object.insert(QStringLiteral("kerning"), FormatHexAddress(export_properties.addresses[5]));
    addresses_hex_object.insert(QStringLiteral("materials"), FormatHexAddress(export_properties.addresses[6]));
    addresses_hex_object.insert(QStringLiteral("tileTags"), FormatHexAddress(export_properties.addresses[7]));
    addresses_hex_object.insert(QStringLiteral("entities"), FormatHexAddress(export_properties.entitiesAddress));
    export_object.insert(QStringLiteral("addressesHex"), addresses_hex_object);
    json_object.insert(QStringLiteral("export"), export_object);

    // Font kerning (`KERN`).
    QJsonObject kerning_object;
    kerning_object.insert(QStringLiteral("enabled"), kerning.enabled);
    kerning_object.insert(QStringLiteral("defaultTrackingPx"), static_cast<int>(kerning.defaultTrackingPx));
    kerning_object.insert(QStringLiteral("glyphCount"), static_cast<int>(kerning.glyphs.size()));
    kerning_object.insert(QStringLiteral("labeledGlyphCount"), summary.labeled_kerning_glyphs);
    kerning_object.insert(QStringLiteral("pairCount"), static_cast<int>(kerning.pairs.size()));
    kerning_object.insert(QStringLiteral("binaryBytes"), static_cast<qint64>(state.exportKerningByteCount()));
    json_object.insert(QStringLiteral("kerning"), kerning_object);

    // Material palette (`MTNM`) and character material usage (`CHMT`).
    QJsonObject materials_object;
    materials_object.insert(QStringLiteral("isCustom"), state.hasCustomMaterialPalette());
    materials_object.insert(QStringLiteral("namedCount"), summary.named_materials);
    materials_object.insert(QStringLiteral("assignedChars"), summary.total_assigned_materials);
    QJsonArray material_entries_array;
    for (int id = 0; id < vchar64::MaterialPalette::kMaterialCount; ++id) {
        QJsonObject entry_object;
        entry_object.insert(QStringLiteral("id"), id);
        entry_object.insert(QStringLiteral("name"), material_palette.nameForId(id));
        entry_object.insert(QStringLiteral("macro"), material_palette.macroIdentifier(id));
        entry_object.insert(QStringLiteral("color"), FormatHexColor(material_palette.colorForId(id), true));
        entry_object.insert(
            QStringLiteral("assignedChars"),
            summary.total_material_counts[static_cast<size_t>(id)]);
        material_entries_array.append(entry_object);
    }
    materials_object.insert(QStringLiteral("entries"), material_entries_array);
    json_object.insert(QStringLiteral("materialPalette"), materials_object);

    // Terrain sets (`TRRN`).
    QJsonArray terrain_sets_array;
    for (size_t set_index = 0U; set_index < terrain_sets.size(); ++set_index) {
        const vchar64::TerrainSet& terrain_set = terrain_sets[set_index];
        QJsonObject set_object;
        set_object.insert(QStringLiteral("index"), static_cast<int>(set_index));
        set_object.insert(QStringLiteral("name"), terrain_set.name);
        set_object.insert(QStringLiteral("bank"), terrain_set.bankIndex);
        set_object.insert(
            QStringLiteral("matchType"),
            QString::fromLatin1(TerrainMatchTypeName(terrain_set.matchType)));
        set_object.insert(QStringLiteral("emptyTile"), static_cast<int>(terrain_set.emptyTile));
        set_object.insert(QStringLiteral("taggedTileCount"), static_cast<int>(terrain_set.tileMasks.size()));
        QJsonArray terrains_array;
        for (size_t terrain_index = 0U; terrain_index < terrain_set.terrains.size(); ++terrain_index) {
            const vchar64::TerrainEntry& entry = terrain_set.terrains[terrain_index];
            QJsonObject terrain_object;
            terrain_object.insert(QStringLiteral("id"), static_cast<int>(terrain_index + 1U));
            terrain_object.insert(QStringLiteral("name"), entry.name);
            terrain_object.insert(QStringLiteral("color"), FormatHexColor(entry.color, false));
            terrains_array.append(terrain_object);
        }
        set_object.insert(QStringLiteral("terrains"), terrains_array);
        terrain_sets_array.append(set_object);
    }
    json_object.insert(QStringLiteral("terrainSets"), terrain_sets_array);

    // Entity types (`ENTY`).
    QJsonArray entity_types_array;
    for (const vchar64::EntityType& entity_type : entity_types) {
        QJsonObject type_object;
        type_object.insert(QStringLiteral("typeId"), static_cast<int>(entity_type.typeId));
        type_object.insert(QStringLiteral("name"), entity_type.name);
        type_object.insert(QStringLiteral("macro"), entity_type.macroIdentifier());
        type_object.insert(QStringLiteral("color"), FormatHexColor(entity_type.color, false));
        type_object.insert(QStringLiteral("paramCount"), static_cast<int>(entity_type.paramCount));
        QJsonArray param_names_array;
        QJsonArray default_params_array;
        for (size_t param_index = 0U; param_index < static_cast<size_t>(vchar64::EntityType::kMaxParams); ++param_index) {
            param_names_array.append(entity_type.paramNames[param_index]);
            default_params_array.append(static_cast<int>(entity_type.defaultParams[param_index]));
        }
        type_object.insert(QStringLiteral("paramNames"), param_names_array);
        type_object.insert(QStringLiteral("defaultParams"), default_params_array);
        entity_types_array.append(type_object);
    }
    json_object.insert(QStringLiteral("entityTypes"), entity_types_array);

    // Animations (`ANIM`).
    QJsonObject animations_object;
    animations_object.insert(
        QStringLiteral("videoStandard"),
        QString::fromLatin1(VideoStandardCliName(animations.videoStandard)));
    animations_object.insert(
        QStringLiteral("frameIntervalMs"),
        vchar64::VideoStandardFrameIntervalMs(animations.videoStandard));
    QJsonArray tile_anims_array;
    for (size_t anim_index = 0U; anim_index < animations.tileAnimations.size(); ++anim_index) {
        const vchar64::TileAnimation& anim = animations.tileAnimations[anim_index];
        QJsonObject anim_object;
        anim_object.insert(QStringLiteral("index"), static_cast<int>(anim_index));
        anim_object.insert(QStringLiteral("name"), anim.name);
        anim_object.insert(QStringLiteral("bank"), anim.bankIndex);
        anim_object.insert(QStringLiteral("sourceTile"), static_cast<int>(anim.sourceTile));
        anim_object.insert(QStringLiteral("pingPong"), anim.pingPong);
        anim_object.insert(QStringLiteral("frameCount"), static_cast<int>(anim.frames.size()));
        anim_object.insert(
            QStringLiteral("loopFrames"),
            static_cast<qint64>(vchar64::ComputeTileAnimationLoopFrames(anim)));
        QJsonArray frames_array;
        for (const vchar64::TileAnimationFrame& frame : anim.frames) {
            QJsonObject frame_object;
            frame_object.insert(QStringLiteral("tile"), static_cast<int>(frame.tileIndex));
            frame_object.insert(QStringLiteral("duration"), static_cast<int>(frame.durationFrames));
            frames_array.append(frame_object);
        }
        anim_object.insert(QStringLiteral("frames"), frames_array);
        tile_anims_array.append(anim_object);
    }
    animations_object.insert(QStringLiteral("tileAnimations"), tile_anims_array);
    QJsonArray char_cycles_array;
    for (size_t cycle_index = 0U; cycle_index < animations.charCycles.size(); ++cycle_index) {
        const vchar64::CharCycleAnimation& cycle = animations.charCycles[cycle_index];
        QJsonObject cycle_object;
        cycle_object.insert(QStringLiteral("index"), static_cast<int>(cycle_index));
        cycle_object.insert(QStringLiteral("name"), cycle.name);
        cycle_object.insert(QStringLiteral("bank"), cycle.bankIndex);
        cycle_object.insert(QStringLiteral("charIndex"), static_cast<int>(cycle.charIndex));
        cycle_object.insert(
            QStringLiteral("direction"),
            QString::fromLatin1(CycleDirectionName(cycle.direction)));
        cycle_object.insert(QStringLiteral("intervalFrames"), static_cast<int>(cycle.intervalFrames));
        cycle_object.insert(QStringLiteral("multicolor"), cycle.multicolor);
        char_cycles_array.append(cycle_object);
    }
    animations_object.insert(QStringLiteral("charCycles"), char_cycles_array);
    json_object.insert(QStringLiteral("animations"), animations_object);

    // Always emit all Charset/Tileset banks (`0..bankCount()-1`).
    QJsonArray banks_array;
    for (int bank_index = 0; bank_index < summary.bank_count; ++bank_index) {
        const State::TileProperties bank_properties = state.tilePropertiesForBank(bank_index);
        const BankMetrics& metrics = summary.bank_metrics[static_cast<size_t>(bank_index)];
        QJsonObject bank_object;
        bank_object.insert(QStringLiteral("index"), bank_index);
        bank_object.insert(QStringLiteral("name"), state.bankName(bank_index));
        bank_object.insert(QStringLiteral("customName"), state.rawBankName(bank_index));
        bank_object.insert(
            QStringLiteral("mode"),
            QString::fromLatin1(CharacterModeName(state.characterModeForBank(bank_index))));
        bank_object.insert(
            QStringLiteral("colorMode"),
            QString::fromLatin1(ForegroundColorModeName(state.foregroundColorModeForBank(bank_index))));
        bank_object.insert(QStringLiteral("chars"), state.activeCharCountForBank(bank_index));
        bank_object.insert(
            QStringLiteral("charsetBytes"),
            static_cast<qint64>(state.getCharsetBufferForBank(bank_index).size()));
        bank_object.insert(QStringLiteral("tiles"), state.maxTilesForBank(bank_index));
        bank_object.insert(QStringLiteral("tileWidth"), bank_properties.size.width());
        bank_object.insert(QStringLiteral("tileHeight"), bank_properties.size.height());
        bank_object.insert(
            QStringLiteral("tileLayoutMode"),
            QString::fromLatin1(TileLayoutModeName(bank_properties.layoutMode)));
        bank_object.insert(QStringLiteral("tileInterleaved"), bank_properties.interleaved);
        bank_object.insert(QStringLiteral("arbitraryLayout"), state.isArbitraryTileLayoutForBank(bank_index));
        bank_object.insert(
            QStringLiteral("tileTableEntries"),
            static_cast<int>(state.getTileTableForBank(bank_index).size()));
        bank_object.insert(QStringLiteral("referenceCount"), state.bankReferenceCount(bank_index));
        bank_object.insert(QStringLiteral("nonDefaultCharColors"), metrics.non_default_char_colors);
        bank_object.insert(QStringLiteral("nonDefaultCharScreenColors"), metrics.non_default_char_screen_colors);
        bank_object.insert(QStringLiteral("nonDefaultTileColors"), metrics.non_default_tile_colors);
        bank_object.insert(QStringLiteral("nonDefaultTileScreenColors"), metrics.non_default_tile_screen_colors);
        bank_object.insert(QStringLiteral("assignedMaterials"), metrics.assigned_materials);
        bank_object.insert(QStringLiteral("assignedTileTags"), metrics.assigned_tile_tags);
        bank_object.insert(QStringLiteral("uniqueTileTags"), metrics.unique_tile_tags);
        bank_object.insert(QStringLiteral("namedTileCount"), static_cast<int>(metrics.named_tiles.size()));
        QJsonArray named_tiles_array;
        for (const auto& [tile_index, tile_name] : metrics.named_tiles) {
            QJsonObject named_tile_object;
            named_tile_object.insert(QStringLiteral("index"), tile_index);
            named_tile_object.insert(QStringLiteral("name"), tile_name);
            named_tiles_array.append(named_tile_object);
        }
        bank_object.insert(QStringLiteral("namedTiles"), named_tiles_array);
        banks_array.append(bank_object);
    }
    json_object.insert(QStringLiteral("banks"), banks_array);

    // Per-map metadata (`MNAM`, `MCOL`, `RCOL`, `MBNK`, `RBNK`, `MSCR`, `ENTY`).
    QJsonArray maps_array;
    for (int map_index = 0; map_index < summary.map_count; ++map_index) {
        const QSize map_size = state.getMapSize(map_index);
        const State::MapColorOverride& map_color_override = state.mapColorOverride(map_index);
        const State::RoomColorMap& room_color_overrides = state.roomColorOverridesForMap(map_index);
        const State::RoomBankMap& room_bank_overrides = state.roomBankOverridesForMap(map_index);
        const vchar64::MapEntityLayer& entity_layer = state.entityLayer(map_index);
        const bool has_screen_color_map = (state.screenColorMapAt(map_index) != nullptr);

        QJsonObject map_object;
        map_object.insert(QStringLiteral("index"), map_index);
        map_object.insert(QStringLiteral("name"), state.getMapName(map_index));
        map_object.insert(QStringLiteral("width"), map_size.width());
        map_object.insert(QStringLiteral("height"), map_size.height());
        map_object.insert(
            QStringLiteral("cells"),
            static_cast<qint64>(map_size.width()) * static_cast<qint64>(map_size.height()));
        map_object.insert(QStringLiteral("roomCount"), state.roomCountForMap(map_index));
        map_object.insert(QStringLiteral("colorOverride"), map_color_override.enabled);
        if (map_color_override.enabled) {
            map_object.insert(
                QStringLiteral("colorOverridePens"),
                PenColorsToJsonArray(map_color_override.penColors));
        }
        map_object.insert(
            QStringLiteral("roomColorOverrides"),
            static_cast<int>(room_color_overrides.size()));
        QJsonArray room_colors_array;
        for (const auto& [room_id, room_override] : room_color_overrides) {
            QJsonObject room_color_object;
            room_color_object.insert(QStringLiteral("room"), room_id);
            room_color_object.insert(QStringLiteral("enabled"), room_override.enabled);
            room_color_object.insert(
                QStringLiteral("pens"),
                PenColorsToJsonArray(room_override.penColors));
            room_colors_array.append(room_color_object);
        }
        map_object.insert(QStringLiteral("roomColorOverrideDetails"), room_colors_array);
        map_object.insert(QStringLiteral("bank"), state.mapBankIndex(map_index));
        map_object.insert(
            QStringLiteral("mode"),
            QString::fromLatin1(CharacterModeName(state.characterModeForMap(map_index))));
        map_object.insert(
            QStringLiteral("colorMode"),
            QString::fromLatin1(ForegroundColorModeName(state.foregroundColorModeForMap(map_index))));
        map_object.insert(QStringLiteral("hasScreenColorMap"), has_screen_color_map);
        map_object.insert(
            QStringLiteral("roomBankOverrides"),
            static_cast<int>(room_bank_overrides.size()));
        QJsonArray room_banks_array;
        for (const auto& [room_id, bank_index] : room_bank_overrides) {
            QJsonObject room_bank_object;
            room_bank_object.insert(QStringLiteral("room"), room_id);
            room_bank_object.insert(QStringLiteral("bank"), bank_index);
            room_banks_array.append(room_bank_object);
        }
        map_object.insert(QStringLiteral("roomBankOverrideDetails"), room_banks_array);
        map_object.insert(QStringLiteral("entities"), static_cast<int>(entity_layer.entities.size()));
        map_object.insert(QStringLiteral("zones"), static_cast<int>(entity_layer.zones.size()));
        QJsonArray entities_array;
        for (const vchar64::MapEntity& entity : entity_layer.entities) {
            QJsonObject entity_object;
            entity_object.insert(QStringLiteral("x"), static_cast<int>(entity.x));
            entity_object.insert(QStringLiteral("y"), static_cast<int>(entity.y));
            entity_object.insert(QStringLiteral("typeId"), static_cast<int>(entity.typeId));
            entity_object.insert(QStringLiteral("typeName"), ResolveEntityTypeName(state, entity.typeId));
            QJsonArray params_array;
            for (uint8_t param_value : entity.params) {
                params_array.append(static_cast<int>(param_value));
            }
            entity_object.insert(QStringLiteral("params"), params_array);
            entities_array.append(entity_object);
        }
        map_object.insert(QStringLiteral("entityInstances"), entities_array);
        QJsonArray zones_array;
        for (const vchar64::MapTriggerZone& zone : entity_layer.zones) {
            QJsonObject zone_object;
            zone_object.insert(QStringLiteral("name"), zone.name);
            zone_object.insert(QStringLiteral("tag"), static_cast<int>(zone.tag));
            zone_object.insert(QStringLiteral("x"), static_cast<int>(zone.x));
            zone_object.insert(QStringLiteral("y"), static_cast<int>(zone.y));
            zone_object.insert(QStringLiteral("width"), static_cast<int>(zone.width));
            zone_object.insert(QStringLiteral("height"), static_cast<int>(zone.height));
            zones_array.append(zone_object);
        }
        map_object.insert(QStringLiteral("triggerZones"), zones_array);
        maps_array.append(map_object);
    }
    json_object.insert(QStringLiteral("maps"), maps_array);
    return json_object;
}

// Writes the complete human-readable plain-text report for `state`, `report`,
// and `summary` to stdout.
void PrintInfoText(
    const State& state,
    const QString& project_path,
    const vchar64::ImportReport& report,
    const ProjectInfoSummary& summary)
{
    const vchar64::ContainerInfo& container = report.container;
    const vchar64::HardwareProfile& hardware = state.hardwareProfile();
    const vchar64::KeyMapConfig& keymap = state.keyMapConfig();
    const State::RoomGridConfig& room_grid = state.roomGrid();
    const State::ExportProperties export_properties = state.exportProperties();
    const vchar64::FontKerningTable& kerning = state.fontKerning();
    const vchar64::MaterialPalette& material_palette = state.materialPalette();
    const std::vector<vchar64::TerrainSet>& terrain_sets = state.terrainSets();
    const std::vector<vchar64::EntityType>& entity_types = state.entityTypes();
    const vchar64::AnimationSet& animations = state.animationSet();

    std::cout << "Project: " << project_path.toStdString() << "\n";
    std::cout << "File:    " << summary.file_size << " bytes (" << report.bytesRead << " bytes read)\n";
    std::cout << "Format:  "
              << (container.format.isEmpty() ? std::string("unknown") : container.format.toStdString());
    if (container.formatVersion > 0U) {
        std::cout << " v" << static_cast<int>(container.formatVersion);
    }
    if (container.format == QLatin1StringView("prg")) {
        std::cout << " (load-addr: " << FormatHexAddress(container.prgLoadAddress).toStdString() << ")";
    }
    std::cout << "\n";

    if (container.hasVChar64Header) {
        std::cout << "Header:  map-cell: " << (static_cast<int>(container.mapCellWidth) * 8) << "-bit"
                  << ", tile-table-cell: " << (static_cast<int>(container.tileTableCellWidth) * 8) << "-bit"
                  << ", colors-count: " << container.colorsCount
                  << ", screen-colors: " << (container.hasScreenColors ? "yes" : "no")
                  << ", map-sizes: " << (container.variableMapSizes ? "variable" : "uniform")
                  << ", per-map-screen-colors: " << (container.perMapScreenColors ? "yes" : "no")
                  << ", v6-flags: " << FormatHexMask(container.v6Flags, 2).toStdString() << "\n";
    }

    if (container.chunks.empty()) {
        std::cout << "Chunks:  0 (none)\n";
    } else {
        std::cout << "Chunks:  " << container.chunks.size()
                  << " (" << summary.total_chunk_bytes << " bytes total)\n";
        for (const vchar64::MetadataChunkInfo& chunk : container.chunks) {
            std::cout << "  " << chunk.id.toStdString() << " (" << chunk.payloadBytes << " B";
            if (!chunk.recognized) {
                std::cout << ", unrecognized";
            }
            std::cout << ")\n";
        }
    }

    if (!report.warnings.isEmpty()) {
        std::cout << "Warnings: " << report.warnings.size() << "\n";
        for (const QString& warning : report.warnings) {
            std::cout << "  - " << warning.toStdString() << "\n";
        }
    }

    std::cout << "Target:  " << hardware.displayName
              << " (" << hardware.cliName
              << ", cpu: " << hardware.cpuFamily
              << ", screen: " << hardware.defaultScreenChars.width() << "x" << hardware.defaultScreenChars.height()
              << ", palette: " << hardware.nativePaletteSize << ")\n";
    std::cout << "KeyMap:  " << vchar64::KeyMapPresetDisplayName(keymap.preset)
              << " (" << KeyMapPresetCliName(keymap.preset)
              << ", legacy: " << KeyboardMappingName(state.getKeyboardMapping());
    if (!keymap.customName.isEmpty()) {
        std::cout << ", custom: \"" << keymap.customName.toStdString() << "\"";
    }
    std::cout << ")\n";
    std::cout << "Mode:    " << CharacterModeName(state.characterMode())
              << " (color: " << ForegroundColorModeName(state.getForegroundColorMode()) << ")\n";
    std::cout << "Colors:  BG0($D021)=" << static_cast<int>(summary.base_pens[0])
              << ", MC1/BG1($D022)=" << static_cast<int>(summary.base_pens[1])
              << ", MC2/BG2($D023)=" << static_cast<int>(summary.base_pens[2])
              << ", FG($D800)=" << static_cast<int>(summary.base_pens[3])
              << ", BG3($D024)=" << static_cast<int>(summary.base_pens[4]) << "\n";
    std::cout << "Chars:   " << state.activeCharCount();
    if (summary.bank_count > 1) {
        std::cout << " (total across " << summary.bank_count << " banks: " << summary.total_chars
                  << ", " << summary.total_charset_bytes << " bytes)";
    } else {
        std::cout << " (" << summary.total_charset_bytes << " bytes)";
    }
    std::cout << "\n";
    std::cout << "Tiles:   " << state.maxTiles()
              << " (" << state.tileProperties().size.width() << "x" << state.tileProperties().size.height()
              << ", " << TileLayoutModeName(state.tileProperties().layoutMode)
              << ", interleaved: " << state.tileProperties().interleaved << ")";
    if (summary.bank_count > 1) {
        std::cout << " (total across " << summary.bank_count << " banks: " << summary.total_tiles << ")";
    }
    std::cout << "\n";
    std::cout << "Rooms:   " << (room_grid.enabled ? "enabled" : "disabled")
              << " (" << room_grid.roomSize.width() << "x" << room_grid.roomSize.height()
              << " tiles, show-indices: " << (room_grid.showRoomIndices ? "yes" : "no") << ")\n";

    std::cout << "Export:  format=" << ExportFormatName(export_properties.format)
              << ", dialect=" << vchar64::GetAsmDialectSpec(export_properties.asmDialect).cliName
              << ", map-order=" << MapExportOrderName(export_properties.mapExportOrder)
              << ", map-width=" << MapExportWidthName(export_properties.mapWidth)
              << ", rle=" << (export_properties.rleCompressMap ? "yes" : "no")
              << ", bundle=" << (export_properties.bundleSingleFile ? "yes" : "no")
              << ", entity-sort=" << EntitySortOrderName(export_properties.entitySortOrder) << "\n";
    std::cout << "  Features:  " << FormatHexMask(export_properties.features, 4).toStdString()
              << " [" << summary.enabled_sections.join(QStringLiteral(", ")).toStdString() << "]\n";
    std::cout << "  Addresses: charset=" << FormatHexAddress(export_properties.addresses[0]).toStdString()
              << ", map=" << FormatHexAddress(export_properties.addresses[1]).toStdString()
              << ", colors=" << FormatHexAddress(export_properties.addresses[2]).toStdString()
              << ", tiles=" << FormatHexAddress(export_properties.addresses[3]).toStdString()
              << ", screen-colors=" << FormatHexAddress(export_properties.addresses[4]).toStdString()
              << ", kerning=" << FormatHexAddress(export_properties.addresses[5]).toStdString()
              << ", materials=" << FormatHexAddress(export_properties.addresses[6]).toStdString()
              << ", tile-tags=" << FormatHexAddress(export_properties.addresses[7]).toStdString()
              << ", entities=" << FormatHexAddress(export_properties.entitiesAddress).toStdString() << "\n";

    if (kerning.enabled) {
        std::cout << "Kerning: enabled (tracking: " << static_cast<int>(kerning.defaultTrackingPx)
                  << " px, glyphs: " << kerning.glyphs.size()
                  << ", labeled: " << summary.labeled_kerning_glyphs
                  << ", pairs: " << kerning.pairs.size()
                  << ", binary: " << state.exportKerningByteCount() << " B)\n";
    } else {
        std::cout << "Kerning: disabled\n";
    }

    std::cout << "Materials: " << (state.hasCustomMaterialPalette() ? "custom" : "default")
              << " palette (" << summary.named_materials << " named, "
              << summary.total_assigned_materials << " chars assigned)\n";
    for (int id = 0; id < vchar64::MaterialPalette::kMaterialCount; ++id) {
        const QString mat_name = material_palette.nameForId(id);
        const int assigned = summary.total_material_counts[static_cast<size_t>(id)];
        if (mat_name.isEmpty() && assigned == 0 && !state.hasCustomMaterialPalette()) {
            continue;
        }
        const QString macro = material_palette.macroIdentifier(id);
        std::cout << "  [" << id << "] "
                  << (mat_name.isEmpty() ? std::string("(unnamed)") : mat_name.toStdString());
        if (!macro.isEmpty()) {
            std::cout << " (" << macro.toStdString() << ")";
        }
        std::cout << " " << FormatHexColor(material_palette.colorForId(id), true).toStdString();
        if (assigned > 0) {
            std::cout << " - " << assigned << " chars";
        }
        std::cout << "\n";
    }

    std::cout << "Terrains: " << terrain_sets.size() << " set(s)\n";
    for (size_t set_index = 0U; set_index < terrain_sets.size(); ++set_index) {
        const vchar64::TerrainSet& terrain_set = terrain_sets[set_index];
        std::cout << "  [" << set_index << "] " << terrain_set.name.toStdString()
                  << " (bank: " << terrain_set.bankIndex
                  << ", " << TerrainMatchTypeName(terrain_set.matchType)
                  << ", empty-tile: " << terrain_set.emptyTile
                  << ", terrains: " << terrain_set.terrains.size()
                  << ", tagged-tiles: " << terrain_set.tileMasks.size() << ")\n";
        if (!terrain_set.terrains.empty()) {
            std::cout << "      terrains:";
            for (size_t terrain_index = 0U; terrain_index < terrain_set.terrains.size(); ++terrain_index) {
                std::cout << (terrain_index == 0U ? " " : ", ")
                          << "[" << (terrain_index + 1U) << "] " << terrain_set.terrains[terrain_index].name.toStdString()
                          << " (" << FormatHexColor(terrain_set.terrains[terrain_index].color, false).toStdString() << ")";
            }
            std::cout << "\n";
        }
    }

    std::cout << "Entities: " << entity_types.size() << " type(s), "
              << summary.total_entities << " placed, " << summary.total_zones << " zone(s)\n";
    for (const vchar64::EntityType& entity_type : entity_types) {
        std::cout << "  [" << static_cast<int>(entity_type.typeId) << "] "
                  << entity_type.name.toStdString()
                  << " (" << entity_type.macroIdentifier().toStdString()
                  << ", " << FormatHexColor(entity_type.color, false).toStdString()
                  << ", params: " << static_cast<int>(entity_type.paramCount);
        if (entity_type.paramCount > 0U) {
            std::cout << " [";
            const size_t active_params = std::min<size_t>(
                entity_type.paramCount,
                static_cast<size_t>(vchar64::EntityType::kMaxParams));
            for (size_t param_index = 0U; param_index < active_params; ++param_index) {
                if (param_index > 0U) {
                    std::cout << ", ";
                }
                std::cout << entity_type.paramNames[param_index].toStdString()
                          << "=" << static_cast<int>(entity_type.defaultParams[param_index]);
            }
            std::cout << "]";
        }
        std::cout << ")\n";
    }

    std::cout << "Anims:   " << animations.tileAnimations.size()
              << " tile, " << animations.charCycles.size() << " char-cycles ("
              << VideoStandardDisplayName(animations.videoStandard) << ")\n";
    for (size_t anim_index = 0U; anim_index < animations.tileAnimations.size(); ++anim_index) {
        const vchar64::TileAnimation& anim = animations.tileAnimations[anim_index];
        std::cout << "  Tile [" << anim_index << "] " << anim.name.toStdString()
                  << " (bank: " << anim.bankIndex
                  << ", source-tile: " << anim.sourceTile
                  << ", " << (anim.pingPong ? "ping-pong" : "forward")
                  << ", frames: " << anim.frames.size()
                  << ", loop: " << vchar64::ComputeTileAnimationLoopFrames(anim) << " ticks)";
        if (!anim.frames.empty()) {
            std::cout << ": ";
            for (size_t frame_index = 0U; frame_index < anim.frames.size(); ++frame_index) {
                if (frame_index > 0U) {
                    std::cout << ", ";
                }
                std::cout << anim.frames[frame_index].tileIndex << "(" << anim.frames[frame_index].durationFrames << ")";
            }
        }
        std::cout << "\n";
    }
    for (size_t cycle_index = 0U; cycle_index < animations.charCycles.size(); ++cycle_index) {
        const vchar64::CharCycleAnimation& cycle = animations.charCycles[cycle_index];
        std::cout << "  CharCycle [" << cycle_index << "] " << cycle.name.toStdString()
                  << " (bank: " << cycle.bankIndex
                  << ", char: " << cycle.charIndex
                  << ", dir: " << CycleDirectionName(cycle.direction)
                  << ", interval: " << cycle.intervalFrames << " frames"
                  << ", shift: " << (cycle.multicolor ? "2bpp-mc" : "1bpp") << ")\n";
    }

    // Always list all banks (`0..bankCount()-1`), keeping the exact header and
    // summary line format expected by existing tooling and unit tests.
    std::cout << "Banks:   " << summary.bank_count << "\n";
    for (int bank_index = 0; bank_index < summary.bank_count; ++bank_index) {
        const State::TileProperties bank_properties = state.tilePropertiesForBank(bank_index);
        const BankMetrics& metrics = summary.bank_metrics[static_cast<size_t>(bank_index)];
        std::cout << "  [" << bank_index << "] " << state.bankName(bank_index).toStdString()
                  << " (" << CharacterModeName(state.characterModeForBank(bank_index))
                  << ", " << ForegroundColorModeName(state.foregroundColorModeForBank(bank_index))
                  << ", " << state.activeCharCountForBank(bank_index) << " chars"
                  << ", " << bank_properties.size.width() << "x" << bank_properties.size.height()
                  << " " << TileLayoutModeName(bank_properties.layoutMode)
                  << ", tiles: " << state.maxTilesForBank(bank_index) << ")\n";
        std::cout << "      bytes: " << state.getCharsetBufferForBank(bank_index).size()
                  << ", interleaved: " << bank_properties.interleaved
                  << ", tile-table: " << state.getTileTableForBank(bank_index).size()
                  << ", refs: " << state.bankReferenceCount(bank_index)
                  << ", char-colors: " << metrics.non_default_char_colors << " non-default"
                  << ", tile-colors: " << metrics.non_default_tile_colors << " non-default";
        if (state.isBitmapModeForBank(bank_index)) {
            std::cout << ", char-screen-colors: " << metrics.non_default_char_screen_colors << " non-default"
                      << ", tile-screen-colors: " << metrics.non_default_tile_screen_colors << " non-default";
        }
        std::cout << ", materials: " << metrics.assigned_materials
                  << ", tile-tags: " << metrics.assigned_tile_tags
                  << ", named-tiles: " << metrics.named_tiles.size() << "\n";
        if (!metrics.named_tiles.empty()) {
            std::cout << "      tile-names:";
            for (size_t named_tile_index = 0U; named_tile_index < metrics.named_tiles.size(); ++named_tile_index) {
                std::cout << (named_tile_index == 0U ? " " : ", ")
                          << "[" << metrics.named_tiles[named_tile_index].first << "]=\""
                          << metrics.named_tiles[named_tile_index].second.toStdString() << "\"";
            }
            std::cout << "\n";
        }
    }

    std::cout << "Maps:    " << summary.map_count
              << " (sizes: " << (state.hasUniformMapSizes() ? "uniform" : "variable")
              << ", total cells: " << summary.total_map_cells << ")\n";
    for (int map_index = 0; map_index < summary.map_count; ++map_index) {
        const QSize map_size = state.getMapSize(map_index);
        const qint64 map_cells = static_cast<qint64>(map_size.width()) * static_cast<qint64>(map_size.height());
        const QString name = state.getMapName(map_index);
        const State::MapColorOverride& map_color_override = state.mapColorOverride(map_index);
        const State::RoomColorMap& room_color_overrides = state.roomColorOverridesForMap(map_index);
        const State::RoomBankMap& room_bank_overrides = state.roomBankOverridesForMap(map_index);
        const vchar64::MapEntityLayer& entity_layer = state.entityLayer(map_index);
        const bool has_screen_color_map = (state.screenColorMapAt(map_index) != nullptr);

        std::cout << "  [" << map_index << "] "
                  << (name.isEmpty() ? QStringLiteral("Map %1").arg(map_index + 1).toStdString() : name.toStdString())
                  << " " << map_size.width() << "x" << map_size.height()
                  << " (" << map_cells << " cells"
                  << ", bank: " << state.mapBankIndex(map_index)
                  << ", mode: " << CharacterModeName(state.characterModeForMap(map_index))
                  << ", color: " << ForegroundColorModeName(state.foregroundColorModeForMap(map_index))
                  << ", screen-colors: " << (has_screen_color_map ? "yes" : "no");
        if (room_grid.enabled) {
            std::cout << ", rooms: " << state.roomCountForMap(map_index);
        }
        std::cout << ", entities: " << entity_layer.entities.size()
                  << ", zones: " << entity_layer.zones.size();
        if (map_color_override.enabled) {
            std::cout << ", color-override: yes";
        }
        if (!room_color_overrides.empty()) {
            std::cout << ", room-colors: " << room_color_overrides.size();
        }
        if (!room_bank_overrides.empty()) {
            std::cout << ", room-banks: " << room_bank_overrides.size();
        }
        std::cout << ")\n";

        if (map_color_override.enabled) {
            std::cout << "      color-override: "
                      << FormatPenColorsCompact(map_color_override.penColors) << "\n";
        }
        if (!room_color_overrides.empty()) {
            std::cout << "      room-color-overrides:";
            bool first = true;
            for (const auto& [room_id, room_override] : room_color_overrides) {
                std::cout << (first ? " " : ", ")
                          << "room " << room_id << "="
                          << FormatPenColorsCompact(room_override.penColors);
                if (!room_override.enabled) {
                    std::cout << "(disabled)";
                }
                first = false;
            }
            std::cout << "\n";
        }
        if (!room_bank_overrides.empty()) {
            std::cout << "      room-bank-overrides:";
            bool first = true;
            for (const auto& [room_id, bank_index] : room_bank_overrides) {
                std::cout << (first ? " " : ", ")
                          << "room " << room_id << "->bank " << bank_index;
                first = false;
            }
            std::cout << "\n";
        }
        for (const vchar64::MapEntity& entity : entity_layer.entities) {
            std::cout << "      entity: (" << entity.x << "," << entity.y << ") type "
                      << static_cast<int>(entity.typeId) << " \""
                      << ResolveEntityTypeName(state, entity.typeId).toStdString()
                      << "\" params=[" << static_cast<int>(entity.params[0])
                      << "," << static_cast<int>(entity.params[1])
                      << "," << static_cast<int>(entity.params[2])
                      << "," << static_cast<int>(entity.params[3]) << "]\n";
        }
        for (const vchar64::MapTriggerZone& zone : entity_layer.zones) {
            std::cout << "      zone: \"" << zone.name.toStdString()
                      << "\" (tag: " << static_cast<int>(zone.tag)
                      << ") at (" << zone.x << "," << zone.y << ") "
                      << zone.width << "x" << zone.height << "\n";
        }
    }
}

// Writes complete project and container metadata for `state` and `report` to
// stdout as indented JSON or plain text, returning the process exit code (0 on
// success).
int RunInfoCommand(
    const State& state,
    const QString& project_path,
    const vchar64::ImportReport& report,
    bool json_output)
{
    const ProjectInfoSummary summary = CollectProjectInfoSummary(state, project_path, report);
    if (json_output) {
        const QJsonObject json_object = BuildInfoJsonObject(state, project_path, report, summary);
        std::cout << QJsonDocument(json_object).toJson(QJsonDocument::Indented).toStdString();
        return 0;
    }
    PrintInfoText(state, project_path, report, summary);
    return 0;
}

} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("vchar64-cli"));
    QCoreApplication::setApplicationVersion(QStringLiteral(VCHAR64_VERSION));

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Headless C64/8-bit asset exporter and inspector for VChar64 projects."));
    parser.addHelpOption();
    parser.addVersionOption();

    parser.addPositionalArgument(QStringLiteral("command"), QStringLiteral("Subcommand: export | info"));
    parser.addPositionalArgument(QStringLiteral("project"), QStringLiteral("Input .vchar64proj / .ctm / .prg / .bin file"));

    const QCommandLineOption out_option(
        QStringList { QStringLiteral("o"), QStringLiteral("out") },
        QStringLiteral("Output base file path or output directory."),
        QStringLiteral("path"));
    const QCommandLineOption format_option(
        QStringList { QStringLiteral("f"), QStringLiteral("format") },
        QStringLiteral("Export format: raw | prg | asm | c."),
        QStringLiteral("format"));
    const QCommandLineOption address_option(
        QStringLiteral("addr"),
        QStringLiteral("Load address for PRG exports (e.g. 0x2000 or $2000)."),
        QStringLiteral("address"));
    const QCommandLineOption dialect_option(
        QStringLiteral("dialect"),
        QStringLiteral("ASM dialect: 64tass | kickasm | ca65 | acme | dasm (default: 64tass)."),
        QStringLiteral("dialect"));
    const QCommandLineOption map_order_option(
        QStringLiteral("map-order"),
        QStringLiteral("Map cell order: row-major | column-major | room-sliced."),
        QStringLiteral("order"));
    const QCommandLineOption rle_option(
        QStringLiteral("rle"),
        QStringLiteral("Compress exported map and color planes with 6502-friendly RLE."));
    const QCommandLineOption no_rle_option(
        QStringLiteral("no-rle"),
        QStringLiteral("Disable RLE compression for exported map and color planes."));
    const QCommandLineOption bundle_option(
        QStringLiteral("bundle"),
        QStringLiteral("Emit all enabled ASM or C sections into a single output file."));
    const QCommandLineOption no_bundle_option(
        QStringLiteral("no-bundle"),
        QStringLiteral("Emit each enabled ASM or C section into a separate output file."));
    const QCommandLineOption sections_option(
        QStringLiteral("sections"),
        QStringLiteral("Comma-separated sections (all | charset,map,colors,char-colors,tiles,screen-colors,materials,tile-tags,kerning,entities)."),
        QStringLiteral("list"));
    const QCommandLineOption ecm_full_charset_option(
        QStringLiteral("ecm-full-charset"),
        QStringLiteral("Export all 256 characters (2,048 bytes) in Extended Color Mode instead of 64."));
    const QCommandLineOption no_ecm_full_charset_option(
        QStringLiteral("no-ecm-full-charset"),
        QStringLiteral("Export only the 64 hardware characters (512 bytes) in Extended Color Mode."));
    const QCommandLineOption entity_sort_option(
        QStringLiteral("entity-sort"),
        QStringLiteral("Entity export sort order: none | x | y | room."),
        QStringLiteral("order"));
    const QCommandLineOption map_width_option(
        QStringLiteral("map-width"),
        QStringLiteral("Map cell width: auto | 8 | 16."),
        QStringLiteral("width"));
    const QCommandLineOption current_map_option(
        QStringLiteral("current-map"),
        QStringLiteral("Export only the specified 0-based map index."),
        QStringLiteral("index"));
    const QCommandLineOption json_option(
        QStringLiteral("json"),
        QStringLiteral("Format 'info' output as JSON."));

    parser.addOptions({
        out_option,
        format_option,
        address_option,
        dialect_option,
        map_order_option,
        rle_option,
        no_rle_option,
        bundle_option,
        no_bundle_option,
        sections_option,
        ecm_full_charset_option,
        no_ecm_full_charset_option,
        entity_sort_option,
        map_width_option,
        current_map_option,
        json_option,
    });

    parser.process(app);

    const QStringList positional = parser.positionalArguments();
    if (positional.size() != 2) {
        std::cerr << "Usage: vchar64-cli <export|info> <project> [options]\n";
        return 2;
    }

    const QString command = positional[0].trimmed().toLower();
    const QString project_path = positional[1];

    const bool is_info_command = (command == QLatin1StringView("info"));
    const bool is_export_command = (command == QLatin1StringView("export"));
    if (!is_info_command && !is_export_command) {
        std::cerr << "Unknown command '" << command.toStdString() << "' (expected 'export' or 'info').\n";
        return 2;
    }

    QString raw_output_path;
    if (is_export_command) {
        if (!parser.isSet(out_option)) {
            std::cerr << "Error: --out <path> is required for 'export'.\n";
            return 2;
        }
        raw_output_path = parser.value(out_option);
        if (raw_output_path.trimmed().isEmpty()) {
            std::cerr << "Error: --out <path> must not be empty.\n";
            return 2;
        }
    }

    State state;
    const vchar64::Result<vchar64::ImportReport> load_result = state.openFile(project_path);
    if (!load_result.isOk()) {
        std::cerr << "Error loading '" << project_path.toStdString() << "': "
                  << load_result.error().detail.toStdString() << "\n";
        return 1;
    }

    if (is_info_command) {
        return RunInfoCommand(state, project_path, load_result.value(), parser.isSet(json_option));
    }

    const QFileInfo input_file_info(project_path);
    const QFileInfo output_file_info(raw_output_path);

    State::ExportProperties export_properties = state.exportProperties();
    if (parser.isSet(address_option)) {
        uint16_t load_address = 0U;
        if (!ParseLoadAddress(parser.value(address_option), &load_address)) {
            std::cerr << "Error: invalid --addr '" << parser.value(address_option).toStdString()
                      << "' (expected $XXXX, 0xXXXX, or 0..65535).\n";
            return 2;
        }
        std::fill_n(
            export_properties.addresses,
            std::size(export_properties.addresses),
            load_address);
        export_properties.entitiesAddress = load_address;
    }
    if (parser.isSet(sections_option)) {
        uint16_t mask = 0U;
        QString sections_error;
        if (!ParseSectionsFlag(parser.value(sections_option), state, &mask, &sections_error)) {
            std::cerr << "Error: " << sections_error.toStdString() << "\n";
            return 2;
        }
        const uint16_t preserved_flags = static_cast<uint16_t>(
            export_properties.features & State::EXPORT_FEATURE_ECM_FULL_CHARSET);
        export_properties.features = static_cast<uint16_t>(mask | preserved_flags);
    }
    if (parser.isSet(ecm_full_charset_option) && parser.isSet(no_ecm_full_charset_option)) {
        std::cerr << "Error: --ecm-full-charset and --no-ecm-full-charset cannot be combined.\n";
        return 2;
    }
    if (parser.isSet(ecm_full_charset_option)) {
        export_properties.features = static_cast<uint16_t>(
            export_properties.features | State::EXPORT_FEATURE_ECM_FULL_CHARSET);
    } else if (parser.isSet(no_ecm_full_charset_option)) {
        export_properties.features = static_cast<uint16_t>(
            export_properties.features & ~State::EXPORT_FEATURE_ECM_FULL_CHARSET);
    }
    if (parser.isSet(dialect_option)) {
        if (!vchar64::ParseAsmDialectName(parser.value(dialect_option), &export_properties.asmDialect)) {
            std::cerr << "Error: invalid --dialect '" << parser.value(dialect_option).toStdString() << "'.\n";
            return 2;
        }
    }
    if (parser.isSet(map_order_option)) {
        if (!vchar64::ParseMapExportOrderName(parser.value(map_order_option), &export_properties.mapExportOrder)) {
            std::cerr << "Error: invalid --map-order '" << parser.value(map_order_option).toStdString() << "'.\n";
            return 2;
        }
    }
    if (parser.isSet(rle_option) && parser.isSet(no_rle_option)) {
        std::cerr << "Error: --rle and --no-rle cannot be combined.\n";
        return 2;
    }
    if (parser.isSet(rle_option)) {
        export_properties.rleCompressMap = true;
    } else if (parser.isSet(no_rle_option)) {
        export_properties.rleCompressMap = false;
    }
    if (parser.isSet(bundle_option) && parser.isSet(no_bundle_option)) {
        std::cerr << "Error: --bundle and --no-bundle cannot be combined.\n";
        return 2;
    }
    if (parser.isSet(bundle_option)) {
        export_properties.bundleSingleFile = true;
    } else if (parser.isSet(no_bundle_option)) {
        export_properties.bundleSingleFile = false;
    }
    if (parser.isSet(entity_sort_option)) {
        if (!vchar64::ParseEntitySortOrderName(parser.value(entity_sort_option), &export_properties.entitySortOrder)) {
            std::cerr << "Error: invalid --entity-sort '" << parser.value(entity_sort_option).toStdString() << "'.\n";
            return 2;
        }
    }
    if (parser.isSet(map_width_option)) {
        const QString width_spec = parser.value(map_width_option).trimmed().toLower();
        if (width_spec == QLatin1StringView("auto")) {
            export_properties.mapWidth = State::MapExportWidth::kAuto;
        } else if (width_spec == QLatin1StringView("8")) {
            export_properties.mapWidth = State::MapExportWidth::k8Bit;
        } else if (width_spec == QLatin1StringView("16")) {
            export_properties.mapWidth = State::MapExportWidth::k16Bit;
        } else {
            std::cerr << "Error: invalid --map-width '" << width_spec.toStdString() << "' (expected auto|8|16).\n";
            return 2;
        }
    }
    if (parser.isSet(current_map_option)) {
        bool parsed_ok = false;
        const int map_index = parser.value(current_map_option).toInt(&parsed_ok);
        if (!parsed_ok || map_index < 0 || map_index >= state.getMapCount()) {
            std::cerr << "Error: --current-map out of range (0.." << (state.getMapCount() - 1) << ").\n";
            return 2;
        }
        state.setMapIndex(map_index);
        export_properties.features = static_cast<uint16_t>(
            export_properties.features | State::EXPORT_FEATURE_CURRENT_MAP_ONLY);
    }

    const QString format_spec = parser.isSet(format_option)
        ? parser.value(format_option).trimmed().toLower()
        : QString();
    const auto resolve_output_file = [&](const QString& default_extension, QString* out_error) -> QString {
        if (output_file_info.isDir()
            || raw_output_path.endsWith(QLatin1Char('/'))
            || raw_output_path.endsWith(QLatin1Char('\\'))) {
            if (!QDir().mkpath(raw_output_path)) {
                if (out_error != nullptr) {
                    *out_error = QStringLiteral("Failed to create output directory '%1'.").arg(raw_output_path);
                }
                return QString();
            }
            return QDir(raw_output_path).filePath(input_file_info.completeBaseName() + default_extension);
        }
        const QString parent_dir = output_file_info.absolutePath();
        if (!QDir().mkpath(parent_dir)) {
            if (out_error != nullptr) {
                *out_error = QStringLiteral("Failed to create output directory '%1'.").arg(parent_dir);
            }
            return QString();
        }
        return raw_output_path;
    };

    State::ExportFormat target_format = export_properties.format;
    QString default_extension = QStringLiteral(".bin");
    if (!format_spec.isEmpty()) {
        if (format_spec == QLatin1StringView("raw") || format_spec == QLatin1StringView("bin")) {
            target_format = State::EXPORT_FORMAT_RAW;
            default_extension = QStringLiteral(".bin");
        } else if (format_spec == QLatin1StringView("prg")) {
            target_format = State::EXPORT_FORMAT_PRG;
            default_extension = QStringLiteral(".prg");
        } else if (format_spec == QLatin1StringView("asm") || format_spec == QLatin1StringView("s")) {
            target_format = State::EXPORT_FORMAT_ASM;
            default_extension = QStringLiteral(".asm");
        } else if (format_spec == QLatin1StringView("c") || format_spec == QLatin1StringView("h")) {
            target_format = State::EXPORT_FORMAT_C;
            default_extension = QStringLiteral(".c");
        } else {
            std::cerr << "Error: unknown --format '" << format_spec.toStdString() << "'.\n";
            return 2;
        }
    } else if (target_format == State::EXPORT_FORMAT_PRG) {
        default_extension = QStringLiteral(".prg");
    } else if (target_format == State::EXPORT_FORMAT_ASM) {
        default_extension = QStringLiteral(".asm");
    } else if (target_format == State::EXPORT_FORMAT_C) {
        default_extension = QStringLiteral(".c");
    }

    if (parser.isSet(bundle_option)
        && target_format != State::EXPORT_FORMAT_ASM
        && target_format != State::EXPORT_FORMAT_C) {
        std::cerr << "Error: --bundle is only supported with --format asm or --format c.\n";
        return 2;
    }

    QString output_dir_error;
    const QString output_path = resolve_output_file(default_extension, &output_dir_error);
    if (output_path.isEmpty()) {
        std::cerr << "Error: " << output_dir_error.toStdString() << "\n";
        return 1;
    }
    const vchar64::Result<void> export_result = StateExport::exportProjectAssets(
        state, output_path, export_properties, target_format);
    if (!export_result.isOk()) {
        std::cerr << "Export failed: " << export_result.error().detail.toStdString() << "\n";
        return 1;
    }
    return 0;
}
