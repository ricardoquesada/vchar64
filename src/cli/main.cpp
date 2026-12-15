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

#include <cstdio>
#include <iostream>

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include "core/animation.h"
#include "core/asmdialect.h"
#include "core/entitylayer.h"
#include "core/hardwareprofile.h"
#include "core/keymap.h"
#include "core/spritebank.h"
#include "palette.h"
#include "state.h"
#include "stateexport.h"
#include "stateimport.h"

namespace {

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

[[nodiscard]] bool ParseSectionsFlag(const QString& spec, uint16_t* out_mask, QString* out_error)
{
    if (out_mask == nullptr) {
        return false;
    }
    const QString trimmed = spec.trimmed().toLower();
    if (trimmed.isEmpty() || trimmed == QLatin1StringView("all")) {
        *out_mask = static_cast<uint16_t>(
            State::EXPORT_FEATURE_CHARSET
            | State::EXPORT_FEATURE_MAP
            | State::EXPORT_FEATURE_COLORS
            | State::EXPORT_FEATURE_TILES
            | State::EXPORT_FEATURE_CHAR_MATERIALS
            | State::EXPORT_FEATURE_TILE_TAGS
            | State::EXPORT_FEATURE_ENTITIES);
        return true;
    }

    uint16_t mask = 0U;
    const QStringList tokens = trimmed.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString& raw_tok : tokens) {
        const QString tok = raw_tok.trimmed();
        if (tok == QLatin1StringView("charset")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_CHARSET);
        } else if (tok == QLatin1StringView("map")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_MAP);
        } else if (tok == QLatin1StringView("colors")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_COLORS);
        } else if (tok == QLatin1StringView("char-colors")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_CHAR_COLORS);
        } else if (tok == QLatin1StringView("tiles")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_TILES);
        } else if (tok == QLatin1StringView("screen-colors")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_SCREEN_COLORS);
        } else if (tok == QLatin1StringView("kerning")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_KERNING);
        } else if (tok == QLatin1StringView("materials")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_CHAR_MATERIALS);
        } else if (tok == QLatin1StringView("tile-tags")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_TILE_TAGS);
        } else if (tok == QLatin1StringView("entities")) {
            mask = static_cast<uint16_t>(mask | State::EXPORT_FEATURE_ENTITIES);
        } else {
            if (out_error != nullptr) {
                *out_error = QStringLiteral("Unknown section name: '%1'").arg(tok);
            }
            return false;
        }
    }
    *out_mask = mask;
    return true;
}

