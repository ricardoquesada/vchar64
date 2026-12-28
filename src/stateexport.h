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

#ifndef VCHAR64_STATEEXPORT_H_
#define VCHAR64_STATEEXPORT_H_

#include <cstddef>
#include <cstdint>
#include <vector>

#include <QImage>
#include <QSize>
#include <QString>

#include "core/asmdialect.h"
#include "core/entitylayer.h"
#include "core/fontkerning.h"
#include "core/materialpalette.h"
#include "core/result.h"
#include "state.h"

// Headless, atomic (`QSaveFile`) exporters for `.vchar64proj`, RAW, C64 PRG,
// 6502 assembly, ISO C17 `uint8_t`/`uint16_t` arrays (compatible with `cc65`,
// `clang-mos`, and `oscar64`), and PNG images.
//
// Resides in `vchar64_core` with zero `Qt6::Widgets` coupling. Every disk
// writer validates inputs before touching the filesystem and commits through
// `QSaveFile`, ensuring existing user files are never truncated on failure.
class StateExport {
public:
    // Serializes `state` into an extended v5 or v6 `.vchar64proj` file
    // (32-byte header + 16-byte `VChar64V5ExtHeader` + charset + colors +
    // optional Arbitrary `_tileTable` + 1..255 sequential 8-bit or 16-bit LE
    // map buffers + 1..255 sequential masked `$D800` color-map buffers +
    // optional v6 Screen RAM color planes).
    //
    // Emits v5 for standard Text/ECM projects (`!isBitmapMode()`,
    // `activeCharCount() <= 256`, empty `_screenColorMaps`,
    // `EXPORT_FEATURE_SCREEN_COLORS` unset, no custom map names, no font
    // kerning, not `FOREGROUND_COLOR_PER_CHAR_DEF`, no non-default per-char
    // colors or character/tile metadata, and default material/tag export
    // settings) for backwards compatibility, and v6 otherwise (emitting
    // optional `"MNAM"`, `"KERN"`, `"CHCL"`, `"CHMT"`, `"TLTG"`, and `"TLNM"`
    // trailing FourCC metadata chunks). Zero-initializes both headers so
    // uninitialized stack bytes never leak into saved project files.
    //
    // Returns the total bytes written on success, or an `ErrorCode` on
    // validation or I/O failure.
    [[nodiscard]] static vchar64::Result<qint64> saveVChar64(
        const State& state,
        const QString& filename);

    // Atomically writes `[buffer .. buffer + bufferSize)` as a headerless raw
    // binary file.
    [[nodiscard]] static vchar64::Result<qint64> saveRaw(
        const QString& filename,
        const uint8_t* buffer,
        size_t bufferSize);

    // Atomically writes `wordCount` 16-bit little-endian words as a headerless
    // raw binary file.
    [[nodiscard]] static vchar64::Result<qint64> saveRaw16(
        const QString& filename,
        const uint16_t* buffer,
        size_t wordCount);

    // Atomically writes a 2-byte little-endian `address` header followed by
    // `bufferSize` payload bytes.
    [[nodiscard]] static vchar64::Result<qint64> savePRG(
        const QString& filename,
        const uint8_t* buffer,
        size_t bufferSize,
        uint16_t address);

    // Atomically writes a 2-byte little-endian `address` header followed by
    // `wordCount` 16-bit little-endian words.
    [[nodiscard]] static vchar64::Result<qint64> savePRG16(
        const QString& filename,
        const uint16_t* buffer,
        size_t wordCount,
        uint16_t address);

    // Atomically writes `buffer` as 16-byte-per-line 6502 assembly under a
    // sanitized `label` using `dialect`.
    [[nodiscard]] static vchar64::Result<qint64> saveAsm(
        const QString& filename,
        const uint8_t* buffer,
        size_t bufferSize,
        const QString& label,
        vchar64::AsmDialect dialect = vchar64::AsmDialect::k64tass);

    // Atomically writes `wordCount` 16-bit words as 8-word-per-line 6502
    // assembly using `dialect`.
    [[nodiscard]] static vchar64::Result<qint64> saveAsm16(
        const QString& filename,
        const uint16_t* buffer,
        size_t wordCount,
        const QString& label,
        vchar64::AsmDialect dialect = vchar64::AsmDialect::k64tass);

