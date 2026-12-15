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
 * Defines `KoalaBitmapData`, `StateImport`, and `#pragma pack(push, 1)` on-disk
 * header structures for VChar64 projects (v1–v6), CharPad CTM (v4, v5, and v9),
 * Koala Painter multicolor bitmaps, C64 PRG/raw charsets, and VICE emulator
 * `.vsf` machine snapshots (`C64` and `C128`).
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <QIODevice>
#include <QSize>
#include <QString>

#include "core/entitylayer.h"
#include "core/result.h"
#include "core/spritebank.h"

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
 * @brief Decoded OCP Art Studio (`.art` Hi-Res, 9,002/9,009 B) or Advanced Art Studio
 *        (`.ocp` Multicolor, 10,018 B) C64 bitmap image payload.
 */
struct ArtStudioImageData {
    static constexpr size_t kBitmapSize = 8000;
    static constexpr size_t kScreenRamSize = 1000;
    static constexpr size_t kColorRamSize = 1000;
    static constexpr qint64 kHiResMinSize = 2 + 8000 + 1000; // 9,002 bytes
    static constexpr qint64 kHiResFullSize = 2 + 8000 + 1000 + 7; // 9,009 bytes (includes border/bg trailer)
    static constexpr qint64 kAdvancedMcSize = 2 + 8000 + 1000 + 16 + 1000; // 10,018 bytes

    bool multicolor = false;
    uint16_t loadAddress = 0x2000U;
    std::array<uint8_t, kBitmapSize> bitmap { };
    std::array<uint8_t, kScreenRamSize> screenRam { };
    std::array<uint8_t, kColorRamSize> colorRam { };
    uint8_t borderColor = 0U;
    uint8_t backgroundColor = 0U;
};

/** @brief Strategy for ripping C64 hardware sprites from a VICE `.vsf` snapshot. */
enum class ViceSpriteRipMode : uint8_t {
    kNone = 0, /**< Do not import sprites from the snapshot. */
    kActiveVicSprites = 1, /**< Rip enabled VIC-II sprites (`$D015`, `$D01C`, `$D025–$D02E`, Screen `+$03F8..$03FF`). */
    kRamBank = 2, /**< Rip contiguous 64-byte aligned sprites from `spriteBankAddress`. */
};

/**
 * @brief Parameters for ripping charsets, screen maps, tile tables, 40x25
 *        bitmaps, hardware sprites, and sprite entities from a parsed VICE
 *        64 KiB snapshot dump at arbitrary byte offsets.
 */
struct ViceRipConfig {
    uint16_t charsetOrBitmapAddress = 0x2000U;
    uint16_t screenRamAddress = 0x0400U;
    // Negative values read hardware Color RAM ($D800) from the VIC-II module;
    // 0..0xFFFF reads color bytes directly from the 64 KiB RAM dump.
    int32_t colorRamAddress = -1;
    uint8_t characterMode = 0U; // State::CharacterMode enum value
    uint8_t foregroundColorMode = 2U; // State::ForegroundColorMode enum value
    bool pictureRipMode = false; // True rips 40x25 Bitmap Hi-Res or Multicolor
    bool useTileTable = false; // True rips an Arbitrary 1x1..4x4 tile table from RAM
    uint16_t tileTableAddress = 0x0000U;
    QSize tileSize { 1, 1 };
    int tileCount = 64;
    QSize mapSize { 40, 25 };
    ViceSpriteRipMode spriteMode = ViceSpriteRipMode::kNone;
    uint16_t spriteBankAddress = 0x2000U;
    int spriteCount = 16; /**< Number of 64-byte blocks to rip in `kRamBank` mode (`1..256`). */
    bool spriteBankMulticolor = false; /**< Hi-Res (`false`) or Multicolor (`true`) for `kRamBank`. */
    bool placeActiveSpritesAsEntities = false; /**< In `kActiveVicSprites`, place sprites on the map as linked entities. */
};

