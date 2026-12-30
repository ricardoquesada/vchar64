---
icon: material/file-code-outline
description: Complete binary file format specification for VChar64 project files (.vchar64proj v6), covering headers, data planes, v5 compatibility, and all 20 trailing FourCC metadata chunks.
---

# Project File Format (`.vchar64proj` v6)

This reference specifies the binary layout of native **VChar64 `.vchar64proj` v6** files (and their shared v5 header prefix). Use this specification when writing external level generators, converters (for example, from Tiled or custom asset tools), or project inspectors.

!!! tip "Building a game in a Makefile or CI pipeline?"
    You do **not** need to parse `.vchar64proj` files to extract game assets. Use the headless [`vchar64-cli`](export_and_cli.md#headless-vchar64-cli-reference) tool (`vchar64-cli info` and `vchar64-cli export`) to emit RAW, PRG, 6502 Assembly, or ISO C17 directly from `.vchar64proj` files.

---

## Conventions & Limits

- **Byte Order**: All multi-byte integers (`u16`, `i16`, `u32`) are **little-endian**.
- **Alignment**: Headers and records are tightly packed (`1`-byte alignment) with zero implicit padding.
- **Colors**: VChar64 masks VIC-II 4-bit color values (`0..15`) with `& 0x0F`. Bitmap Screen RAM color bytes pack two 4-bit colors as `(VmxHi << 4) | VmxLo` (default `0x10` = white `1` on black `0`).
- **Strings**: Unless noted as UTF-8 (`"MNAM"`), text names are printable ASCII (`0x20..0x7E`), trimmed to their maximum length.
- **Hard Bounds (Security & Validation)**:
  - Characters (`num_chars`): `1..256` in Text/ECM modes, or `1..4,096` in Bitmap modes.
  - Tiles (`num_tiles`): `1..1,024` in Text/ECM modes, or `1..4,096` in Bitmap modes.
  - Tile size (`tile_width × tile_height`): `1..32 × 1..32` characters.
  - Maps (`num_maps`): `1..255` maps per project.
  - Map dimensions: `1..4,096` cells per axis. A file holds at most `16,777,216` cells per map and `67,108,864` aggregate cells across all maps.
  - Metadata chunks: at most `256` trailing chunks. Each chunk allows a max payload of `1 MiB` (`1,048,576` bytes), except `"ENTY"` (`32 MiB` / `33,554,432` bytes), `"MSCR"` (`64 MiB + 4 KiB` / `67,112,960` bytes), and `"BNKS"` (`128 MiB` / `134,217,728` bytes).

!!! info "Bitmap Color Terminology (`VmxHi`, `VmxLo`, `CmxLo`)"
    In VIC-II and CharPad Pro terminology, **`Vmx`** is the **Video Matrix** (Screen RAM, e.g. `$0400–$07E7`). **`Cmx`** is the **Color Matrix** (`$D800` Color RAM). **`Hi`** and **`Lo`** refer to the high nybble (`bits 7..4`) and low nybble (`bits 3..0`) of a byte:

    | Pixel Bits | Bitmap Hi-Res (1bpp) | Bitmap Multicolor (2bpp) |
    | :--- | :--- | :--- |
    | `0` / `00` | `VmxLo` (Screen RAM low nybble, `bits 3..0`) | `$D021` (global background) |
    | `1` / `01` | `VmxHi` (Screen RAM high nybble, `bits 7..4`) | `VmxHi` (Screen RAM high nybble, `bits 7..4`) |
    | `10` | — | `VmxLo` (Screen RAM low nybble, `bits 3..0`) |
    | `11` | — | `CmxLo` (`$D800` Color RAM low nybble, `bits 3..0`) |

---

## Container Overview

A `.vchar64proj` v6 file consists of a fixed 48-byte header prefix, sequential binary data planes, and an optional stream of length-prefixed FourCC metadata chunks:

```mermaid
flowchart LR
    H1["VChar64Header<br/>32 bytes (0x00..0x1F)"] --> H2["VChar64V5ExtHeader<br/>16 bytes (0x20..0x2F)"]
    H2 --> P1["Charset &<br/>Tile Colors"]
    P1 --> P2["Optional Arbitrary<br/>Tile Table"]
    P2 --> P3["Optional Variable<br/>Map Sizes"]
    P3 --> P4["Tile Maps &<br/>$D800 Color Maps"]
    P4 --> P5["Optional Screen RAM<br/>Color Planes"]
    P5 --> C["Optional Trailing<br/>FourCC Chunks (v6)"]
```

### Version History & Canonical v6 Saving

| Version | Key Additions |
| :--- | :--- |
| **v1** | 32-byte base header, charset, implicit `40×25` map. |
| **v2** | `color_mode` (`0..1`), `map_width`, `map_height`, 256-byte tile colors, single map plane. |
| **v3** | PRG export addresses, `export_features`, `export_format`, `keyboard_mapping`. |
| **v4** | Extended Color Mode (`vic_res = 2`) and `bg_color_3` (`$D024`). |
| **v5** | 16-byte `VChar64V5ExtHeader`, `1..255` maps, Arbitrary tile table (`1..1,024` tiles), 16-bit LE maps, per-map `$D800` Color RAM planes. |
| **v6** | Bitmap Hi-Res and Multicolor (`vic_res = 3..4`), up to `4,096` chars/tiles, and 2D Sheet layout. Also adds `Per Char Def`, 16-bit tile tables, variable map sizes, Screen RAM colors, and FourCC chunks. |

!!! note "Always Saved as v6"
    VChar64 **always writes v6** regardless of which features are active, adding zero extra bytes when optional v6 planes and trailing metadata chunks are unused. `StateImport` continues to load legacy **v1–v5** project files transparently. External writers should always emit **v6**.

---

## Base Header (`VChar64Header`, 32 Bytes)

Located at file offset `0x00` through `0x1F`:

| Offset | Size | Type | Field | Description |
| :--- | :--- | :--- | :--- | :--- |
| `0x00` | `5` | `char[5]` | `id` | ASCII magic `"VChar"` (`56 43 68 61 72`). |
| `0x05` | `1` | `u8` | `version` | Format version (`6` for v6; legacy readers also accept `1..5`). |
| `0x06` | `4` | `u8[4]` | `colors` | Base VIC-II pen colors (`0..15`): `[0]` BG0 (`$D021`), `[1]` MC1/BG1/VmxHi (`$D022`), `[2]` MC2/BG2/VmxLo (`$D023`), `[3]` Global FG/CmxLo (`$D800`). |
| `0x0A` | `1` | `u8` | `vic_res` | Video mode: `0` = Hi-Res, `1` = Multicolor, `2` = ECM, `3` = Bitmap Hi-Res *(v6)*, `4` = Bitmap Multicolor *(v6)*. |
| `0x0B` | `2` | `u16 LE` | `num_chars` | Active character count (`256` typical in Text/ECM, `1..4,096` in Bitmap v6). |
| `0x0D` | `1` | `u8` | `tile_width` | Tile width in characters (`1..32`). |
| `0x0E` | `1` | `u8` | `tile_height` | Tile height in characters (`1..32`). |
| `0x0F` | `1` | `u8` | `char_interleaved` | Formulaic interleave stride (`1..255`). Must be `1` for Arbitrary layout. Holds row stride (`>= tile_width`, default `16`) for 2D Sheet layout. |
| `0x10` | `1` | `u8` | `color_mode` | Foreground color mode: `0` = Global, `1` = Per Tile, `2` = Per Map Cell (`$D800`), `3` = Per Char Def *(v6)*. |
| `0x11` | `2` | `u16 LE` | `map_width` | Width in tiles of map `0` (and all maps when uniform, `1..4,096`). |
| `0x13` | `2` | `u16 LE` | `map_height` | Height in tiles of map `0` (and all maps when uniform, `1..4,096`). |
| `0x15` | `2` | `u16 LE` | `address_charset` | PRG export load address for charset (default `0x3800`). |
| `0x17` | `2` | `u16 LE` | `address_map` | PRG export load address for map (default `0x4000`). |
| `0x19` | `2` | `u16 LE` | `address_attribs` | PRG export load address for colors/attribs (default `0x4400`). |
| `0x1B` | `1` | `u8` | `export_features` | Low 8 bits of export feature bitmask (see table below). High bits live in `"KERN"`, `"CHMT"`, `"TLTG"`, and `"XOPT"`. |
| `0x1C` | `1` | `u8` | `export_format` | Default export format: `0` = RAW, `1` = PRG, `2` = ASM, `3` = ISO C17. |
| `0x1D` | `1` | `u8` | `keyboard_mapping` | Legacy keyboard mapping: `0` = C64 screen codes, `1` = Atari 8-bit internal codes. *(Superseded by `"KMAP"` when present.)* |
| `0x1E` | `1` | `u8` | `bg_color_3` | ECM Background Color #3 (`$D024`, `0..15`). |
| `0x1F` | `1` | `u8` | `num_maps` | Number of maps in project (`1..255`). |

### `export_features` Bitmask (`0x1B` and `"XOPT"`)

| Bit | Mask | Flag | Stored In |
| :--- | :--- | :--- | :--- |
| `0` | `0x0001` | `EXPORT_FEATURE_CHARSET` | Header `0x1B` |
| `1` | `0x0002` | `EXPORT_FEATURE_MAP` | Header `0x1B` |
| `2` | `0x0004` | `EXPORT_FEATURE_COLORS` | Header `0x1B` |
| `3` | `0x0008` | `EXPORT_FEATURE_ECM_FULL_CHARSET` | Header `0x1B` |
| `4` | `0x0010` | `EXPORT_FEATURE_CURRENT_MAP_ONLY` | Header `0x1B` |
| `5` | `0x0020` | `EXPORT_FEATURE_CHAR_COLORS` (`$D800` map colors) | Header `0x1B` |
| `6` | `0x0040` | `EXPORT_FEATURE_TILES` | Header `0x1B` |
| `7` | `0x0080` | `EXPORT_FEATURE_SCREEN_COLORS` *(v6)* | Header `0x1B` |
| `8` | `0x0100` | `EXPORT_FEATURE_KERNING` *(v6)* | `"KERN"` / `"XOPT"` |
| `9` | `0x0200` | `EXPORT_FEATURE_CHAR_MATERIALS` *(v6)* | `"CHMT"` / `"XOPT"` |
| `10` | `0x0400` | `EXPORT_FEATURE_TILE_TAGS` *(v6)* | `"TLTG"` / `"XOPT"` |
| `11` | `0x0800` | `EXPORT_FEATURE_ENTITIES` *(v6)* | `"XOPT"` |

---

## Extension Header (`VChar64V5ExtHeader`, 16 Bytes)

Immediately follows `VChar64Header` at file offset `0x20` through `0x2F` in all v5 and v6 files:

| Offset | Size | Type | Field | Description |
| :--- | :--- | :--- | :--- | :--- |
| `0x20` | `1` | `u8` | `tile_layout_mode` | `0` = Formulaic (Linear/Interleaved), `1` = Arbitrary (`_tileTable`), `2` = Formulaic 2D Sheet *(v6 Text/ECM only)*. |
| `0x21` | `1` | `u8` | `map_cell_width` | Bytes per map cell: `1` (`u8`, requires `num_tiles <= 256`) or `2` (`u16 LE`). |
| `0x22` | `2` | `u16 LE` | `num_tiles` | Active tile count (`1..1,024` in Text/ECM, `1..4,096` in Bitmap). In Formulaic modes, must equal the exact formula tile count (see below). |
| `0x24` | `2` | `u16 LE` | `colors_count` | Byte count in the Tile Colors plane (`1..max_allowed_tiles`). Typically `num_tiles` in Arbitrary mode or `max(256, num_tiles)` in Formulaic mode. |
| `0x26` | `2` | `u16 LE` | `address_tiles` | PRG export load address for `-tiles` (default `0x4800`). |
| `0x28` | `1` | `u8` | `map_export_width` | Exported map cell width preference: `0` = Auto, `1` = 8-bit, `2` = 16-bit LE. |
| `0x29` | `1` | `u8` | `tile_table_cell_width` | *(v6, `0` in v5)* Bytes per Arbitrary tile table entry: `1` (`u8`) or `2` (`u16 LE`, used when `num_chars > 256`). |
| `0x2A` | `1` | `u8` | `has_screen_colors` | *(v6, `0` in v5)* `1` if Screen RAM color planes follow the `$D800` color maps, `0` otherwise. |
| `0x2B` | `2` | `u16 LE` | `address_screen_colors` | *(v6, `0` in v5)* PRG export load address for `-screen-colors` (default `0x4C00`). |
| `0x2D` | `1` | `u8` | `v6_flags` | *(v6, `0` in v5)* Bit `0` (`0x01`): trailing FourCC metadata chunks present. Bit `1` (`0x02`): per-map variable dimension table present. Bit `2` (`0x04`): sparse per-map Bitmap Screen RAM color planes stored in trailing `"MSCR"` chunk instead of dense Plane 7 map buffers. |
| `0x2E` | `2` | `u8[2]` | `reserved` | Zero-filled (`0x00, 0x00`). |

!!! info "Formulaic `num_tiles` Requirement"
    When `tile_layout_mode` is `0` (**Formulaic**), the importer checks:

    `num_tiles == max(1, num_chars / (tile_width * tile_height))`

    When `tile_layout_mode` is `2` (**Formulaic 2D Sheet**, Text/ECM only, with `row_stride = char_interleaved >= tile_width`), it checks:

    `num_tiles == max(1, (row_stride / tile_width) * ((num_chars / row_stride) / tile_height))`

---

## Core Binary Data Planes

Starting at file offset `0x30`, the binary planes appear in the following exact order:

### 1. Charset Plane

- **Size**: `num_chars * 8` bytes.
- **Layout**: `8` bytes per `8×8` character glyph, top row to bottom row, MSB (`bit 7`) leftmost pixel. In Multicolor modes, each byte holds four 2-bit pixel pairs (`00` = BG0, `01` = MC1, `10` = MC2, `11` = FG).

### 2. Tile Colors Plane

- **Size**: `colors_count` bytes.
- **Layout**: One byte per tile (`& 0x0F`), storing per-tile `$D800` Color RAM foreground colors (`0..15`, default `11`).

### 3. Arbitrary Tile Composition Table *(Conditional)*

- **Present when**: `tile_layout_mode == 1`.
- **Size**: `num_tiles * tile_width * tile_height * tile_table_cell_width` bytes.
- **Layout**: Flat array of character indices (`u8` if `tile_table_cell_width == 1`, `u16 LE` if `2`). Sub-character `(sub_x, sub_y)` of tile `t` sits at entry index:

```text
entry_index = t * (tile_width * tile_height) + sub_y * tile_width + sub_x
```

### 4. Per-Map Dimension Table *(Conditional, v6)*

- **Present when**: `(v6_flags & 0x02) != 0`.
- **Size**: `num_maps * 4` bytes.
- **Layout**: For each map `m` in `0 .. num_maps - 1`:

| Size | Type | Field | Description |
| :--- | :--- | :--- | :--- |
| `2` | `u16 LE` | `width` | Width of map `m` in tiles (`1..4,096`). |
| `2` | `u16 LE` | `height` | Height of map `m` in tiles (`1..4,096`). |

When `v6_flags & 0x02` is clear, every map has dimensions `(header.map_width, header.map_height)`. Let `cells(m) = width(m) * height(m)`.

### 5. Tile Map Planes

- **Size**: `sum(cells(m)) * map_cell_width` bytes across all `num_maps`.
- **Layout**: Sequential row-major buffers for map `0`, map `1`, …, map `num_maps - 1`. Each cell holds a tile index (`0 .. num_tiles - 1`) as `u8` (`map_cell_width == 1`) or `u16 LE` (`map_cell_width == 2`).

### 6. `$D800` Color Map Planes

- **Size**: `sum(cells(m))` bytes across all `num_maps`.
- **Layout**: Sequential row-major buffers (`1` byte per map cell, masked `& 0x0F`), storing per-cell `$D800` Color RAM foreground values for maps `0 .. num_maps - 1`.

### 7. Screen RAM Color Planes *(Conditional, v6)*

- **Present when**: `has_screen_colors == 1`.
- **Size**: `colors_count + sum(cells(m))` bytes when `(v6_flags & 0x04) == 0`, or `colors_count` bytes only when `(v6_flags & 0x04) != 0`.
- **Layout**:
  1. **Tile Screen Colors**: `colors_count` bytes of per-tile packed VIC-II Screen RAM bytes `(VmxHi << 4) | VmxLo` for Bank `0`.
  2. **Map Screen Color Planes** *(Present iff `(v6_flags & 0x04) == 0`)*: `num_maps` sequential row-major buffers (`cells(m)` bytes each) of per-cell packed Screen RAM bytes `(VmxHi << 4) | VmxLo`. In multi-bank projects that contain any Bitmap bank, VChar64 sets `v6_flags` bit `2` (`0x04`), omits these dense map planes here, and stores Bitmap map planes sparsely in the trailing [`MSCR`](#mscr-sparse-per-map-bitmap-screen-ram-colors) chunk.

---

## Trailing FourCC Metadata Chunks (v6)

When `(v6_flags & 0x01) != 0`, zero or more IFF-style chunks follow immediately after the last core data plane until EOF:

| Offset | Size | Type | Field | Description |
| :--- | :--- | :--- | :--- | :--- |
| `0` | `4` | `char[4]` | `fourcc` | 4-byte ASCII chunk identifier (for example, `"ENTY"`). |
| `4` | `4` | `u32 LE` | `byte_length` | Payload size in bytes (excludes this 8-byte header). |
| `8` | `byte_length` | `u8[]` | `payload` | Chunk-specific binary payload. |

!!! info "Forward Compatibility & Chunk Order"
    - Chunks may appear in any order, though VChar64 writes them in the table order below.
    - All metadata chunks are optional. Omitted chunks take project defaults.
    - Readers **must** skip unknown FourCC IDs by advancing `byte_length` bytes (and enforcing the chunk size/count limits).

### Chunk Summary Table

| FourCC | Version Byte | Purpose |
| :--- | :--- | :--- |
| [`MNAM`](#mnam-map-names) | *(none)* | Custom UTF-8 names for maps `0 .. num_maps - 1`. |
| [`KERN`](#kern-font-kerning-table) | `1` | Proportional font glyph margins, advances, code points, and kerning pairs. |
| [`CHCL`](#chcl-per-character-colors) | *(none)* | Per-character `$D800` Color RAM and optional Bitmap Screen RAM colors. |
| [`CHMT`](#chmt-character-materials) | *(none)* | 4-bit per-character collision material IDs (`0..15`) and export settings. |
| [`TLTG`](#tltg-tile-tags) | *(none)* | 8-bit per-tile gameplay tags (`0..255`) and export settings. |
| [`TLNM`](#tlnm-tile-names) | *(none)* | Printable ASCII names for tiles (`<= 32` chars). |
| [`MTNM`](#mtnm-material-palette-definitions) | `1` | Names and RGBA Material Vision colors for material IDs `0..15`. |
| [`TRRN`](#trrn-terrain-sets-autotiling) | `1` or `2` | 4-bit Edge (`NESW`) and Corner (`Wang`) autotiling terrain sets (`v2` adds per-set `bank_index`). |
| [`ENTY`](#enty-entities-and-trigger-zones) | `1` | Project-wide entity types plus per-map placed entities and trigger zones. |
| [`MCOL`](#mcol-per-map-color-overrides) | `1` | Optional per-map `$D021`–`$D024` / global FG color overrides. |
| [`RCOL`](#rcol-per-room-color-overrides) | `1` | Optional per-room `$D021`–`$D024` / global FG color overrides for Room Grid worlds. |
| [`ROOM`](#room-room-grid-configuration) | `1` | Room Grid slicing width, height, and overlay flags (`7` bytes). |
| [`XOPT`](#xopt-extended-export-options) | `1` | Extended export flags, assembler dialect, map order, RLE, bundle, and entity sort (`9` bytes). |
| [`ANIM`](#anim-tile-and-charset-animations) | `1` or `2` | PAL/NTSC tile frame-sequence animations and charset pixel-cycling animations (`v2` adds per-item `bank_index`). |
| [`HWP0`](#hwp0-target-hardware-profile) | `1` | Target 8-bit hardware profile enum (`2` bytes). |
| [`KMAP`](#kmap-text-mode-key-map) | `1` | Active Text Mode key map preset and optional 128-byte custom lookup table. |
| [`BNKS`](#bnks-shared-charset-tileset-banks) | `1` or `2` | Bank names (`0..N-1`) and full bank payloads (`1..N-1`) across all 5 VIC-II modes (`v2` adds per-bank video mode, color mode, tile geometry, and Bitmap screen colors; max `128 MiB`). |
| [`MBNK`](#mbnk-per-map-default-bank-indices) | `1` | Per-map default Charset/Tileset bank index (`0..63`) parallel to maps. |
| [`RBNK`](#rbnk-per-room-bank-overrides) | `1` | Sparse per-room Charset/Tileset bank overrides (`(map_idx, room_id, bank_idx)`). |
| [`MSCR`](#mscr-sparse-per-map-bitmap-screen-ram-colors) | `1` | Sparse per-map Bitmap Screen RAM color planes for multi-bank projects with `v6_flags & 0x04` (max `64 MiB + 4 KiB`). |

---

### `MNAM` — Map Names

Stores UTF-8 map names (clamped to `64` characters on load):

| Field | Type | Description |
| :--- | :--- | :--- |
| `entry_count` | `u16 LE` | Number of map name entries (`num_maps`). |
| `entries[entry_count]` | repeated | Each entry holds `u16 LE utf8_len` and then `utf8_len` UTF-8 bytes (no NUL terminator). |

---

### `KERN` — Font Kerning Table

Stores proportional font metrics, Unicode code points, kerning pairs, and kerning export preferences:

| Offset | Type | Field | Description |
| :--- | :--- | :--- | :--- |
| `0` | `u8` | `version` | Must be `1`. |
| `1` | `u8` | `flags` | Bit `0` (`0x01`): kerning enabled. Bit `1` (`0x02`): export kerning checked. Bits `2..7` must be `0`. |
| `2` | `u8` | `default_tracking_px` | Default inter-glyph tracking in pixels (`0..64`). |
| `3` | `u8` | `reserved` | `0x00`. |
| `4` | `u16 LE` | `address_kerning` | PRG export load address for `-kerning` (default `0x5000`). |
| `6` | `u16 LE` | `glyph_count` | Number of glyph entries (`0` if disabled, `1..num_tiles` if enabled). |
| `8` | `u16 LE` | `pair_count` | Number of kerning pairs (`0` if disabled, `0..65,535` if enabled). |

Followed immediately by:

- **`glyph_count` glyph records** (`8` bytes each): `i16 LE left_margin`, `u16 LE advance_width`, `u32 LE code_point` (UTF-32 scalar value, or `0` if unmapped).
- **`pair_count` pair records** (`6` bytes each): `u16 LE left_tile`, `u16 LE right_tile` (both `< glyph_count`), `i16 LE delta_px`.

---

### `CHCL` — Per-Character Colors

Stores per-character `$D800` Color RAM foreground colors (used by `color_mode == 3`, `Per Char Def`) and optional per-character Bitmap Screen RAM colors:

| Field | Type | Description |
| :--- | :--- | :--- |
| `count` | `u16 LE` | Character entry count (`1..num_chars`). |
| `char_colors[count]` | `u8[count]` | Per-character `$D800` foreground color (`& 0x0F`). |
| `has_screen_colors` | `u8` | `0` or `1`. |
| `char_screen_colors[count]` | `u8[count]` | *(Present iff `has_screen_colors == 1`)* Packed `(VmxHi << 4) | VmxLo` per character. |

---

### `CHMT` — Character Materials

Stores 4-bit per-character collision/material IDs (`0..15`) and material export settings:

| Field | Type | Description |
| :--- | :--- | :--- |
| `export_enabled` | `u8` | `0` or `1` (`EXPORT_FEATURE_CHAR_MATERIALS`). |
| `address_materials` | `u16 LE` | PRG export load address for `-materials` (default `0x5400`). |
| `count` | `u16 LE` | Material byte count (`0..num_chars`). `0` is valid when only export preferences differ. |
| `materials[count]` | `u8[count]` | Per-character 4-bit material ID (`& 0x0F`). |

---

### `TLTG` — Tile Tags

Stores 8-bit per-tile gameplay tags (`0..255`) and tile-tag export settings:

| Field | Type | Description |
| :--- | :--- | :--- |
| `export_enabled` | `u8` | `0` or `1` (`EXPORT_FEATURE_TILE_TAGS`). |
| `address_tile_tags` | `u16 LE` | PRG export load address for `-tile-tags` (default `0x5800`). |
| `count` | `u16 LE` | Tag byte count (`0..num_tiles`). `0` is valid when only export preferences differ. |
| `tags[count]` | `u8[count]` | Per-tile 8-bit tag (`0..255`). |

---

### `TLNM` — Tile Names

Stores per-tile names (sanitized to printable ASCII, max `32` characters):

| Field | Type | Description |
| :--- | :--- | :--- |
| `entry_count` | `u16 LE` | Number of tile name entries (`<= num_tiles`). |
| `entries[entry_count]` | repeated | Each entry holds `u16 LE byte_len` and then `byte_len` ASCII/UTF-8 bytes. |

---

### `MTNM` — Material Palette Definitions

Stores Material Vision display colors and exported `MAT_<NAME>` names for the 16 material IDs (`0..15`):

| Field | Type | Description |
| :--- | :--- | :--- |
| `version` | `u8` | Must be `1`. |
| `material_count` | `u8` | Entry count (`1..16`, normally `16`). |
| `entries[material_count]` | repeated | Each entry: `u8 r`, `u8 g`, `u8 b`, `u8 a`, `u8 name_len` (`0..32`), `char[name_len]` (printable ASCII). |

---

### `TRRN` — Terrain Sets (Autotiling)

Stores up to `32` editor autotiling [Terrain Sets](terrains.md):

| Field | Type | Description |
| :--- | :--- | :--- |
| `version` | `u8` | `1` (all sets target Bank 0) or `2` (adds `u8 bank_index` after `match_type` in each set). |
| `set_count` | `u16 LE` | Number of terrain sets (`0..32`). |
| `sets[set_count]` | repeated | Terrain set records (layout below). |

Each **Terrain Set** record contains:

| Field | Type | Description |
| :--- | :--- | :--- |
| `set_name_len` + `set_name` | `u8` + `char[]` | Printable ASCII set name (`0..32` bytes). |
| `match_type` | `u8` | `0` = Edge 4-bit (`NESW`), `1` = Corner 4-bit (`Wang`). |
| `bank_index` | `u8` | *(Present iff `version >= 2`)* Target Charset/Tileset bank index (`0..63`). |
| `empty_tile` | `u16 LE` | Erase tile index (`0 .. num_tiles - 1`). |
| `terrain_count` | `u8` | Number of named terrains (`0..15`, 1-based IDs `1..terrain_count`). |
| `terrains[terrain_count]` | repeated | Each terrain: `u8 r`, `u8 g`, `u8 b`, `u8 name_len` (`0..32`), `char[name_len]`. |
| `mask_count` | `u16 LE` | Number of non-empty tile masks (`0..4,096`). |
| `masks[mask_count]` | repeated | `7` bytes each: `u16 LE tile_id`, `u8 base_terrain`, `u8 sides[4]` (`N, E, S, W` in Edge mode, `NW, NE, SW, SE` in Corner mode). |

---

### `ENTY` — Entities and Trigger Zones

Stores project-wide [Entity Types](entities.md) and per-map entity/zone layers (max payload `32 MiB`):

| Field | Type | Description |
| :--- | :--- | :--- |
| `version` | `u8` | `1` *(reader also skips an extra trailing `u16 LE` per type in legacy `version == 2` files)*. |
| `type_count` | `u16 LE` | Number of entity archetypes (`0..256`). |
| `types[type_count]` | repeated | Entity archetype records (below). |
| `layer_count` | `u16 LE` | Number of per-map entity layers (`0..255`). |
| `layers[layer_count]` | repeated | Per-map entity and trigger zone records (below). |

*ASCII string helper used inside `"ENTY"`*: `u8 len` (`0..32`) followed by `len` printable ASCII bytes.

Each **Entity Type** record:

| Field | Type | Description |
| :--- | :--- | :--- |
| `type_id` | `u8` | Archetype ID (`0..255`). |
| `r`, `g`, `b` | `u8[3]` | Badge display color. |
| `param_count` | `u8` | Active parameter slots (`0..4`). |
| `default_params` | `u8[4]` | Default byte values for `p0..p3`. |
| `name` | ASCII string | Type name (`0..32` bytes). |
| `param_names[4]` | 4 × ASCII string | Names for `p0`, `p1`, `p2`, `p3`. |

Each **Map Entity Layer** record (indexed by map `0 .. layer_count - 1`):

| Field | Type | Description |
| :--- | :--- | :--- |
| `entity_count` | `u16 LE` | Placed entities on this map (`0..4,096`). |
| `entities[entity_count]` | repeated | `9` bytes each: `u16 LE x`, `u16 LE y`, `u8 type_id`, `u8 params[4]`. |
| `zone_count` | `u16 LE` | Trigger zones on this map (`0..1,024`). |
| `zones[zone_count]` | repeated | `u16 LE x`, `u16 LE y`, `u16 LE width` (`>= 1`), `u16 LE height` (`>= 1`), `u8 tag`, ASCII string `name`. |

---

### `MCOL` — Per-Map Color Overrides

Stores optional per-map VIC-II `$D021`–`$D024` and global foreground overrides:

| Field | Type | Description |
| :--- | :--- | :--- |
| `version` | `u8` | Must be `1`. |
| `count` | `u16 LE` | Override count (`0..255`, normally `num_maps`). |
| `overrides[count]` | repeated | `6` bytes each: `u8 enabled` (`0` or `1`), `u8 pen_colors[5]` (`BG0, MC1/BG1, MC2/BG2, FG, BG3`, each `& 0x0F`). |

---

### `RCOL` — Per-Room Color Overrides

Stores sparse per-room VIC-II `$D021`–`$D024` and global foreground overrides for Room Grid worlds (precedence: Room → Map → Base Project):

| Field | Type | Description |
| :--- | :--- | :--- |
| `version` | `u8` | Must be `1`. |
| `entry_count` | `u32 LE` | Number of per-room override entries. |
| `entries[entry_count]` | repeated | `10` bytes each: `u16 LE map_index`, `u16 LE room_index`, `u8 enabled` (`0` or `1`), `u8 pen_colors[5]` (`BG0, MC1/BG1, MC2/BG2, FG, BG3`, each `& 0x0F`). |

---

### `ROOM` — Room Grid Configuration

Fixed `7`-byte payload storing room-slicing geometry (also populated when importing CharPad Pro CTM v9 Flexi-Grid settings):

| Offset | Type | Field | Description |
| :--- | :--- | :--- | :--- |
| `0` | `u8` | `version` | Must be `1`. |
| `1` | `u8` | `enabled` | `0` or `1`. |
| `2` | `u16 LE` | `room_width` | Room width in tiles (`1..4,096`, default `20`). |
| `4` | `u16 LE` | `room_height` | Room height in tiles (`1..4,096`, default `12`). |
| `6` | `u8` | `show_room_indices` | `0` or `1`. |

---

### `XOPT` — Extended Export Options

Fixed `9`-byte payload storing assembler dialect, map ordering, compression, bundling, and entity export settings:

| Offset | Type | Field | Description |
| :--- | :--- | :--- | :--- |
| `0` | `u8` | `version` | Must be `1`. |
| `1` | `u16 LE` | `features` | Full 16-bit `export_features` bitmask (carries bit `11` `EXPORT_FEATURE_ENTITIES`). |
| `3` | `u16 LE` | `entities_address` | PRG export load address for `-entities` (default `0x5C00`). |
| `5` | `u8` | `asm_dialect` | `0` = `64tass`, `1` = `kickasm`, `2` = `ca65`, `3` = `acme`, `4` = `dasm`. |
| `6` | `u8` | `map_export_order` | `0` = Row-Major, `1` = Column-Major, `2` = Room-Sliced. |
| `7` | `u8` | `option_flags` | Bit `0` (`0x01`): `rle_compress_map`. Bit `1` (`0x02`): `bundle_single_file`. |
| `8` | `u8` | `entity_sort_order` | `0` = None, `1` = By X, `2` = By Y, `3` = By Room. |

---

### `ANIM` — Tile and Charset Animations

Stores project-wide [Animations](animations_and_preview.md):

| Field | Type | Description |
| :--- | :--- | :--- |
| `version` | `u8` | `1` (all items target Bank 0) or `2` (adds `u8 bank_index` after `name` in each tile animation and char-cycle record). |
| `video_standard` | `u8` | `0` = PAL (`50 Hz`), `1` = NTSC (`60 Hz`). |
| `tile_anim_count` | `u16 LE` | Number of tile frame animations (`0..256`). |
| `char_cycle_count` | `u16 LE` | Number of charset pixel-cycle animations (`0..256`). |
| `tile_anims[tile_anim_count]` | repeated | Tile animation records (below). |
| `char_cycles[char_cycle_count]` | repeated | Charset cycle records (below). |

Each **Tile Animation** record:

| Field | Type | Description |
| :--- | :--- | :--- |
| `name_len` + `name` | `u8` + `char[]` | Printable ASCII name (`0..32` bytes). |
| `bank_index` | `u8` | *(Present iff `version >= 2`)* Target Charset/Tileset bank index (`0..63`). |
| `source_tile` | `u16 LE` | Map tile index replaced during playback. |
| `ping_pong` | `u8` | `0` = forward loop, `1` = ping-pong loop. |
| `frame_count` | `u16 LE` | Number of frames (`0..64`). |
| `frames[frame_count]` | repeated | `4` bytes each: `u16 LE tile_index`, `u16 LE duration_frames` (`>= 1`). |

Each **Charset Pixel-Cycle** record:

| Field | Type | Description |
| :--- | :--- | :--- |
| `name_len` + `name` | `u8` + `char[]` | Printable ASCII name (`0..32` bytes). |
| `bank_index` | `u8` | *(Present iff `version >= 2`)* Target Charset/Tileset bank index (`0..63`). |
| `char_index` | `u16 LE` | Character glyph index (`0 .. num_chars - 1`). |
| `direction` | `u8` | `0` = Up, `1` = Down, `2` = Left, `3` = Right. |
| `interval_frames` | `u16 LE` | Video frames per shift step (`>= 1`). |
| `multicolor` | `u8` | `0` = 1-bit horizontal shift, `1` = 2-bit multicolor pair shift. |

---

### `HWP0` — Target Hardware Profile

Fixed `2`-byte payload storing the active [Hardware Profile](hardware_and_keymaps.md):

| Offset | Type | Field | Description |
| :--- | :--- | :--- | :--- |
| `0` | `u8` | `version` | Must be `1`. |
| `1` | `u8` | `platform` | `0` = C64 (VIC-II), `1` = Atari 8-bit (ANTIC/GTIA), `2` = C16/Plus4 (TED), `3` = C128 80-Col (VDC), `4` = ZX Spectrum. |

---

### `KMAP` — Text Mode Key Map

Stores the active [Text Mode Key Map](hardware_and_keymaps.md#part-3-text-mode-key-maps-kmp):

| Field | Type | Description |
| :--- | :--- | :--- |
| `version` | `u8` | Must be `1`. |
| `preset` | `u8` | `0` = C64 Upper Screen, `1` = C64 Lower Screen, `2` = PETSCII Unshifted, `3` = PETSCII Shifted, `4` = Atari 8-bit Internal, `5` = ASCII 1:1 Identity, `6` = User Custom Table. |
| `name_len` | `u8` | Custom table name length (`0..32`). |
| `custom_name` | `char[name_len]` | Printable ASCII name. |
| `custom_table` | `u8[128]` | *(Present iff `preset == 6`)* 128-byte lookup table mapping ASCII `0x00..0x7F` to screen/tile codes. |

---

### `BNKS` — Shared Charset / Tileset Banks

Stores up to `128` shared Charset/Tileset banks across all 5 VIC-II modes (`Hi-Res`, `Multicolor`, `ECM`, `Bitmap Hi-Res`, and `Bitmap Multicolor`). **Bank `0`** always lives in the primary v6 body (along with its `CHCL`/`CHMT`/`TLTG`/`TLNM` chunks). `"BNKS"` carries all bank names (`0..bank_count - 1`) and full asset payloads for **Banks `1..bank_count - 1`** (max payload `128 MiB`):

| Field | Type | Description |
| :--- | :--- | :--- |
| `version` | `u8` | `2` (current writer; `StateImport` also reads legacy `version == 1` Character-mode banks that inherit Bank `0`'s video mode, color mode, and tile properties). |
| `bank_count` | `u8` | Total banks in project (`1..128`). |
| `names[bank_count]` | repeated | Bank `0..bank_count - 1` names: `u16 LE utf8_len` + `utf8_len` UTF-8 bytes (clamped to `64` chars). |
| `banks[bank_count - 1]` | repeated | Asset records for Banks `1..bank_count - 1` (layout below). |

Each **Bank `1..N-1`** record contains:

| Field | Type | Description |
| :--- | :--- | :--- |
| `bank_mode` | `u8` | *(v2 only)* Bank video mode (`0` = Hi-Res, `1` = Multicolor, `2` = ECM, `3` = Bitmap Hi-Res, `4` = Bitmap Multicolor). |
| `bank_color_mode` | `u8` | *(v2 only)* Bank foreground color mode (`0` = Global, `1` = Per Tile, `2` = Per Map Cell, `3` = Per Char Def). |
| `tile_width` | `u8` | *(v2 only)* Bank tile width in characters (`1..32`). |
| `tile_height` | `u8` | *(v2 only)* Bank tile height in characters (`1..32`). |
| `char_interleaved` | `u8` | *(v2 only)* Formulaic interleave or 2D Sheet row stride (`1..255`; `1` for Arbitrary). |
| `tile_layout_mode` | `u8` | *(v2 only)* `0` = Formulaic, `1` = Arbitrary, `2` = Formulaic 2D Sheet (Text/ECM only). |
| `char_count` | `u16 LE` | Characters in bank (`1..256` in Text/ECM, `1..4,096` in Bitmap). |
| `charset` | `u8[char_count * 8]` | Raw `8×8` glyph bitmaps. |
| `num_tiles` | `u16 LE` | Tile count for this bank (`1..1,024` in Text/ECM, `1..4,096` in Bitmap; must match exact formula count in Formulaic modes). |
| `colors_count` | `u16 LE` | Tile color entries (`num_tiles` in Arbitrary mode, or `max(256, num_tiles)` in Formulaic mode). |
| `tile_colors` | `u8[colors_count]` | Per-tile `$D800` foreground color (`& 0x0F`). |
| `tile_screen_colors` | `u8[colors_count]` | *(Present iff `bank_mode` is Bitmap)* Per-tile packed `(VmxHi << 4) | VmxLo` Screen RAM colors. |
| `tile_table` | *(Arbitrary mode only)* | `u8 tile_table_cell_width` (`1` or `2`; must be `2` when `char_count > 256`), followed by `num_tiles * tile_width * tile_height` glyph indices (`u8` or `u16 LE`). |
| `meta_flags` | `u8` | Bit `0` (`0x01`): per-char colors (`CHCL`). Bit `1` (`0x02`): char materials (`CHMT`). Bit `2` (`0x04`): tile tags (`TLTG`). Bit `3` (`0x08`): tile names (`TLNM`). Bit `4` (`0x10`, Bitmap banks only): per-char Screen RAM colors (`char_screen_colors`). |
| `optional_meta` | variable | Serialized in wire order **`0x01`, `0x10`, `0x02`, `0x04`, `0x08`**. Each present section starts with `u16 LE count`, followed by `u8[count]` bytes (or `count` length-prefixed `u16 LE + ASCII` strings for `0x08` tile names). |

---

### `MBNK` — Per-Map Default Bank Indices

Stores the default Charset/Tileset bank index for each map:

| Field | Type | Description |
| :--- | :--- | :--- |
| `version` | `u8` | Must be `1`. |
| `map_count` | `u16 LE` | Number of maps (`num_maps`). |
| `bank_indices` | `u8[map_count]` | Default bank index (`0 .. bank_count - 1`) per map. |

---

### `RBNK` — Per-Room Bank Overrides

Stores sparse per-room Charset/Tileset bank overrides for Room Grid maps (`Room -> Map -> Bank 0` precedence):

| Field | Type | Description |
| :--- | :--- | :--- |
| `version` | `u8` | Must be `1`. |
| `record_count` | `u32 LE` | Number of room bank override records. |
| `records[record_count]` | repeated | `5` bytes each: `u16 LE map_index`, `u16 LE room_index`, `u8 bank_index` (`0 .. bank_count - 1`). |

---

### `MSCR` — Sparse Per-Map Bitmap Screen RAM Colors

Stores per-map Bitmap Screen RAM color planes (`(VmxHi << 4) | VmxLo`) for multi-bank projects that contain at least one Bitmap bank (`(v6_flags & 0x04) != 0`, max payload `64 MiB + 4 KiB`). Non-Bitmap maps take zero bytes:

| Field | Type | Description |
| :--- | :--- | :--- |
| `version` | `u8` | Must be `1`. |
| `entry_count` | `u16 LE` | Number of Bitmap map entries (`0 .. num_maps`). |
| `entries[entry_count]` | repeated | Strictly increasing `map_index` records: `u16 LE map_index`, followed by `u8[width(map_index) * height(map_index)]` packed Screen RAM color bytes. |

---

## Minimal Python Writer Example (v6)

This standalone script writes a valid `.vchar64proj` v6 file (`256` Hi-Res chars, `1×1` tiles, one `40×25` map, and a custom `"MNAM"` chunk):

```python
import struct


def write_vchar64_v6(
    path: str,
    charset_2048: bytes,
    tile_map: bytes,
    map_width: int = 40,
    map_height: int = 25,
    map_name: str = "Level 1",
) -> None:
    assert len(charset_2048) == 256 * 8
    assert len(tile_map) == map_width * map_height

    # 32-byte VChar64Header
    header = struct.pack(
        "<5sB4BBHBBBBHHHHHBBBBB",
        b"VChar",        # id
        6,               # version = 6
        0, 1, 2, 11,     # colors: BG0=black, MC1=white, MC2=red, FG=dark grey
        0,               # vic_res = 0 (Hi-Res)
        256,             # num_chars
        1, 1, 1,         # tile_width, tile_height, char_interleaved
        0,               # color_mode = 0 (Global)
        map_width,       # map_width
        map_height,      # map_height
        0x3800,          # address_charset
        0x4000,          # address_map
        0x4400,          # address_attribs
        0x07,            # export_features (CHARSET | MAP | COLORS)
        0,               # export_format = 0 (RAW)
        0,               # keyboard_mapping = 0 (C64)
        6,               # bg_color_3 (blue)
        1,               # num_maps = 1
    )

    # 16-byte VChar64V5ExtHeader (v6_flags = 0x01 -> trailing metadata chunks)
    ext_header = struct.pack(
        "<BBHHHB BBHB2s",
        0,               # tile_layout_mode = 0 (Formulaic)
        1,               # map_cell_width = 1 (u8)
        256,             # num_tiles = 256 / (1 * 1)
        256,             # colors_count
        0x4800,          # address_tiles
        0,               # map_export_width = 0 (Auto)
        1,               # tile_table_cell_width = 1
        0,               # has_screen_colors = 0
        0x4C00,          # address_screen_colors
        0x01,            # v6_flags = kV6FlagHasMetadataChunks
        b"\x00\x00",     # reserved
    )

    tile_colors = bytes([11] * 256)
    color_map = bytes([11] * (map_width * map_height))

    # Optional trailing "MNAM" chunk
    name_utf8 = map_name.encode("utf-8")
    mnam_payload = struct.pack("<HH", 1, len(name_utf8)) + name_utf8
    mnam_chunk = b"MNAM" + struct.pack("<I", len(mnam_payload)) + mnam_payload

    with open(path, "wb") as f:
        f.write(header)
        f.write(ext_header)
        f.write(charset_2048)
        f.write(tile_colors)
        f.write(tile_map)
        f.write(color_map)
        f.write(mnam_chunk)
```

!!! tip "Check generated files with `vchar64-cli`"
    Run `vchar64-cli info your_project.vchar64proj --json` to check headers, planes, and chunks against VChar64's production importer.