int RunInfoCommand(const State& state, const QString& project_path, bool json_output)
{
    if (json_output) {
        QJsonObject obj;
        obj.insert(QStringLiteral("file"), project_path);
        obj.insert(QStringLiteral("mode"), QString::fromLatin1(CharacterModeName(state.characterMode())));
        obj.insert(QStringLiteral("hardwareProfile"), QString::fromLatin1(state.hardwareProfile().cliName));
        obj.insert(QStringLiteral("keyMap"), vchar64::KeyMapPresetDisplayName(state.keyMapConfig().preset));
        obj.insert(QStringLiteral("chars"), state.activeCharCount());
        obj.insert(QStringLiteral("tiles"), state.maxTiles());
        obj.insert(QStringLiteral("tileWidth"), state.tileProperties().size.width());
        obj.insert(QStringLiteral("tileHeight"), state.tileProperties().size.height());
        obj.insert(QStringLiteral("arbitraryLayout"), state.isArbitraryTileLayout());
        obj.insert(QStringLiteral("tileAnimations"), static_cast<int>(state.animationSet().tileAnimations.size()));
        obj.insert(QStringLiteral("charCycles"), static_cast<int>(state.animationSet().charCycles.size()));
        obj.insert(QStringLiteral("sprites"), static_cast<int>(state.spriteBank().sprites.size()));
        obj.insert(QStringLiteral("spriteAnimations"), static_cast<int>(state.spriteBank().animations.size()));
        obj.insert(QStringLiteral("mapCount"), state.getMapCount());
        QJsonArray maps_arr;
        for (int m = 0; m < state.getMapCount(); ++m) {
            const QSize sz = state.getMapSize(m);
            QJsonObject m_obj;
            m_obj.insert(QStringLiteral("index"), m);
            m_obj.insert(QStringLiteral("name"), state.getMapName(m));
            m_obj.insert(QStringLiteral("width"), sz.width());
            m_obj.insert(QStringLiteral("height"), sz.height());
            m_obj.insert(QStringLiteral("colorOverride"), state.mapColorOverride(m).enabled);
            m_obj.insert(QStringLiteral("entities"), static_cast<int>(state.entityLayer(m).entities.size()));
            m_obj.insert(QStringLiteral("zones"), static_cast<int>(state.entityLayer(m).zones.size()));
            maps_arr.append(m_obj);
        }
        obj.insert(QStringLiteral("maps"), maps_arr);
        std::cout << QJsonDocument(obj).toJson(QJsonDocument::Indented).toStdString();
        return 0;
    }

    std::cout << "Project: " << project_path.toStdString() << "\n";
    std::cout << "Target:  " << state.hardwareProfile().displayName << " (" << state.hardwareProfile().cliName << ")\n";
    std::cout << "KeyMap:  " << vchar64::KeyMapPresetDisplayName(state.keyMapConfig().preset) << "\n";
    std::cout << "Mode:    " << CharacterModeName(state.characterMode()) << "\n";
    std::cout << "Chars:   " << state.activeCharCount() << "\n";
    std::cout << "Tiles:   " << state.maxTiles()
              << " (" << state.tileProperties().size.width() << "x" << state.tileProperties().size.height()
              << (state.isArbitraryTileLayout() ? ", arbitrary)\n" : ", formulaic)\n");
    std::cout << "Anims:   " << state.animationSet().tileAnimations.size()
              << " tile, " << state.animationSet().charCycles.size() << " char-cycles\n";
    std::cout << "Sprites: " << state.spriteBank().sprites.size()
              << " (" << state.spriteBank().animations.size() << " anims)\n";
    std::cout << "Maps:    " << state.getMapCount() << "\n";
    for (int m = 0; m < state.getMapCount(); ++m) {
        const QSize sz = state.getMapSize(m);
        const QString name = state.getMapName(m);
        std::cout << "  [" << m << "] "
                  << (name.isEmpty() ? QStringLiteral("Map %1").arg(m + 1).toStdString() : name.toStdString())
                  << " " << sz.width() << "x" << sz.height()
                  << " (entities: " << state.entityLayer(m).entities.size()
                  << ", zones: " << state.entityLayer(m).zones.size() << ")\n";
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

    const QCommandLineOption opt_out(
        QStringList { QStringLiteral("o"), QStringLiteral("out") },
        QStringLiteral("Output base file path or output directory."),
        QStringLiteral("path"));
    const QCommandLineOption opt_format(
        QStringList { QStringLiteral("f"), QStringLiteral("format") },
        QStringLiteral("Export format: raw | prg | asm | c | json | koa | art | ocp | ctm9 | sprites-raw | sprites-prg | sprites-asm | sprites-c."),
        QStringLiteral("format"));
    const QCommandLineOption opt_addr(
        QStringLiteral("addr"),
        QStringLiteral("Load address for PRG exports (e.g. 0x2000 or $2000)."),
        QStringLiteral("address"));
    const QCommandLineOption opt_dialect(
        QStringLiteral("dialect"),
        QStringLiteral("ASM dialect: 64tass | kickasm | ca65 | acme | dasm (default: 64tass)."),
        QStringLiteral("dialect"));
    const QCommandLineOption opt_map_order(
        QStringLiteral("map-order"),
        QStringLiteral("Map cell order: row-major | column-major | room-sliced."),
        QStringLiteral("order"));
    const QCommandLineOption opt_rle(
        QStringLiteral("rle"),
        QStringLiteral("Compress exported map and color planes with 6502-friendly RLE."));
    const QCommandLineOption opt_bundle(
        QStringLiteral("bundle"),
        QStringLiteral("Emit all enabled ASM or C sections into a single output file."));
    const QCommandLineOption opt_sections(
        QStringLiteral("sections"),
        QStringLiteral("Comma-separated sections (all | charset,map,colors,char-colors,tiles,screen-colors,materials,tile-tags,kerning,entities)."),
        QStringLiteral("list"));
    const QCommandLineOption opt_entity_sort(
        QStringLiteral("entity-sort"),
        QStringLiteral("Entity export sort order: none | x | y | room."),
        QStringLiteral("order"));
    const QCommandLineOption opt_map_width(
        QStringLiteral("map-width"),
        QStringLiteral("Map cell width: auto | 8 | 16."),
        QStringLiteral("width"));
    const QCommandLineOption opt_current_map(
        QStringLiteral("current-map"),
        QStringLiteral("Export only the specified 0-based map index."),
        QStringLiteral("index"));
    const QCommandLineOption opt_vpl(
        QStringLiteral("vpl"),
        QStringLiteral("Load a custom VICE .vpl palette file before exporting."),
        QStringLiteral("file"));
    const QCommandLineOption opt_json(
        QStringLiteral("json"),
        QStringLiteral("Format 'info' output as JSON."));

    parser.addOptions({
        opt_out,
        opt_format,
        opt_addr,
        opt_dialect,
        opt_map_order,
        opt_rle,
        opt_bundle,
        opt_sections,
        opt_entity_sort,
        opt_map_width,
        opt_current_map,
        opt_vpl,
        opt_json,
    });

    parser.process(app);

    const QStringList positional = parser.positionalArguments();
    if (positional.size() < 2) {
        std::cerr << "Usage: vchar64-cli <export|info> <project> [options]\n";
        return 2;
    }

    const QString command = positional[0].trimmed().toLower();
    const QString project_path = positional[1];

    if (parser.isSet(opt_vpl)) {
        QString vpl_err;
        if (!Palette::loadVplFile(parser.value(opt_vpl), &vpl_err)) {
            std::cerr << "Error loading VPL palette: " << vpl_err.toStdString() << "\n";
            return 1;
        }
    }

    State state;
    const vchar64::Result<vchar64::ImportReport> load_res = state.openFile(project_path);
    if (!load_res.isOk()) {
        std::cerr << "Error loading '" << project_path.toStdString() << "': "
                  << load_res.error().detail.toStdString() << "\n";
        return 1;
    }

    if (command == QLatin1StringView("info")) {
        return RunInfoCommand(state, project_path, parser.isSet(opt_json));
    }

    if (command != QLatin1StringView("export")) {
        std::cerr << "Unknown command '" << command.toStdString() << "' (expected 'export' or 'info').\n";
        return 2;
    }

    if (!parser.isSet(opt_out)) {
        std::cerr << "Error: --out <path> is required for 'export'.\n";
        return 2;
    }

    const QString raw_out = parser.value(opt_out);
    const QFileInfo in_info(project_path);
    const QFileInfo out_info(raw_out);
    QString out_path = raw_out;

    State::ExportProperties props = state.exportProperties();
    if (parser.isSet(opt_sections)) {
        uint16_t mask = 0U;
        QString sec_err;
        if (!ParseSectionsFlag(parser.value(opt_sections), &mask, &sec_err)) {
            std::cerr << "Error: " << sec_err.toStdString() << "\n";
            return 2;
        }
        props.features = mask;
    }
    if (parser.isSet(opt_dialect)) {
        if (!vchar64::ParseAsmDialectName(parser.value(opt_dialect), &props.asmDialect)) {
            std::cerr << "Error: invalid --dialect '" << parser.value(opt_dialect).toStdString() << "'.\n";
            return 2;
        }
    }
    if (parser.isSet(opt_map_order)) {
        if (!vchar64::ParseMapExportOrderName(parser.value(opt_map_order), &props.mapExportOrder)) {
            std::cerr << "Error: invalid --map-order '" << parser.value(opt_map_order).toStdString() << "'.\n";
            return 2;
        }
    }
    if (parser.isSet(opt_rle)) {
        props.rleCompressMap = true;
    }
    if (parser.isSet(opt_bundle)) {
        props.bundleSingleFile = true;
    }
    if (parser.isSet(opt_entity_sort)) {
        if (!vchar64::ParseEntitySortOrderName(parser.value(opt_entity_sort), &props.entitySortOrder)) {
            std::cerr << "Error: invalid --entity-sort '" << parser.value(opt_entity_sort).toStdString() << "'.\n";
            return 2;
        }
    }
    if (parser.isSet(opt_map_width)) {
        const QString w = parser.value(opt_map_width).trimmed().toLower();
        if (w == QLatin1StringView("auto")) {
            props.mapWidth = State::MapExportWidth::kAuto;
        } else if (w == QLatin1StringView("8")) {
            props.mapWidth = State::MapExportWidth::k8Bit;
        } else if (w == QLatin1StringView("16")) {
            props.mapWidth = State::MapExportWidth::k16Bit;
        } else {
            std::cerr << "Error: invalid --map-width '" << w.toStdString() << "' (expected auto|8|16).\n";
            return 2;
        }
    }
    if (parser.isSet(opt_current_map)) {
        bool ok = false;
        const int map_idx = parser.value(opt_current_map).toInt(&ok);
        if (!ok || map_idx < 0 || map_idx >= state.getMapCount()) {
            std::cerr << "Error: --current-map out of range (0.." << (state.getMapCount() - 1) << ").\n";
            return 2;
        }
        state.setMapIndex(map_idx);
        props.features = static_cast<uint16_t>(props.features | State::EXPORT_FEATURE_CURRENT_MAP_ONLY);
    }

    const QString fmt = parser.isSet(opt_format) ? parser.value(opt_format).trimmed().toLower() : QString();
    auto resolve_out_file = [&](const QString& default_ext) -> QString {
        if (out_info.isDir() || raw_out.endsWith(QLatin1Char('/')) || raw_out.endsWith(QLatin1Char('\\'))) {
            QDir().mkpath(raw_out);
            return QDir(raw_out).filePath(in_info.completeBaseName() + default_ext);
        }
        QDir().mkpath(out_info.absolutePath());
        return raw_out;
    };

    if (fmt == QLatin1StringView("json")) {
        const vchar64::Result<qint64> res = StateExport::saveJson(state, resolve_out_file(QStringLiteral(".json")));
        if (!res.isOk()) {
            std::cerr << "Export failed: " << res.error().detail.toStdString() << "\n";
            return 1;
        }
        return 0;
    }
    if (fmt == QLatin1StringView("koa") || fmt == QLatin1StringView("koala")) {
        const vchar64::Result<qint64> res = StateExport::saveKoala(state, resolve_out_file(QStringLiteral(".koa")));
        if (!res.isOk()) {
            std::cerr << "Export failed: " << res.error().detail.toStdString() << "\n";
            return 1;
        }
        return 0;
    }
    if (fmt == QLatin1StringView("art")) {
        const vchar64::Result<qint64> res = StateExport::saveArtStudio(state, resolve_out_file(QStringLiteral(".art")), false);
        if (!res.isOk()) {
            std::cerr << "Export failed: " << res.error().detail.toStdString() << "\n";
            return 1;
        }
        return 0;
    }
    if (fmt == QLatin1StringView("ocp")) {
        const vchar64::Result<qint64> res = StateExport::saveArtStudio(state, resolve_out_file(QStringLiteral(".ocp")), true);
        if (!res.isOk()) {
            std::cerr << "Export failed: " << res.error().detail.toStdString() << "\n";
            return 1;
        }
        return 0;
    }
    if (fmt == QLatin1StringView("ctm") || fmt == QLatin1StringView("ctm9")) {
        const vchar64::Result<qint64> res = StateExport::saveCTM9(state, resolve_out_file(QStringLiteral(".ctm")));
        if (!res.isOk()) {
            std::cerr << "Export failed: " << res.error().detail.toStdString() << "\n";
            return 1;
        }
        return 0;
    }
    if (fmt == QLatin1StringView("sprites-raw")) {
        const vchar64::Result<qint64> res = StateExport::saveSpritesRaw(
            state.spriteBank(),
            resolve_out_file(QStringLiteral("-sprites.bin")));
        if (!res.isOk()) {
            std::cerr << "Export failed: " << res.error().detail.toStdString() << "\n";
            return 1;
        }
        return 0;
    }
    if (fmt == QLatin1StringView("sprites-prg")) {
        uint16_t sprite_addr = 0x2000U;
        if (parser.isSet(opt_addr)) {
            QString addr_str = parser.value(opt_addr).trimmed();
            int base = 10;
            if (addr_str.startsWith(QLatin1Char('$'))) {
                addr_str = addr_str.mid(1);
                base = 16;
            } else if (addr_str.startsWith(QLatin1StringView("0x"), Qt::CaseInsensitive)) {
                addr_str = addr_str.mid(2);
                base = 16;
            }
            bool ok = false;
            const uint val = addr_str.toUInt(&ok, base);
            if (!ok || val > 0xFFFFU) {
                std::cerr << "Error: invalid --addr value '" << parser.value(opt_addr).toStdString() << "'.\n";
                return 2;
            }
            sprite_addr = static_cast<uint16_t>(val);
        }
        const vchar64::Result<qint64> res = StateExport::saveSpritesPRG(
            state.spriteBank(),
            resolve_out_file(QStringLiteral("-sprites.prg")),
            sprite_addr);
        if (!res.isOk()) {
            std::cerr << "Export failed: " << res.error().detail.toStdString() << "\n";
            return 1;
        }
        return 0;
    }
    if (fmt == QLatin1StringView("sprites-asm")) {
        const vchar64::Result<qint64> res = StateExport::saveSpritesAsm(
            state.spriteBank(),
            resolve_out_file(QStringLiteral("-sprites.asm")),
            in_info.completeBaseName() + QStringLiteral("_sprites"),
            props.asmDialect);
        if (!res.isOk()) {
            std::cerr << "Export failed: " << res.error().detail.toStdString() << "\n";
            return 1;
        }
        return 0;
    }
    if (fmt == QLatin1StringView("sprites-c")) {
        const vchar64::Result<qint64> res = StateExport::saveSpritesC(
            state.spriteBank(),
            resolve_out_file(QStringLiteral("-sprites.c")),
            in_info.completeBaseName() + QStringLiteral("_sprites"));
        if (!res.isOk()) {
            std::cerr << "Export failed: " << res.error().detail.toStdString() << "\n";
            return 1;
        }
        return 0;
    }

    State::ExportFormat target_format = props.format;
    QString default_ext = QStringLiteral(".bin");
    if (!fmt.isEmpty()) {
        if (fmt == QLatin1StringView("raw") || fmt == QLatin1StringView("bin")) {
            target_format = State::EXPORT_FORMAT_RAW;
            default_ext = QStringLiteral(".bin");
        } else if (fmt == QLatin1StringView("prg")) {
            target_format = State::EXPORT_FORMAT_PRG;
            default_ext = QStringLiteral(".prg");
        } else if (fmt == QLatin1StringView("asm") || fmt == QLatin1StringView("s")) {
            target_format = State::EXPORT_FORMAT_ASM;
            default_ext = QStringLiteral(".asm");
        } else if (fmt == QLatin1StringView("c") || fmt == QLatin1StringView("h")) {
            target_format = State::EXPORT_FORMAT_C;
            default_ext = QStringLiteral(".c");
        } else {
            std::cerr << "Error: unknown --format '" << fmt.toStdString() << "'.\n";
            return 2;
        }
    } else if (target_format == State::EXPORT_FORMAT_PRG) {
        default_ext = QStringLiteral(".prg");
    } else if (target_format == State::EXPORT_FORMAT_ASM) {
        default_ext = QStringLiteral(".asm");
    } else if (target_format == State::EXPORT_FORMAT_C) {
        default_ext = QStringLiteral(".c");
    }

    out_path = resolve_out_file(default_ext);
    const vchar64::Result<void> res = StateExport::exportProjectAssets(state, out_path, props, target_format);
    if (!res.isOk()) {
        std::cerr << "Export failed: " << res.error().detail.toStdString() << "\n";
        return 1;
    }
    return 0;
}
