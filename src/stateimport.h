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
 * @file stateimport.h
 * @brief Headless binary file parsers and packed wire headers for `vchar64_core`.
 *
 * Defines `KoalaBitmapData`, `StateImport`, and
 * `#pragma pack(push, 1)` on-disk header structures for VChar64 projects
 * (v1–v6), CharPad CTM (v4, v5, and v9), Koala Painter bitmaps, and C64
 * PRG/raw charsets.
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include <QIODevice>
#include <QString>

#include "core/result.h"

class State;

/**
 * @brief Decoded Koala Painter (`.koa` / `.kla`) multicolor bitmap payload.
 *
 * Supports both canonical `10,003`-byte Koala files (2-byte LE load address +
 * 8,000-byte bitmap + 1,000-byte Screen RAM + 1,000-byte Color RAM + 1-byte
 * `$D021` background color) and `10,002`-byte Koala files omitting the trailing
 * background byte (`backgroundColor` defaults to `0`).
 */
struct KoalaBitmapData {
    static constexpr size_t kBitmapSize = 8000;
    static constexpr size_t kScreenRamSize = 1000;
    static constexpr size_t kColorRamSize = 1000;
    static constexpr qint64 kMinFileSize = 2 + 8000 + 1000 + 1000; // 10,002 bytes
    static constexpr qint64 kMaxFileSize = kMinFileSize + 1; // 10,003 bytes
    static constexpr qint64 kSizeWithoutBg = kMinFileSize;
    static constexpr qint64 kSizeWithBg = kMaxFileSize;

    uint16_t loadAddress = 0x6000U;
    std::array<uint8_t, kBitmapSize> bitmap { };
    std::array<uint8_t, kScreenRamSize> screenRam { };
    std::array<uint8_t, kColorRamSize> colorRam { };
    uint8_t backgroundColor = 0U;
};

/**
 * @brief Headless, bounds-checked binary importers for VChar64, CharPad CTM,
 *        PRG/64C, Raw charsets, and Koala Painter bitmaps.
 *
 * Every importer validates headers, dimensions, endianness, and payload sizes
 * into local staging buffers before committing to `State` via non-undo mutators,
 * guaranteeing zero `Qt6::Widgets` coupling and transactional failure safety.
 */
class StateImport {
public:
    using KoalaBitmap = KoalaBitmapData;

    /**
     * @brief Loads up to `2,048` raw glyph bytes from `device` into `state`.
     *
     * Payloads smaller than `2,048` bytes zero-pad the remaining glyphs; payloads
     * larger than `2,048` bytes clamp to `256` characters and record a non-fatal
     * warning in `ImportReport::warnings`.
     */
    [[nodiscard]] static vchar64::Result<vchar64::ImportReport> loadRaw(
        State& state,
        QIODevice& device);
    [[nodiscard]] static vchar64::Result<vchar64::ImportReport> loadRaw(
        State& state,
        const QString& filename);

    /**
     * @brief Loads a C64 `.prg` or `.64c` file (2-byte little-endian load address + raw glyph payload).
     *
     * @param state Destination document state (mutated only on success).
     * @param device Open, readable `QIODevice` containing at least 3 bytes (2-byte address + `>= 1` glyph byte).
     * @param outAddress Optional output receiving the decoded 16-bit little-endian load address.
     */
    [[nodiscard]] static vchar64::Result<vchar64::ImportReport> loadPRG(
        State& state,
        QIODevice& device,
        quint16* outAddress = nullptr);
    [[nodiscard]] static vchar64::Result<vchar64::ImportReport> loadPRG(
        State& state,
        const QString& filename,
        quint16* outAddress = nullptr);

    /**
     * @brief Loads a CharPad `.ctm` v4 (`24`-byte header), v5 (`20`-byte header), or v9 (`19`-byte header) project.
     *
     * Peeks only the 4-byte `"CTM"` + version prefix before dispatching to `loadCTM4()`,
     * `loadCTM5()`, or `loadCTM9()`, avoiding cross-struct reinterpret-cast UB across differently
     * sized headers. `loadCTM4()` and `loadCTM5()` preserve high-nybble character materials
     * (`_charMaterials`) and per-character colors (`FOREGROUND_COLOR_PER_CHAR_DEF`); `loadCTM5()`
     * supports both expanded (`Formulaic`) and unexpanded Tile System (`Arbitrary`, `1..1,024`
     * tiles) files. `loadCTM9()` supports all five CharPad Pro display modes (`Text_HR`,
     * `Text_MC`, `Text_EC`, `Bitmap_HR`, and `Bitmap_MC`) with block-framed `$DA $Bn` payloads,
     * up to `4,096` Bitmap cells/tiles, per-char colors (`FOREGROUND_COLOR_PER_CHAR_DEF`),
     * `CHARMATRS`, `TILETAGS`, and `TILENAMES`.
     */
    [[nodiscard]] static vchar64::Result<vchar64::ImportReport> loadCTM(
        State& state,
        QIODevice& device);
    [[nodiscard]] static vchar64::Result<vchar64::ImportReport> loadCTM(
        State& state,
        const QString& filename);

