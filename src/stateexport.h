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

/**
 * @file stateexport.h
 * @brief Headless, atomic (`QSaveFile`) asset exporters for `vchar64_core`.
 *
 * Implements native extended v5/v6 `.vchar64proj` serialization (including v6
 * FourCC metadata chunks `"MNAM"`, `"KERN"`, `"CHCL"`, `"CHMT"`, `"TLTG"`, and
 * `"TLNM"`) alongside RAW binary, C64 2-byte load-address `.prg`, 6502
 * `.byte`/`.word` assembly, flat ISO C17 `const uint8_t[]`/`const uint16_t[]`
 * (`cc65` / `clang-mos` / `oscar64` compatible, including named-tile ASM/C
 * comments, `-materials`, `-tile-tags`, and `-screen-colors`), and PNG image
 * writers.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include <QImage>
#include <QString>

#include "core/fontkerning.h"
#include "core/result.h"
#include "state.h"

/**
 * @brief Headless, atomic (`QSaveFile`) exporters for `.vchar64proj`, RAW,
 *        C64 PRG, 6502 Assembly, ISO C17 `uint8_t`/`uint16_t` arrays, and PNG images.
 *
 * Resides in `vchar64_core` with zero `Qt6::Widgets` coupling. Every disk
 * writer validates inputs before touching the filesystem and commits through
 * `QSaveFile`, ensuring existing user files are never truncated on failure.
 */
class StateExport {
public:
    /**
     * @brief Serializes `state` into an extended v5 or v6 `.vchar64proj` file
     *        (`32`-byte header + `16`-byte `VChar64V5ExtHeader` + charset + colors +
     *        optional Arbitrary `_tileTable` + `1..255` sequential 8-bit or 16-bit LE map
     *        buffers + `1..255` sequential masked `$D800` color-map buffers + optional
     *        v6 Screen RAM color planes).
     *
     * Emits v5 for standard Text/ECM projects (`!isBitmapMode()`, `activeCharCount() <= 256`,
     * empty `_screenColorMaps`, `EXPORT_FEATURE_SCREEN_COLORS` unset, no custom map names,
     * no font kerning, not `FOREGROUND_COLOR_PER_CHAR_DEF`, no non-default per-char colors or
     * character/tile metadata, and default material/tag export settings) for 100% backwards
     * compatibility, and v6 otherwise (emitting optional `"MNAM"`, `"KERN"`, `"CHCL"`,
     * `"CHMT"`, `"TLTG"`, and `"TLNM"` trailing FourCC metadata chunks). Zero-initializes both
     * headers so uninitialized stack bytes never leak into saved project files.
     *
     * @return Total bytes written on success, or `ErrorCode` on validation/I/O failure.
     */
    [[nodiscard]] static vchar64::Result<qint64> saveVChar64(
        const State& state,
        const QString& filename);

    /** @brief Atomically writes `[buffer .. buffer + bufferSize)` as a headerless raw binary file. */
    [[nodiscard]] static vchar64::Result<qint64> saveRaw(
        const QString& filename,
        const uint8_t* buffer,
        size_t bufferSize);

    /** @brief Atomically writes `wordCount` 16-bit little-endian words as a headerless raw binary file. */
    [[nodiscard]] static vchar64::Result<qint64> saveRaw16(
        const QString& filename,
        const uint16_t* buffer,
        size_t wordCount);

    /** @brief Atomically writes a 2-byte little-endian `address` header followed by `bufferSize` payload bytes. */
    [[nodiscard]] static vchar64::Result<qint64> savePRG(
        const QString& filename,
        const uint8_t* buffer,
        size_t bufferSize,
        uint16_t address);

    /** @brief Atomically writes a 2-byte little-endian `address` header followed by `wordCount` 16-bit LE words. */
    [[nodiscard]] static vchar64::Result<qint64> savePRG16(
        const QString& filename,
        const uint16_t* buffer,
        size_t wordCount,
        uint16_t address);