/**
 * @brief Headless, bounds-checked binary importers for VChar64, CharPad CTM,
 *        PRG/64C, Raw charsets, Koala Painter bitmaps, and VICE snapshots.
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

    /** @brief Parses and validates an OCP Art Studio (`.art`, 9,002/9,009 B) or Advanced Art Studio (`.ocp`, 10,018 B) bitmap. */
    [[nodiscard]] static vchar64::Result<ArtStudioImageData> loadArtStudio(QIODevice& device);
    [[nodiscard]] static vchar64::Result<ArtStudioImageData> loadArtStudio(const QString& filename);
    /** @brief Loads a decoded `ArtStudioImageData` directly into `state` as a 40x25 Bitmap Hi-Res or Bitmap Multicolor project. */
    [[nodiscard]] static vchar64::Result<vchar64::ImportReport> importArtStudioIntoState(
        State& state,
        const ArtStudioImageData& image);

    /**
     * @brief Extracts 64 KiB C64 RAM, VIC-II bank/charset/screen pointers, Color RAM, and VIC registers from a VICE `.vsf` snapshot.
     *
     * Supports both `C64` (`C64MEM`) and `C128` (`C128MEM` Bank 0) snapshots, as well as
     * CIA2 `$DD00` module v1.0 (`35` payload bytes) and v1.1+ (`39` payload bytes) to
     * compute the active 16 KiB VIC-II bank (`(3 - (ora & 0x03)) * 0x4000`).
     */
    [[nodiscard]] static vchar64::Result<vchar64::ImportReport> parseVICESnapshot(
        QIODevice& device,
        uint8_t* buffer64k,
        uint16_t* outCharsetAddress,
        uint16_t* outScreenRAMAddress,
        uint8_t* outColorRAMBuf,
        uint8_t* outVICRegistersBuf);
    [[nodiscard]] static vchar64::Result<vchar64::ImportReport> parseVICESnapshot(
        const QString& filename,
        uint8_t* buffer64k,
        uint16_t* outCharsetAddress,
        uint16_t* outScreenRAMAddress,
        uint8_t* outColorRAMBuf,
        uint8_t* outVICRegistersBuf);

    /**
     * @brief Rips a charset + screen map, arbitrary tile table, or 40x25 bitmap
     *        into `state` from parsed VICE snapshot buffers using arbitrary byte offsets.
     */
    [[nodiscard]] static vchar64::Result<vchar64::ImportReport> ripFromViceSnapshot(
        State& state,
        const uint8_t* buffer64k,
        const uint8_t* colorRam1024,
        const uint8_t* vicRegisters64,
        const ViceRipConfig& config);

    /**
     * @brief Extracts hardware sprites (and optional linked map entities for active VIC
     *        sprites) from a parsed 64 KiB VICE snapshot dump and 64-byte VIC-II register file.
     *
     * In `kActiveVicSprites` mode, reads `$D015` (enable mask), `$D01C` (multicolor mask),
     * `$D025`/`$D026` (shared multicolors), `$D027..$D02E` (per-sprite colors), Screen RAM
     * `+$03F8..$03FF` sprite pointers inside the active 16 KiB VIC bank, and `$D000..$D010`
     * coordinates to pair overlapping Hi-Res outlines with Multicolor bodies automatically.
     */
    [[nodiscard]] static vchar64::SpriteBank ripSpritesFromViceSnapshot(
        const uint8_t* buffer64k,
        const uint8_t* vicRegisters64,
        const ViceRipConfig& config,
        std::vector<vchar64::EntityType>* outEntityTypes = nullptr,
        vchar64::MapEntityLayer* outEntityLayer = nullptr);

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

    /** @brief Packed 37-byte top-level VICE `.vsf` file header. */
    struct VICESnapshotHeader {
        char id[19]; // "VICE Snapshot File\032"
        uint8_t major;
        uint8_t minor;
        char machine[16]; // "C64", "C128", ...
    };
    static_assert(sizeof(VICESnapshotHeader) == 37, "Invalid VICESnapshotHeader size");

    /** @brief Packed 21-byte optional VICE 2.4.x+ `"VICE Version\032"` header extension. */
    struct VICESnapshotVersion {
        char id[13]; // "VICE Version\032"
        uint8_t viceversion[4];
        uint32_t vice_svn_rev;
    };
    static_assert(sizeof(VICESnapshotVersion) == 21, "Invalid VICESnapshotVersion size");

    /** @brief Packed 22-byte header preceding each module chunk inside a VICE `.vsf` stream. */
    struct VICESnapshotModule {
        char moduleName[16];
        uint8_t major;
        uint8_t minor;
        uint32_t length; // 32-bit LE total module size (including this 22-byte header)
    };
    static_assert(sizeof(VICESnapshotModule) == 22, "Invalid VICESnapshotModule size");

    /** @brief Packed `C64MEM` module payload (4 CPU port bytes + 64 KiB system RAM; heap-allocated during parsing). */
    struct VICESnapshotC64Mem {
        uint8_t cpudata;
        uint8_t cpudir;
        uint8_t exrom;
        uint8_t game;
        uint8_t ram[65536];
    };

    /** @brief Packed `C128MEM` module payload (11 MMU bytes + 256 KiB RAM across 4 banks; heap-allocated during parsing). */
    struct VICESnapshotC128Mem {
        uint8_t mmu[11];
        uint8_t ram[4 * 65536];
    };

    /** @brief Packed `CIA2` module payload (`39` bytes in v1.1+; `ora & 0x03` selects the 16 KiB VIC-II bank). */
    struct VICESnapshotCIA2 {
        uint8_t ora;
        uint8_t orb;
        uint8_t ddra;
        uint8_t ddrb;
        uint16_t tac;
        uint16_t tbc;
        uint8_t tod_ten;
        uint8_t tod_sec;
        uint8_t tod_min;
        uint8_t tod_hr;
        uint8_t sdr;
        uint8_t ier;
        uint8_t cra;
        uint8_t crb;
        uint16_t tal;
        uint16_t tbl;
        uint8_t ifr;
        uint8_t pbstate;
        uint8_t srhbits;
        uint8_t alarm_ten;
        uint8_t alarm_sec;
        uint8_t alarm_min;
        uint8_t alarm_hr;
        uint8_t readicr;
        uint8_t todlatched;
        uint8_t todl_ten;
        uint8_t todl_sec;
        uint8_t todl_min;
        uint8_t todl_hr;
        uint32_t tod_ticks;
        uint16_t tastate;
        uint16_t tbstate;
    };

    /** @brief Packed `VIC-II` module payload providing 1 KiB Color RAM (`color_ram`) and 64 `$D000` registers (`registers`). */
    struct VICESnapshotVICII {
        uint8_t allow_bad_lines;
        uint8_t bad_line;
        uint8_t blank_enabled;
        uint8_t color_buf[40];
        uint8_t color_ram[1024];
        uint8_t idle_state;
        uint8_t lp_trigger;
        uint8_t lp_x;
        uint8_t lp_Y;
        uint8_t matrix_buf[40];
        uint8_t new_sprite_dma_mask;
        uint32_t ram_base;
        uint8_t raster_cycle;
        uint16_t raster_line;
        uint8_t registers[64];
    };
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
