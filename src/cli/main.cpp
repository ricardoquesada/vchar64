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
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>

#include <QChar>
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
#include "core/hardwareprofile.h"
#include "core/keymap.h"
#include "core/result.h"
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

// Writes project metadata for `state` to stdout as indented JSON or plain text,
// returning the process exit code (0 on success).
int RunInfoCommand(const State& state, const QString& project_path, bool json_output)
{
    if (json_output) {
        QJsonObject json_object;
        json_object.insert(QStringLiteral("file"), project_path);
        json_object.insert(QStringLiteral("mode"), QString::fromLatin1(CharacterModeName(state.characterMode())));
        json_object.insert(QStringLiteral("hardwareProfile"), QString::fromLatin1(state.hardwareProfile().cliName));
        json_object.insert(QStringLiteral("keyMap"), vchar64::KeyMapPresetDisplayName(state.keyMapConfig().preset));
        json_object.insert(QStringLiteral("chars"), state.activeCharCount());
        json_object.insert(QStringLiteral("tiles"), state.maxTiles());
        json_object.insert(QStringLiteral("tileWidth"), state.tileProperties().size.width());
        json_object.insert(QStringLiteral("tileHeight"), state.tileProperties().size.height());
        json_object.insert(QStringLiteral("arbitraryLayout"), state.isArbitraryTileLayout());
        json_object.insert(
            QStringLiteral("tileLayoutMode"),
            QString::fromLatin1(TileLayoutModeName(state.tileProperties().layoutMode)));
        json_object.insert(QStringLiteral("tileInterleaved"), state.tileProperties().interleaved);
        json_object.insert(QStringLiteral("tileAnimations"), static_cast<int>(state.animationSet().tileAnimations.size()));
        json_object.insert(QStringLiteral("charCycles"), static_cast<int>(state.animationSet().charCycles.size()));
        json_object.insert(QStringLiteral("mapCount"), state.getMapCount());
        QJsonArray maps_array;
        for (int map_index = 0; map_index < state.getMapCount(); ++map_index) {
            const QSize map_size = state.getMapSize(map_index);
            QJsonObject map_object;
            map_object.insert(QStringLiteral("index"), map_index);
            map_object.insert(QStringLiteral("name"), state.getMapName(map_index));
            map_object.insert(QStringLiteral("width"), map_size.width());
            map_object.insert(QStringLiteral("height"), map_size.height());
            map_object.insert(QStringLiteral("colorOverride"), state.mapColorOverride(map_index).enabled);
            map_object.insert(
                QStringLiteral("roomColorOverrides"),
                static_cast<int>(state.roomColorOverridesForMap(map_index).size()));
            map_object.insert(QStringLiteral("bank"), state.mapBankIndex(map_index));
            map_object.insert(
                QStringLiteral("mode"),
                QString::fromLatin1(CharacterModeName(state.characterModeForMap(map_index))));
            map_object.insert(
                QStringLiteral("colorMode"),
                QString::fromLatin1(ForegroundColorModeName(state.foregroundColorModeForMap(map_index))));
            map_object.insert(
                QStringLiteral("roomBankOverrides"),
                static_cast<int>(state.roomBankOverridesForMap(map_index).size()));
            map_object.insert(QStringLiteral("entities"), static_cast<int>(state.entityLayer(map_index).entities.size()));
            map_object.insert(QStringLiteral("zones"), static_cast<int>(state.entityLayer(map_index).zones.size()));
            maps_array.append(map_object);
        }
        if (state.bankCount() > 1 || state.hasCustomBankNames()) {
            QJsonArray banks_array;
            for (int b = 0; b < state.bankCount(); ++b) {
                const State::TileProperties bank_props = state.tilePropertiesForBank(b);
                QJsonObject bank_object;
                bank_object.insert(QStringLiteral("index"), b);
                bank_object.insert(QStringLiteral("name"), state.bankName(b));
                bank_object.insert(
                    QStringLiteral("mode"),
                    QString::fromLatin1(CharacterModeName(state.characterModeForBank(b))));
                bank_object.insert(
                    QStringLiteral("colorMode"),
                    QString::fromLatin1(ForegroundColorModeName(state.foregroundColorModeForBank(b))));
                bank_object.insert(QStringLiteral("chars"), state.activeCharCountForBank(b));
                bank_object.insert(QStringLiteral("tiles"), state.maxTilesForBank(b));
                bank_object.insert(QStringLiteral("tileWidth"), bank_props.size.width());
                bank_object.insert(QStringLiteral("tileHeight"), bank_props.size.height());
                bank_object.insert(
                    QStringLiteral("tileLayoutMode"),
                    QString::fromLatin1(TileLayoutModeName(bank_props.layoutMode)));
                bank_object.insert(QStringLiteral("tileInterleaved"), bank_props.interleaved);
                bank_object.insert(QStringLiteral("arbitraryLayout"), state.isArbitraryTileLayoutForBank(b));
                banks_array.append(bank_object);
            }
            json_object.insert(QStringLiteral("banks"), banks_array);
        }
        json_object.insert(QStringLiteral("maps"), maps_array);
        std::cout << QJsonDocument(json_object).toJson(QJsonDocument::Indented).toStdString();
        return 0;
    }

    std::cout << "Project: " << project_path.toStdString() << "\n";
    std::cout << "Target:  " << state.hardwareProfile().displayName << " (" << state.hardwareProfile().cliName << ")\n";
    std::cout << "KeyMap:  " << vchar64::KeyMapPresetDisplayName(state.keyMapConfig().preset) << "\n";
    std::cout << "Mode:    " << CharacterModeName(state.characterMode()) << "\n";
    std::cout << "Chars:   " << state.activeCharCount() << "\n";
    std::cout << "Tiles:   " << state.maxTiles()
              << " (" << state.tileProperties().size.width() << "x" << state.tileProperties().size.height()
              << ", " << TileLayoutModeName(state.tileProperties().layoutMode) << ")\n";
    std::cout << "Anims:   " << state.animationSet().tileAnimations.size()
              << " tile, " << state.animationSet().charCycles.size() << " char-cycles\n";
    if (state.bankCount() > 1 || state.hasCustomBankNames()) {
        std::cout << "Banks:   " << state.bankCount() << "\n";
        for (int b = 0; b < state.bankCount(); ++b) {
            const State::TileProperties bank_props = state.tilePropertiesForBank(b);
            std::cout << "  [" << b << "] " << state.bankName(b).toStdString()
                      << " (" << CharacterModeName(state.characterModeForBank(b))
                      << ", " << ForegroundColorModeName(state.foregroundColorModeForBank(b))
                      << ", " << state.activeCharCountForBank(b) << " chars"
                      << ", " << bank_props.size.width() << "x" << bank_props.size.height()
                      << " " << TileLayoutModeName(bank_props.layoutMode)
                      << ", tiles: " << state.maxTilesForBank(b) << ")\n";
        }
    }
    std::cout << "Maps:    " << state.getMapCount() << "\n";
    for (int map_index = 0; map_index < state.getMapCount(); ++map_index) {
        const QSize map_size = state.getMapSize(map_index);
        const QString name = state.getMapName(map_index);
        const size_t room_override_count = state.roomColorOverridesForMap(map_index).size();
        const size_t room_bank_count = state.roomBankOverridesForMap(map_index).size();
        std::cout << "  [" << map_index << "] "
                  << (name.isEmpty() ? QStringLiteral("Map %1").arg(map_index + 1).toStdString() : name.toStdString())
                  << " " << map_size.width() << "x" << map_size.height()
                  << " (entities: " << state.entityLayer(map_index).entities.size()
                  << ", zones: " << state.entityLayer(map_index).zones.size();
        if (state.bankCount() > 1) {
            std::cout << ", bank: " << state.mapBankIndex(map_index);
        }
        if (room_override_count > 0U) {
            std::cout << ", room-colors: " << room_override_count;
        }
        if (room_bank_count > 0U) {
            std::cout << ", room-banks: " << room_bank_count;
        }
        std::cout << ")\n";
    }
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
    const QCommandLineOption bundle_option(
        QStringLiteral("bundle"),
        QStringLiteral("Emit all enabled ASM or C sections into a single output file."));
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
        bundle_option,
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
    if (positional.size() < 2) {
        std::cerr << "Usage: vchar64-cli <export|info> <project> [options]\n";
        return 2;
    }

    const QString command = positional[0].trimmed().toLower();
    const QString project_path = positional[1];

    State state;
    const vchar64::Result<vchar64::ImportReport> load_result = state.openFile(project_path);
    if (!load_result.isOk()) {
        std::cerr << "Error loading '" << project_path.toStdString() << "': "
                  << load_result.error().detail.toStdString() << "\n";
        return 1;
    }

    if (command == QLatin1StringView("info")) {
        return RunInfoCommand(state, project_path, parser.isSet(json_option));
    }

    if (command != QLatin1StringView("export")) {
        std::cerr << "Unknown command '" << command.toStdString() << "' (expected 'export' or 'info').\n";
        return 2;
    }

    if (!parser.isSet(out_option)) {
        std::cerr << "Error: --out <path> is required for 'export'.\n";
        return 2;
    }

    const QString raw_output_path = parser.value(out_option);
    if (raw_output_path.trimmed().isEmpty()) {
        std::cerr << "Error: --out <path> must not be empty.\n";
        return 2;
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
    if (parser.isSet(rle_option)) {
        export_properties.rleCompressMap = true;
    }
    if (parser.isSet(bundle_option)) {
        export_properties.bundleSingleFile = true;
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