    /** @brief Atomically writes `buffer` as 16-byte-per-line 6502 assembly under sanitized `label` using `dialect`. */
    [[nodiscard]] static vchar64::Result<qint64> saveAsm(
        const QString& filename,
        const uint8_t* buffer,
        size_t bufferSize,
        const QString& label,
        vchar64::AsmDialect dialect = vchar64::AsmDialect::kDefault);

    /** @brief Atomically writes `wordCount` 16-bit words as 8-word-per-line 6502 assembly using `dialect`. */
    [[nodiscard]] static vchar64::Result<qint64> saveAsm16(
        const QString& filename,
        const uint16_t* buffer,
        size_t wordCount,
        const QString& label,
        vchar64::AsmDialect dialect = vchar64::AsmDialect::kDefault);

    /**
     * @brief Atomically writes an 8-bit tile composition table as 6502 assembly with sanitized
     *        inline comments for tiles that have non-empty names.
     */
    [[nodiscard]] static vchar64::Result<qint64> saveTilesAsm(
        const QString& filename,
        const uint8_t* buffer,
        size_t bufferSize,
        size_t tileArea,
        const std::vector<QString>& tileNames,
        const QString& label,
        vchar64::AsmDialect dialect = vchar64::AsmDialect::kDefault);

    /**
     * @brief Atomically writes a 16-bit tile composition table as 6502 assembly with sanitized
     *        inline comments for tiles that have non-empty names.
     */
    [[nodiscard]] static vchar64::Result<qint64> saveTilesAsm16(
        const QString& filename,
        const uint16_t* buffer,
        size_t wordCount,
        size_t tileArea,
        const std::vector<QString>& tileNames,
        const QString& label,
        vchar64::AsmDialect dialect = vchar64::AsmDialect::kDefault);

    /**
     * @brief Normalizes `rawName` into a valid ISO C17 / 6502 identifier (`[A-Za-z_][A-Za-z0-9_]*`).
     *
     * Replaces non-ASCII-alphanumeric characters with `_`, falls back to `"vchar64_data"`
     * when empty, and prepends `_` when the leading character is an ASCII digit.
     */
    [[nodiscard]] static QString sanitizeCIdentifier(const QString& rawName);

    /** @brief Atomically writes `#include <stdint.h>` and a single `const uint8_t` array to `filename`. */
    [[nodiscard]] static vchar64::Result<qint64> saveC(
        const QString& filename,
        const uint8_t* buffer,
        size_t bufferSize,
        const QString& label);

    /** @brief Atomically writes `#include <stdint.h>` and a single `const uint16_t` array to `filename`. */
    [[nodiscard]] static vchar64::Result<qint64> saveC16(
        const QString& filename,
        const uint16_t* buffer,
        size_t wordCount,
        const QString& label);

    /**
     * @brief Atomically writes an 8-bit tile composition table as ISO C17 with sanitized
     *        single-line C block comments for tiles that have non-empty names.
     */
    [[nodiscard]] static vchar64::Result<qint64> saveTilesC(
        const QString& filename,
        const uint8_t* buffer,
        size_t bufferSize,
        size_t tileArea,
        const std::vector<QString>& tileNames,
        const QString& label);

    /**
     * @brief Atomically writes a 16-bit tile composition table as ISO C17 with sanitized
     *        single-line C block comments for tiles that have non-empty names.
     */
    [[nodiscard]] static vchar64::Result<qint64> saveTilesC16(
        const QString& filename,
        const uint16_t* buffer,
        size_t wordCount,
        size_t tileArea,
        const std::vector<QString>& tileNames,
        const QString& label);

    /**
     * @brief Atomically writes 4-bit character materials as 6502 assembly, prepending
     *        `MAT_<NAME> = $XX` constants for all named entries in `materialPalette`.
     */
    [[nodiscard]] static vchar64::Result<qint64> saveMaterialsAsm(
        const QString& filename,
        const uint8_t* buffer,
        size_t bufferSize,
        const vchar64::MaterialPalette& materialPalette,
        const QString& label,
        vchar64::AsmDialect dialect = vchar64::AsmDialect::kDefault);

