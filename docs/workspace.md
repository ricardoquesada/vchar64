---
icon: material/view-dashboard-outline
description: Overview of VChar64 docks, VIC-II display modes, multi-tile stamps, shape tools, multi-map workflows, and Room Grid rooms.
---

# Workspace, Modes & Map Editing

VChar64 organizes graphics editing around five dockable panels and a central multi-tab **Map Workspace**.

![VChar64 Main Workspace](assets/screenshot_workspace.png)

/// caption
Default Map Editing layout with Tile Inspector, Map canvas, Colors dock, Tileset, and Charset ([`examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj)).
///

---

## Dockable Panels and Layouts

- **Tile Inspector** (`BigCharWidget`): Magnified pixel editor for the active tile. Includes Pixel Paint, Pixel Flood Fill, `1×1`/`2×2` Brush, H/V Mirror, Flip, Rotate, Shift, Invert, Swap Pens, and Tile Compose mode.
- **Map Workspace** (`MapWidget`): Multi-document tabs, multi-map tabs, primary Map toolbar, **Contextual Tool Options bar** (for Paint/Rect/Fill, Terrain, and Entity tools), and an interactive corner **Minimap**.
- **Colors Dock**: VIC-II pens (`Background $D021`, `Foreground $D800`, `MC1 $D022`, `MC2 $D023`, `BG3 $D024`), 16-color palette (index or Luminance order), 5 video modes, and 4 foreground color modes.
- **Tileset Dock**: Grid of project tiles (`1×1` up to `32×32` chars), tile index selector, **Tile Name** (up to 32 ASCII chars), and **Tile Tag** (`0–255`).
- **Charset Dock**: Raw `8×8` character bank (`256` chars in Text/ECM, up to `4,096` in Bitmap), color-swatched **Material** dropdown (`0–15`), and `...` button for Material Definitions.

Switch workspace layouts via `View -> Layouts` (`Map Editing`, `Tile Design`, `Charset Design`, or custom saved layouts).

---

## Charset Editing (VChar64's Core Workflow)

VChar64 began as a dedicated Commodore 64 charset editor. You can still work directly on `8×8` characters and multi-character fonts without using maps, terrains, or entities.

Select **`View -> Layouts -> Charset Design`** to expand the **Charset** and **Tileset** docks across the bottom while keeping **Tile Inspector** large on the left:

- **Pixel Editing in Tile Inspector**: Left-click to paint the active VIC-II pen, or right-click to paint Background (`$D021`). Toggle **Pixel Flood Fill**, **`1×1`/`2×2` Brush**, or **H/V Symmetry** from the Tile Inspector toolbar.
- **Fast Glyph Transforms (`Tile` menu)**: Flip horizontally or vertically, rotate 90 degrees, shift pixels with wraparound (for scrolling charsets), invert bits, or swap pen colors (`Tile -> Swap Pens...`).
- **Tile Compose Mode**: For `2×2` or larger demoscene fonts, build glyphs from shared `8×8` characters in the **Charset** dock. Duplicate corners and borders then reuse one character slot.
- **Direct Binary Round-Trip**: Open or export raw `2 KiB` charsets (`.raw`, `.64c`, `.prg`, or Atari `.fnt`) directly when you only need character data.

![Multicolor 2x2 Font in Charset Design Layout](assets/screenshot_charset_editing.png)

/// caption
Charset Design layout editing a classic C64 multicolor `2×2` font in [`examples/font_doppel_2x2.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_doppel_2x2.vchar64proj).
///

For `1×1` (`8×8`) single-character work, every tile corresponds directly to one glyph in the **Charset** dock. In Extended Color Mode (`ECM`), VChar64 shows all four background banks (`$D021..$D024`) simultaneously in the Charset dock:

![1x1 Extended Color Mode Charset Editing](assets/screenshot_charset_1x1_ecm.png)

/// caption
Classic `1×1` (`8×8`) Extended Color Mode (`ECM`) charset editing in [`examples/game_hero_caverns_charset_ecm_multimap_room_grid.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_hero_caverns_charset_ecm_multimap_room_grid.vchar64proj), showing glyph `#42` in Tile Inspector and all four ECM background banks in the Charset dock.
///

---

## VIC-II Video and Foreground Color Modes

### Video Modes and Use Cases

| Mode | Active Chars | Colors per `8×8` Cell | Best Use Cases |
| :--- | :--- | :--- | :--- |
| **Hi-Res** | `256` | `2` (`$D021` bg + fg) | High-detail text, roguelikes, adventure UI, puzzle games, crisp monochrome art. |
| **Multicolor** | `256` | `4` when `$D800` bit 3 is `1` | Action games, platformers, shmups (`$D021`, `$D022`, `$D023`, `$D800 & 7`). Cells with color `0–7` automatically render as Hi-Res. |
| **Extended Color (ECM)** | `64` | `2` (`$D021..$D024` + fg) | Multi-background menus, strategy boards, and games that need 4 distinct background colors with a compact 64-glyph font. |
| **Bitmap Hi-Res** | up to `4,096` | `2` unique per cell | High-resolution title screens and map illustrations (`320×200`). |
| **Bitmap Multicolor** | up to `4,096` | `4` unique per cell | Colorful title screens, loading pictures, and Koala `.koa` art (`160×200`). |

### Foreground Color Modes

- **Global**: One foreground color applies to the whole screen.
- **One Per Tile**: Each tile stores one `$D800` foreground color (`0–15`). Use this for tile-based games where every instance of a tile shares one color.
- **One Per Char**: Each map cell stores an independent `$D800` color byte (plus Screen RAM colors in Bitmap modes). Use this for freehand color variation or Koala/PETSCII screens.
- **Per Char (Charset)**: CharPad-style per-character color (`0–15`). Every tile and map cell that references a glyph inherits that glyph's color automatically.

---

## Map Editing Tools

Every map tool has a single-key shortcut when Text Mode is inactive:

| Key | Tool | How to Use |
| :--- | :--- | :--- |
| ++v++ | **Select** | Click to move cursor. Drag or ++shift++ + click for rectangular selections. Copy, paste, flip, scroll, or crop (`Map` menu). |
| ++b++ | **Paint** | Click or drag to paint the active tile or multi-tile stamp. Hold ++shift++ and click to draw a straight Bresenham line. |
| ++r++ | **Rectangle** | Drag to draw a filled rectangle. Hold ++shift++ for a hollow outline. |
| ++g++ | **Flood Fill** | Fill contiguous matching cells with the active tile, multi-tile stamp, or Random Stamp. |
| ++a++ | **Terrain Brush** | Paint connected 4-bit Edge or Corner autotiles. Right-click deletes to `Erase Tile`. See [Terrains & Autotiling](terrains.md). |
| ++n++ | **Entities & Zones** | Click to place an 8-bit Entity. ++shift++ + drag to draw a Trigger Zone. Right-click to delete. See [Entities & Trigger Zones](entities.md). |
| ++t++ | **Text Mode** | Type onto the map using the active [Key Map](hardware_and_keymaps.md). Double-click selects a word. Press ++esc++ to return to Select Mode. |

### Multi-Tile Stamps and Stamp Memory

Use stamps to reuse multi-tile structures (trees, houses, pillars, arches) or add organic surface variety:

- **Capture from the Map**: In **Paint**, **Rectangle**, or **Fill** mode, **Right-click + Drag** across the map to capture tiles and colors as your brush.
- **Capture from the Tileset**: Drag across multiple tiles in the **Tileset** dock.
- **Random Stamp Mode**: Toggle **Random** in the contextual Paint bar to scatter random tiles from your captured stamp. Use this for grass tufts, starfields, or dungeon floor rubble.
- **Stamp Memory Slots (`1–9`)**: Press ++ctrl+alt+1++ through ++ctrl+alt+9++ to store the current stamp. Press ++1++ through ++9++ to recall it.

---

## Multi-Map Levels, Per-Map Palettes, and Room Grid

One `.vchar64proj` v6 file holds up to **255 maps** with independent dimensions. For example, one project can hold a `40×25` title screen, a `160×25` scrolling stage, and a `40×50` boss chamber.

- Add, duplicate, rename, delete, or drag-reorder maps from the **Map** menu or by right-clicking map tabs.
- Open `Map -> Map Properties...` to configure:
    - **Per-Map Color Overrides**: Override `$D021..$D024` and global foreground color (or Bitmap Screen Hi/Lo/Color RAM registers) per map. For example, reuse one tileset as a green forest on Map 1 and a dark lava cave on Map 2.
    - **Room Grid & Per-Room Color Overrides**: Show a cyan dashed room grid (for example `40×25` or `16×12` tiles) with optional `R0`, `R1`, `R2` badges. VChar64 also imports CharPad Pro CTM v9 Flexi-Grid settings automatically. Assign custom VIC-II palettes to individual rooms (`R0`, `R1`, ...) across all 5 VIC-II modes (`Room -> Map -> Base` precedence). Room-Sliced Map Export emits a `<label>_room_colors` table automatically when overrides are active.
- Use the **Room Palette** bar in the **Colors** dock, the **`Map -> Room`** submenu, or canvas room badges to navigate and live-edit rooms.
    - **Click** any `R{N}` badge on the map (or pick a room in the **Colors** dock **Room Palette** selector) to select that room. The **Colors**, **Tile Inspector**, **Tileset**, and **Charset** docks immediately switch to that room's live VIC-II palette.
    - While a room is active, click any swatch in the **Colors** dock palette to edit that room's VIC-II colors live. Editing an inherited room creates a custom override automatically with full ++ctrl+z++ undo/redo. Switch back to **Map Default** to edit the shared base palette.
    - **Double-click** any `R{N}` badge to open **Map Properties** pre-focused on that room.
    - Use **`Map -> Room`** (or the **Colors** dock **Copy / Paste / Reset** buttons) to toggle the Room Grid or room indices. You can also run **Select Current Room**, **Go to Room...**, **Previous / Next Room**, and **Copy / Paste / Reset Room Colors**.
    - Hover anywhere on a Room Grid map to see `Room: R{N}` (and `(Custom)` when overridden) in the status bar.

![Multi-Map Levels with Shared Charset Banks](assets/screenshot_multimap.png)

/// caption
Multi-map editing in [`examples/game_maniac_mansion_multi_charset_multimap.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_maniac_mansion_multi_charset_multimap.vchar64proj) showing named room tabs (`Front of Mansion`, `Main Foyer`, `Living Room`, `Library`, `Kitchen`, …) with independent map dimensions (`160×17`, `80×17`, `40×17`, …) and 52 shared Charset Banks.
///

![Room Grid with Per-Room Palettes and Charset Banks](assets/screenshot_room_grid.png)

/// caption
Room Grid (`5×4` rooms, `40×11` tiles per room) in [`examples/game_bruce_lee_world_multi_charset_1x2_room_grid.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_bruce_lee_world_multi_charset_1x2_room_grid.vchar64proj) with room `R11 · B1` selected. Shows per-room VIC-II colors in the **Room Palette** bar and `Bank 1: Fortress Interior` in **Tileset** and **Charset**.
///

---

## Shared Charset / Tileset Banks (All 5 VIC-II Modes)

A single `.vchar64proj` v6 project can hold up to **128 independent Charset/Tileset Banks** (`Bank 0` through `Bank 127`) across all 5 VIC-II modes (**Hi-Res**, **Multicolor**, **Extended Color**, **Bitmap Hi-Res**, and **Bitmap Multicolor**). Each bank owns its own name, video mode, foreground color mode, tile geometry (`1×1..32×32`, Formulaic or Arbitrary), charset or bitmap glyphs (`256`/`64` chars in Text/ECM, up to `4,096` cells in Bitmap), tile colors/tags/names, per-character colors (`CHCL`), and character materials (`CHMT`). One project can mix Text and Bitmap banks (for example, a Bitmap Multicolor title screen map alongside Text Multicolor level maps).

Banks resolve with the same 3-tier cascade as per-room palettes: **`Room override -> Map bank -> Bank 0`**. Within a Room Grid map, room bank overrides filter to banks compatible with that map's default bank (matching video mode, foreground color mode, and tile size).

- **Zero clutter for single-bank projects**: The dock Bank bar stays hidden while a project has only `Bank 0`. Create or manage banks anytime via **`Tile -> Charset Banks`** (`Manage Charset Banks...`, `Duplicate Current Bank`, `New Blank Bank`, `Import Charset as Bank...`), **`Map -> Room -> Charset Bank`**, or **`Map -> Map Properties...`**.
- **Direct-Assign Dock Bar**: Once a project has `> 1` bank, a compact **Bank** bar (`Bank (R14): [combo] [+] [...]`) appears in both the **Charset** and **Tileset** docks. Pick a bank to assign it directly to the active Room (or active Map when Room Grid is off or you choose **Map Default**). Every assignment supports ++ctrl+z++ undo/redo.
- **Auto-Follow & Hover Preview**: Clicking a room badge, navigating rooms, or clicking/painting inside another room automatically switches the active room, palette, and charset/tileset bank. Hovering a brush over a different room previews the ghost tile using that room's bank and palette.
- **Room Badges**: Overridden rooms show `R{N} · B{K}` (for example, `R134 · B5`) on the canvas, and hovering shows the full bank name in the status bar (`Room: R134 · Bank 5 (Deep Sanctum)`).
- **Bank Manager (`Tile -> Charset Banks -> Manage Charset Banks...`)**: Inspect or edit any bank without changing map or room assignments (decoupled from the active map's mode). Each row displays the bank's mode, color mode, tile size, glyph/tile counts, and reference count. Choose any of the 5 VIC-II modes when creating a **New Blank** bank, duplicate banks, import `.raw`/`.bin`/`.chr`/`.64c`/`.prg` charsets as new banks, rename, reorder (remapping map, room, terrain, and animation references), or delete banks with undo.
- **Example Project**: Open [`examples/game_antiriad_underground_multi_charset_4x4_room_grid.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_antiriad_underground_multi_charset_4x4_room_grid.vchar64proj) to explore a 50-room, 7-bank, 10-palette C64 connected world in native Character Multicolor mode.

---

## Asset Search and Optimization

- **Select Same Tile** (++s++): Highlights every cell on the active map that matches the selected tile.
- **Find Current Tile in Map** / **Find Current Char in Tileset & Map** (`Map` menu): Highlights every cell using that tile or glyph before you delete it.
- **Optimize / Compress** (`Tools -> Optimize / Compress...`): Deletes duplicate or unused tiles and characters, and keeps index `0` fixed when requested. It preserves animation frames while remapping animations and terrains, and previews exact byte savings before applying. In multi-bank projects, optimization defaults to the **Active Bank**. Check **Optimize all charset banks independently** to optimize every bank without merging tiles or characters across banks.