    /**
     * @brief Loads a native `.vchar64proj` v1 through v6 file into `state`.
     *
     * Enforces explicit `qFromLittleEndian` conversion on all 16-bit header fields,
     * validates tile geometry, reads the v5/v6 16-byte `VChar64V5ExtHeader` (layout mode,
     * `1..1,024` tiles in v5 or `1..4,096` in v6 Bitmap modes, 8-bit/16-bit Arbitrary
     * `_tileTable`, 8-bit/16-bit LE map cells, optional v6 Screen RAM color planes, and
     * optional trailing v6 FourCC metadata chunks `"MNAM"`, `"KERN"`, `"CHCL"`, `"CHMT"`,
     * `"TLTG"`, and `"TLNM"`), validates `num_maps` (`1..255`), `color_mode` (`0..3`),
     * and aggregate `kMaxTotalMapCells` bounds before allocating buffers.
     */
    [[nodiscard]] static vchar64::Result<vchar64::ImportReport> loadVChar64(
        State& state,
        QIODevice& device);
    [[nodiscard]] static vchar64::Result<vchar64::ImportReport> loadVChar64(
        State& state,
        const QString& filename);

    /** @brief Parses and validates a `10,002`-byte or `10,003`-byte Koala Painter multicolor bitmap. */
    [[nodiscard]] static vchar64::Result<KoalaBitmapData> loadKoala(QIODevice& device);
    [[nodiscard]] static vchar64::Result<KoalaBitmapData> loadKoala(const QString& filename);

#pragma pack(push, 1)
    /** @brief Packed 24-byte CharPad v4 file header (`"CTM\x04"`). */
    struct CTMHeader4 {
        char id[3]; // "CTM"
        uint8_t version; // 4
        uint8_t colors[4]; // BGR, MC1, MC2, RAM
        uint8_t color_mode; // 0 = Global, 1 = Per Tile, 2 = Per Tile Cell
        uint8_t vic_res; // 0 = Hi Resolution, 1 = Multicolour
        uint16_t num_chars; // 16-bit LE, Number of chars - 1
        uint8_t num_tiles; // Number of tiles - 1
        uint8_t tile_width; // Tile Width (1-32)
        uint8_t tile_height; // Tile Height (1-32)
        uint16_t map_width; // 16-bit LE Map width
        uint16_t map_height; // 16-bit LE Map height
        uint8_t expanded; // 1 = Expanded form
        uint8_t reserved[4]; // Total header size: 24 bytes
    };
    static_assert(sizeof(CTMHeader4) == 24, "Invalid CTMHeader4 size");

    /** @brief Packed 20-byte CharPad v5 file header (`"CTM\x05"`). */
    struct CTMHeader5 {
        char id[3]; // "CTM"
        uint8_t version; // 5
        uint8_t colors[4]; // BGR, MC1, MC2, RAM
        uint8_t color_mode; // 0 = Global, 1 = Per Tile, 2 = Per Character
        uint8_t flags; // bit 0: Tile System, bit 1: Expanded, bit 2: Multicolour
        uint16_t num_chars; // 16-bit LE, Number of chars - 1
        uint16_t num_tiles; // 16-bit LE, Number of tiles - 1
        uint8_t tile_width; // Tile Width (1-32, or 0 when Tile System disabled)
        uint8_t tile_height; // Tile Height (1-32, or 0 when Tile System disabled)
        uint16_t map_width; // 16-bit LE Map width
        uint16_t map_height; // 16-bit LE Map height
    };
    static_assert(sizeof(CTMHeader5) == 20, "Invalid CTMHeader5 size");

    /** @brief Packed 19-byte CharPad Pro v9 file header (`"CTM\x09"`). */
    struct CTMHeader9 {
        char id[3]; // "CTM"
        uint8_t version; // 9
        uint8_t display_mode; // 0 = Text_HR, 1 = Text_MC, 2 = Text_EC, 3 = Bitmap_HR, 4 = Bitmap_MC
        uint8_t color_method; // 0 = Per-project, 1 = Per-tile, 2 = Per-char
        uint8_t keymap_and_flags; // High nybble: key map (0..10); bit 0: Tile System enable
        uint16_t flexi_grid_width; // 16-bit LE map flexi-grid width
        uint16_t flexi_grid_height; // 16-bit LE map flexi-grid height
        uint8_t flexi_grid_config; // ETUx:xxCC flexi-grid flags
        uint8_t bg_colors[4]; // VIC Bg0 ($D021), Bg1 ($D022), Bg2 ($D023), Bg3 ($D024)
        uint8_t proj_colors[3]; // Per-project colors: [0]=CmxLo, [1]=VmxLo, [2]=VmxHi
    };
    static_assert(sizeof(CTMHeader9) == 19, "Invalid CTMHeader9 size");