    /**
     * @brief Atomically writes 4-bit character materials as ISO C17, prepending
     *        `#define MAT_<NAME> NU` constants for all named entries in `materialPalette`.
     */
    [[nodiscard]] static vchar64::Result<qint64> saveMaterialsC(
        const QString& filename,
        const uint8_t* buffer,
        size_t bufferSize,
        const vchar64::MaterialPalette& materialPalette,
        const QString& label);

    /** @brief Atomically encodes `image` as a PNG file via `QSaveFile` (rejects null `QImage` before opening disk). */
    [[nodiscard]] static vchar64::Result<qint64> savePNG(
        const QString& filename,
        const QImage& image);

    /**
     * @brief Atomically writes `table` in VChar64's compact adaptive-width binary kerning wire format.
     *
     * Validates `table.enabled && !table.glyphs.empty()` and tile dimensions `[1..32]` before touching disk.
     */
    [[nodiscard]] static vchar64::Result<qint64> saveKerningRaw(
        const QString& filename,
        const vchar64::FontKerningTable& table,
        int tileWidthChars,
        int tileHeightChars);

    /**
     * @brief Atomically writes a 2-byte LE `address` header followed by `serializeKerningBinary()` bytes.
     *
     * Validates `table.enabled && !table.glyphs.empty()` and tile dimensions `[1..32]` before touching disk.
     */
    [[nodiscard]] static vchar64::Result<qint64> saveKerningPRG(
        const QString& filename,
        const vchar64::FontKerningTable& table,
        int tileWidthChars,
        int tileHeightChars,
        uint16_t address);

    /**
     * @brief Atomically writes `table` as 6502 `.byte`/`.word` assembly matching `serializeKerningBinary()` byte-for-byte.
     *
     * Emits unsigned two's-complement hex literals (`$fa`/`$fffa`) across all four adaptive `(index, metric)`
     * width layouts and sanitizes inline Unicode code-point annotations.
     */
    [[nodiscard]] static vchar64::Result<qint64> saveKerningAsm(
        const QString& filename,
        const vchar64::FontKerningTable& table,
        int tileWidthChars,
        int tileHeightChars);

    /**
     * @brief Atomically writes `table` as strict ISO C17 `stdint.h` arrays (`kerning_header`,
     *        `kerning_left_margins`, `kerning_advance_widths`, `kerning_pair_t`, and `kerning_pairs`).
     *
     * Omits `kerning_pairs[]` with a comment when `pair_count == 0` to avoid illegal zero-length C arrays.
     */
    [[nodiscard]] static vchar64::Result<qint64> saveKerningC(
        const QString& filename,
        const vchar64::FontKerningTable& table,
        int tileWidthChars,
        int tileHeightChars);

    /** @brief Atomically writes a map's 8-bit entity & trigger zone table as RAW bytes. */
    [[nodiscard]] static vchar64::Result<qint64> saveEntitiesRaw(
        const QString& filename,
        const vchar64::MapEntityLayer& layer,
        const std::vector<vchar64::EntityType>& types,
        const QSize& mapSize,
        const QSize& roomSize,
        vchar64::EntitySortOrder sortOrder);

    /** @brief Atomically writes a map's 8-bit entity & trigger zone table as a C64 PRG with 2-byte LE load address. */
    [[nodiscard]] static vchar64::Result<qint64> saveEntitiesPRG(
        const QString& filename,
        const vchar64::MapEntityLayer& layer,
        const std::vector<vchar64::EntityType>& types,
        const QSize& mapSize,
        const QSize& roomSize,
        vchar64::EntitySortOrder sortOrder,
        uint16_t address);