    // Atomically writes an 8-bit tile composition table as 6502 assembly with
    // sanitized inline comments for tiles that have non-empty names.
    [[nodiscard]] static vchar64::Result<qint64> saveTilesAsm(
        const QString& filename,
        const uint8_t* buffer,
        size_t bufferSize,
        size_t tileArea,
        const std::vector<QString>& tileNames,
        const QString& label,
        vchar64::AsmDialect dialect = vchar64::AsmDialect::k64tass);

    // Atomically writes a 16-bit tile composition table as 6502 assembly with
    // sanitized inline comments for tiles that have non-empty names.
    [[nodiscard]] static vchar64::Result<qint64> saveTilesAsm16(
        const QString& filename,
        const uint16_t* buffer,
        size_t wordCount,
        size_t tileArea,
        const std::vector<QString>& tileNames,
        const QString& label,
        vchar64::AsmDialect dialect = vchar64::AsmDialect::k64tass);

    // Normalizes `rawName` into a valid ISO C17 / 6502 identifier
    // (`[A-Za-z_][A-Za-z0-9_]*`). Replaces non-ASCII-alphanumeric characters
    // with `_`, falls back to `"vchar64_data"` when empty, and prepends `_`
    // when the leading character is an ASCII digit.
    [[nodiscard]] static QString sanitizeCIdentifier(const QString& rawName);

    // Atomically writes `#include <stdint.h>` and a single `const uint8_t`
    // array to `filename`.
    [[nodiscard]] static vchar64::Result<qint64> saveC(
        const QString& filename,
        const uint8_t* buffer,
        size_t bufferSize,
        const QString& label);

    // Atomically writes `#include <stdint.h>` and a single `const uint16_t`
    // array to `filename`.
    [[nodiscard]] static vchar64::Result<qint64> saveC16(
        const QString& filename,
        const uint16_t* buffer,
        size_t wordCount,
        const QString& label);

    // Atomically writes an 8-bit tile composition table as ISO C17 with
    // sanitized single-line C block comments for tiles that have non-empty
    // names.
    [[nodiscard]] static vchar64::Result<qint64> saveTilesC(
        const QString& filename,
        const uint8_t* buffer,
        size_t bufferSize,
        size_t tileArea,
        const std::vector<QString>& tileNames,
        const QString& label);

    // Atomically writes a 16-bit tile composition table as ISO C17 with
    // sanitized single-line C block comments for tiles that have non-empty
    // names.
    [[nodiscard]] static vchar64::Result<qint64> saveTilesC16(
        const QString& filename,
        const uint16_t* buffer,
        size_t wordCount,
        size_t tileArea,
        const std::vector<QString>& tileNames,
        const QString& label);

    // Atomically writes 4-bit character materials as 6502 assembly, prepending
    // `MAT_<NAME> = $XX` constants for all named entries in `materialPalette`.
    [[nodiscard]] static vchar64::Result<qint64> saveMaterialsAsm(
        const QString& filename,
        const uint8_t* buffer,
        size_t bufferSize,
        const vchar64::MaterialPalette& materialPalette,
        const QString& label,
        vchar64::AsmDialect dialect = vchar64::AsmDialect::k64tass);

    // Atomically writes 4-bit character materials as ISO C17, prepending
    // `#define MAT_<NAME> NU` constants for all named entries in
    // `materialPalette`.
    [[nodiscard]] static vchar64::Result<qint64> saveMaterialsC(
        const QString& filename,
        const uint8_t* buffer,
        size_t bufferSize,
        const vchar64::MaterialPalette& materialPalette,
        const QString& label);

    // Atomically encodes `image` as a PNG file via `QSaveFile`, rejecting a
    // null `QImage` before opening disk.
    [[nodiscard]] static vchar64::Result<qint64> savePNG(
        const QString& filename,
        const QImage& image);

    // Atomically writes `table` in VChar64's compact adaptive-width binary
    // kerning wire format. Validates `table.enabled && !table.glyphs.empty()`
    // and tile dimensions in `[1..32]` before touching disk.
    [[nodiscard]] static vchar64::Result<qint64> saveKerningRaw(
        const QString& filename,
        const vchar64::FontKerningTable& table,
        int tileWidthChars,
        int tileHeightChars);