    /** @brief Packed 32-byte native `.vchar64proj` file header (versions 1 through 6). */
    struct VChar64Header {
        char id[5]; // "VChar"
        uint8_t version; // 1..6 (4 adds ECM; 5 adds num_maps & v5 ext header; 6 adds Bitmap modes, >256 chars, & Screen RAM colors)
        uint8_t colors[4]; // BGR ($D021), MC1/BG1/VmxHi ($D022), MC2/BG2/VmxLo ($D023), RAM/CmxLo ($D800)
        uint8_t vic_res; // 0 = Hi-Res, 1 = Multicolour, 2 = ECM, 3 = Bitmap Hi-Res (v6), 4 = Bitmap Multicolor (v6)
        uint16_t num_chars; // 16-bit LE number of chars (256 in v1..v5; 1..4,096 in v6)
        uint8_t tile_width; // 1-32
        uint8_t tile_height; // 1-32
        uint8_t char_interleaved; // 1-128

        // v2+ fields
        uint8_t color_mode; // 0 = Global, 1 = Per Tile, 2 = Per Map Cell (v5+), 3 = Per Char Def (v6+)
        uint16_t map_width; // 16-bit LE Map width
        uint16_t map_height; // 16-bit LE Map height

        // v3+ fields
        uint16_t address_charset; // 16-bit LE Charset export address
        uint16_t address_map; // 16-bit LE Map export address
        uint16_t address_attribs; // 16-bit LE Attribs/Colors export address
        uint8_t export_features; // bitmask: charset(1<<0)..tiles(1<<6) in v5, screen_colors(1<<7) in v6
        uint8_t export_format; // 0: RAW, 1: PRG, 2: ASM, 3: C
        uint8_t keyboard_mapping; // 0: C64 screen code, 1: Atari 8-bit

        // v4+ / v5+ fields (replaces v3's reserved[2]; zeroed in legacy v3)
        uint8_t bg_color_3; // v4+: $D024 ECM Background Color #3 (0..15)
        uint8_t num_maps; // v5+: Number of maps (1..255); zeroed in legacy v3/v4, ignored in v1..v4
    };
    static_assert(sizeof(VChar64Header) == 32, "Invalid VChar64Header size");

    /** @brief Packed 16-byte extension header immediately following `VChar64Header` in `.vchar64proj` v5–v6. */
    struct VChar64V5ExtHeader {
        uint8_t tile_layout_mode; // 0 = Formulaic, 1 = Arbitrary
        uint8_t map_cell_width; // 1 = uint8_t map cells (num_tiles <= 256), 2 = uint16_t LE map cells
        uint16_t num_tiles; // 16-bit LE active tile count (1..1,024 in v5; 1..4,096 in v6 Bitmap)
        uint16_t colors_count; // 16-bit LE tile-colors block size in bytes
        uint16_t address_tiles; // 16-bit LE PRG export address for `-tiles` (default 0x4800)
        uint8_t map_export_width; // 0 = Auto, 1 = 8-bit, 2 = 16-bit LE
        uint8_t reserved[7]; // v5: zeroed; v6: [0]=tile_table_cell_width (1|2), [1]=has_screen_colors (0|1), [2..3]=LE address_screen_colors, [4]=v6_flags (bit 0: trailing FourCC metadata chunks), [5..6]=0
    };
    static_assert(sizeof(VChar64V5ExtHeader) == 16, "Invalid VChar64V5ExtHeader size");

    /** @brief Bitmask flag in `VChar64V5ExtHeader::reserved[4]` indicating trailing v6 FourCC metadata chunks. */
    static constexpr uint8_t kV6FlagHasMetadataChunks = 0x01U;
    /** @brief Bitmask flag in `VChar64V5ExtHeader::reserved[4]` indicating per-map `(width, height)` size table precedes map buffers. */
    static constexpr uint8_t kV6FlagVariableMapSizes = 0x02U;
#pragma pack(pop)

private:
    [[nodiscard]] static vchar64::Result<vchar64::ImportReport> loadCTM4(
        State& state,
        QIODevice& device);
    [[nodiscard]] static vchar64::Result<vchar64::ImportReport> loadCTM5(
        State& state,
        QIODevice& device);
    [[nodiscard]] static vchar64::Result<vchar64::ImportReport> loadCTM9(
        State& state,
        QIODevice& device);
};