    /** @brief Atomically writes a map's 8-bit entity & trigger zone table as 6502 ASM (`ENT_<NAME>` constants + `$ff` sentinel). */
    [[nodiscard]] static vchar64::Result<qint64> saveEntitiesAsm(
        const QString& filename,
        const vchar64::MapEntityLayer& layer,
        const std::vector<vchar64::EntityType>& types,
        const QSize& mapSize,
        const QSize& roomSize,
        vchar64::EntitySortOrder sortOrder,
        const QString& label,
        vchar64::AsmDialect dialect = vchar64::AsmDialect::kDefault);

    /** @brief Atomically writes a map's 8-bit entity & trigger zone table as strict ISO C17 (`#define ENT_<NAME>` + structs). */
    [[nodiscard]] static vchar64::Result<qint64> saveEntitiesC(
        const QString& filename,
        const vchar64::MapEntityLayer& layer,
        const std::vector<vchar64::EntityType>& types,
        const QSize& mapSize,
        const QSize& roomSize,
        vchar64::EntitySortOrder sortOrder,
        const QString& label);

    /** @brief Atomically exports a structured JSON representation of the entire `state` for external build scripts. */
    [[nodiscard]] static vchar64::Result<qint64> saveJson(
        const State& state,
        const QString& filename);

    /** @brief Atomically exports the active 40x25 C64 screen as a 10,003-byte Koala Painter multicolor `.koa` PRG. */
    [[nodiscard]] static vchar64::Result<qint64> saveKoala(
        const State& state,
        const QString& filename,
        uint16_t loadAddress = 0x6000U);

    /** @brief Atomically exports the active 40x25 C64 screen as OCP Art Studio Hi-Res `.art` (9,009 B) or Advanced `.ocp` (10,018 B). */
    [[nodiscard]] static vchar64::Result<qint64> saveArtStudio(
        const State& state,
        const QString& filename,
        bool multicolor);

    /** @brief Atomically exports `state` as a CharPad Pro CTM v9 (`.ctm`) project file. */
    [[nodiscard]] static vchar64::Result<qint64> saveCTM9(
        const State& state,
        const QString& filename);

    /** @brief Atomically exports `bank` as 64-byte-aligned RAW C64 hardware sprite data. */
    [[nodiscard]] static vchar64::Result<qint64> saveSpritesRaw(
        const vchar64::SpriteBank& bank,
        const QString& filename);

    /** @brief Atomically exports `bank` as a 64-byte-aligned C64 PRG with 2-byte LE load address. */
    [[nodiscard]] static vchar64::Result<qint64> saveSpritesPRG(
        const vchar64::SpriteBank& bank,
        const QString& filename,
        uint16_t address = 0x2000U);

    /** @brief Atomically exports `bank` as 6502 assembly with sprite metadata comments and 64-byte padding. */
    [[nodiscard]] static vchar64::Result<qint64> saveSpritesAsm(
        const vchar64::SpriteBank& bank,
        const QString& filename,
        const QString& label = QStringLiteral("sprites"),
        vchar64::AsmDialect dialect = vchar64::AsmDialect::kDefault);

    /** @brief Atomically exports `bank` as strict ISO C17 `const uint8_t` 64-byte-aligned sprite arrays. */
    [[nodiscard]] static vchar64::Result<qint64> saveSpritesC(
        const vchar64::SpriteBank& bank,
        const QString& filename,
        const QString& label = QStringLiteral("sprites"));

    /**
     * @brief Orchestrates multi-section export of `state` (`CHARSET`, `MAP`, `COLORS`,
     *        `CHAR_COLORS`, `TILES`, `SCREEN_COLORS`, `CHAR_MATERIALS`, `TILE_TAGS`, `KERNING`, `ENTITIES`)
     *        in `format` (`RAW`, `PRG`, `ASM`, or `C`) and updates `state`'s saved export settings.
     */
    [[nodiscard]] static vchar64::Result<void> exportProjectAssets(
        State& state,
        const QString& filename,
        const State::ExportProperties& properties,
        State::ExportFormat format);
};