    // Atomically writes a 2-byte little-endian `address` header followed by
    // `serializeKerningBinary()` bytes. Validates
    // `table.enabled && !table.glyphs.empty()` and tile dimensions in `[1..32]`
    // before touching disk.
    [[nodiscard]] static vchar64::Result<qint64> saveKerningPRG(
        const QString& filename,
        const vchar64::FontKerningTable& table,
        int tileWidthChars,
        int tileHeightChars,
        uint16_t address);

    // Atomically writes `table` as 6502 assembly matching
    // `serializeKerningBinary()` byte-for-byte using `dialect`. Emits unsigned
    // two's-complement hex literals (`$fa`/`$fffa`) across all four adaptive
    // `(index, metric)` width layouts and sanitizes inline Unicode code-point
    // annotations.
    [[nodiscard]] static vchar64::Result<qint64> saveKerningAsm(
        const QString& filename,
        const vchar64::FontKerningTable& table,
        int tileWidthChars,
        int tileHeightChars,
        vchar64::AsmDialect dialect = vchar64::AsmDialect::k64tass);

    // Atomically writes `table` as strict ISO C17 `stdint.h` arrays
    // (`kerning_header`, `kerning_left_margins`, `kerning_advance_widths`,
    // `kerning_pair_t`, and `kerning_pairs`). Omits `kerning_pairs[]` with a
    // comment when `pair_count == 0` to avoid illegal zero-length C arrays.
    [[nodiscard]] static vchar64::Result<qint64> saveKerningC(
        const QString& filename,
        const vchar64::FontKerningTable& table,
        int tileWidthChars,
        int tileHeightChars);

    // Atomically writes a map's 8-bit entity and trigger zone table as RAW
    // bytes.
    [[nodiscard]] static vchar64::Result<qint64> saveEntitiesRaw(
        const QString& filename,
        const vchar64::MapEntityLayer& layer,
        const std::vector<vchar64::EntityType>& types,
        const QSize& mapSize,
        const QSize& roomSize,
        vchar64::EntitySortOrder sortOrder);

    // Atomically writes a map's 8-bit entity and trigger zone table as a C64
    // PRG with a 2-byte little-endian load address.
    [[nodiscard]] static vchar64::Result<qint64> saveEntitiesPRG(
        const QString& filename,
        const vchar64::MapEntityLayer& layer,
        const std::vector<vchar64::EntityType>& types,
        const QSize& mapSize,
        const QSize& roomSize,
        vchar64::EntitySortOrder sortOrder,
        uint16_t address);

    // Atomically writes a map's 8-bit entity and trigger zone table as 6502
    // assembly (`ENT_<NAME>` constants and `$ff`/`$ffff` sentinel).
    [[nodiscard]] static vchar64::Result<qint64> saveEntitiesAsm(
        const QString& filename,
        const vchar64::MapEntityLayer& layer,
        const std::vector<vchar64::EntityType>& types,
        const QSize& mapSize,
        const QSize& roomSize,
        vchar64::EntitySortOrder sortOrder,
        const QString& label,
        vchar64::AsmDialect dialect = vchar64::AsmDialect::k64tass);

    // Atomically writes a map's 8-bit entity and trigger zone table as strict
    // ISO C17 (`#define ENT_<NAME>` and structs).
    [[nodiscard]] static vchar64::Result<qint64> saveEntitiesC(
        const QString& filename,
        const vchar64::MapEntityLayer& layer,
        const std::vector<vchar64::EntityType>& types,
        const QSize& mapSize,
        const QSize& roomSize,
        vchar64::EntitySortOrder sortOrder,
        const QString& label);

    // Orchestrates multi-section export of `state` (`CHARSET`, `MAP`, `COLORS`,
    // `CHAR_COLORS`, `TILES`, `SCREEN_COLORS`, `CHAR_MATERIALS`, `TILE_TAGS`,
    // `KERNING`, `ENTITIES`) in `format` (`RAW`, `PRG`, `ASM`, or `C`) and
    // updates `state`'s saved export settings.
    [[nodiscard]] static vchar64::Result<void> exportProjectAssets(
        State& state,
        const QString& filename,
        const State::ExportProperties& properties,
        State::ExportFormat format);
};

#endif // VCHAR64_STATEEXPORT_H_
