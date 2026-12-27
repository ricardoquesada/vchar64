---
icon: material/file-import-outline
description: Rip charsets, tile tables, and 40x25 bitmaps from VICE snapshots (.vsf), convert PNG/BMP/JPEG photos to C64 graphics or PETSCII, import CharPad (.ctm), Koala (.koa), and TrueType fonts.
---

# Import, VICE Ripper & Fonts

VChar64 opens and imports classic Commodore 64 formats, modern bitmap images, and scalable desktop fonts. Drag and drop any supported file directly onto the main window.

---

## Supported Formats and Use Cases

| Format | Extensions | How to Open | Best Use Cases |
| :--- | :--- | :--- | :--- |
| **VChar64 Project** | `.vchar64proj` | `File -> Open` or Drag & Drop | Full lossless project storage (`v1–v6`) with all metadata chunks ([Format Reference](file_format.md)). |
| **CharPad / CharPad Pro** | `.ctm` (`v4–v9`) | `File -> Open` or Drag & Drop | Migrating existing CharPad projects while preserving Arbitrary tiles, materials (`CHARMATRS`), tags (`TILETAGS`), and names (`TILENAMES`). |
| **VICE Snapshot Studio** | `.vsf` (`C64` / `C128`) | `File -> Import VICE Snapshot...` or Drag & Drop | Auto-detecting and ripping or merging charsets, `1×1`–`16×16` tilesets, RAM colors, materials, cropped world maps, and 8 KiB bitmaps across C64 and C128 RAM banks. |
| **Modern Images & PETSCII** | `.png`, `.bmp`, `.jpg`, `.gif` | `File -> Import Image (PNG/BMP/JPG)...` | Converting hand-drawn pixel art, concept paintings, or photos into C64 Text, Bitmap, or PETSCII screens. |
| **Koala Painter** | `.koa`, `.kla` | `File -> Import Koala Image...` or Drag & Drop | Editing or repurposing `10,002` / `10,003`-byte C64 multicolor bitmaps. |
| **TrueType / OpenType Font** | `.ttf`, `.otf` | `File -> Import TTF Font...` or Drag & Drop | Creates proportional C64 fonts (`8×8` to `256×256 px`) with pixel-aligned or 8-pixel-aligned kerning tables. |
| **Raw / PRG / Atari Font** | `.raw`, `.bin`, `.prg`, `.64c`, `.fnt` | `File -> Open` or `File -> Import Binary...` | Loading standalone charsets, Atari `.fnt` fonts, or assembling a project from separate charset, map, and color binaries. |

---

## The VICE Snapshot Studio (`.vsf`) { #the-vice-snapshot-importer-vsf }

Save a snapshot in VICE (`Snapshot -> Save snapshot image...`) and drop the `.vsf` file onto VChar64 to inspect all 64 KiB of C64 RAM or all C128 RAM banks inside a streamlined two-pane workbench.

### Open a Snapshot, Switch C128 Banks, and Manage Recipes

1. Drop a `.vsf` file onto VChar64 or select **`File -> Import VICE Snapshot...`**.
2. VChar64 parses `C64MEM` or `C128MEM` (both 128 KiB 2-bank and 256 KiB 4-bank snapshots), `$D800` Color RAM, and VIC-II display registers (`$D011`–`$D024`). Clicking **Open .vsf...** starts in the last snapshot folder, while opening **`File -> Import VICE Snapshot...`** starts cleanly empty until you choose or drop a file.
3. For Commodore 128 snapshots, use the **RAM Bank** selector (`Bank 0`–`Bank 3`) in the top header bar to switch banks. Empty banks show an `(empty)` label.
4. Read the compact **Hardware Pill** in the top header bar to see the machine and bank (`C64`, `C128 B0–B3`), decoded video mode, and active `CS`/`BM`/`SR` addresses (hover for VIC Bank and raw `$D011`/`$D016`/`$D018`/`$D021`–`$D024` register values).
5. Open the **`Recipes`** menu in the top-right corner to load, save, or delete local presets, import or export `.vchar64vice.json` recipe files, or click **Reset to Live VIC-II** to restore detected hardware values. Each recipe stores RAM bank, addresses, video mode, palette overrides, tile table settings, and map crop region. Try the bundled *Rambo* starter recipe at [`examples/rambo_gameplay.vchar64vice.json`](https://github.com/ricardoquesada/vchar64/blob/main/examples/rambo_gameplay.vchar64vice.json).

![VICE Snapshot Studio — Charset Stage](assets/screenshot_vice_ripper.png)

/// caption
Guided Stage Workbench (`ImportVICEDialog`) on the **Charset** stage showing the single-row top header, unified viewport toolbar, side-by-side Charset and Live Screen canvases, right-hand Context Inspector, and compact Destination Footer ([`examples/demo_vice_rip_sprites_entities.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_vice_rip_sprites_entities.vchar64proj)).
///

### Detected Scenes, Context Inspector, and 64 KiB RAM Map

The workbench uses a two-pane layout (`1280×860` default) with a large preview stage on the left and a scrollable **Context Inspector** on the right. A non-blocking background analyzer scans the active 64 KiB bank as soon as you open a snapshot:

- **Detected Scenes (Pinned Top Strip)**: Lists the live VIC-II screen alongside synthesized one-click scene bundles that cross-link coherent charsets, 6502 palette/mode clusters, tilesets, maps, and duplicate-half crops (for example, *Rambo*'s hidden `$D000` Multicolor + `$EF00` `8×8` + `$E000` `16×119` gameplay level, *SEUCK*'s `$1A00` `128× 5×5` block table + `$B749` per-tile colors + `$0900` `8×544` Flip-Y map, or *Boulder Dash*'s native `2×2` `16`-column 2D-Sheet tileset). Click **Undo** next to **Detected Scenes** to revert any one-click auto-apply.
- **Stage-Scoped Candidates & Parameters**: Below **Detected Scenes**, the Context Inspector displays auto-detected thumbnails and manual RAM controls strictly for the active stage (**Charset**, **Tileset**, **Map**, or **Bitmap**), keeping secondary options tucked inside collapsible drawers.
- **Collapsible 64 KiB Visual Memory Map (`RAM Map`)**: Click **RAM Map** in the top header bar to reveal the 256-page visual memory map (`$0000`–`$FFFF`) with color-coded bands for **Charset**, **Screen RAM**, **Tile Table**, **Map Data**, **Bitmap**, **Sprites**, and **6502 Code**, plus draggable pointer pins (`CS`, `SR`, `TL`, `MP`).
    - Click any classified region (`Charset`, `Screen RAM`, `Tile Table`, `Map Data`, or `Bitmap`) to jump its matching pointer and switch directly to that stage.
    - Click an unclassified region to move the active stage's focused address pointer.
    - Drag any pin (`CS`, `SR`, `TL`, `MP`) across the bar to scrub through RAM live.

### Free-Camera Navigation Across All Canvases

Every stage shares a single unified viewport toolbar above the canvas and VChar64's free-camera viewport engine:

- **Pan**: Scroll with the mouse wheel, use two-finger trackpad pan, or middle-drag across the canvas.
- **Zoom**: Pinch on a trackpad, hold `Ctrl`/`Cmd` while scrolling the mouse wheel, or click **Fit**, **100%**, and **200%**.
- **RAM Scrub (`Alt`+Wheel)**: Hold `Alt`/`Option` and scroll the mouse wheel over a canvas to step the active RAM address. You can also drag the 64 KiB sliders, use `<`/`>` step buttons, or drag pins on the **RAM Map**.
- **Grid and CRT Previews**: Toggle **Grid** to inspect cell or tile boundaries, and toggle **CRT** for PAL chroma-bleed and scanline rendering.

### Four Guided Stages (`Charset | Tileset | Map | Bitmap`)

Switch stages at any time with the segmented stage bar in the top header:

- **Stage 1 — `Charset`**: Inspect `16×16` Charset and `40×25` Screen RAM canvases side by side.
    - **Auto-Detected Charsets & 6502 Palettes**: Lists detected 2 KiB full charsets and 1 KiB half-charsets (`[128c]`) with `32×32` mini-thumbnails, Hi-Res/Multicolor hints, and 6502 code references while filtering out zero-page memory and 64-byte hardware sprite banks. When 6502 code writes hidden `$D021`–`$D024` or `$D018` register clusters (such as gameplay palettes hidden behind a title screen), click any palette card to apply those colors immediately.
    - **Inspect and Cross-Link**: Hover over either canvas to read exact `Char #` and `$xxxx` RAM addresses. Click any cell in Screen RAM to highlight its character glyph in the Charset canvas.
    - **Video Mode and Palette Overrides**: Switch **Mode** (`Hi-Res`, `Multicolor`, `Extended Color (ECM)`) and **FG Color** (`One Per Char ($D800)`, `One Per Tile (Guessed)`, `Global`, or `Per Char (Charset RAM)`). Only the palette swatches used by the active mode appear (`BG`/`FG` in Hi-Res, plus `MC1`/`MC2` in Multicolor or `BG3` in ECM). Click any swatch to override preview colors, and click **Reset Colors** to restore snapshot defaults.
    - **Advanced RAM Options**: Expand **Advanced RAM Options** to jump between 16 KiB **VIC Banks** (`B0`–`B3`), adjust fine **Charset/Screen Step** increments, enable **Allow unaligned addresses**, or read **Color RAM @** from main RAM instead of `$D800`.
- **Stage 2 — `Tileset`**: Auto-detect or manually configure `1×1..16×16` tilesets and optional RAM attribute tables.
    - **Auto-Detected Tilesets & `Scan Tilesets`**: Automatically detects structural *SEUCK* `5×5` block tables (`$1A00`, `128` tiles with `$B749` per-tile colors), native Formulaic layouts (**Linear**, **Interleaved**, and **2D Charset Sheet** such as *Boulder Dash*'s `16`-col `2×2` grid) on both live screens and dormant charsets, arbitrary live-screen block tilesets (`2×2..4×4` across HUD offsets), and dormant RAM tile tables (`2×2..8×8`, Interleaved Row-Major, Flip-Y, Col-Major, or Planar) using visual pixel-seam continuity. Click **Scan Tilesets** to re-scan RAM against the currently selected charset.
    - **Side-by-Side `Split Map` Preview**: Toggle **Split Map** in the viewport toolbar to inspect the tileset grid and reconstructed level map side by side while adjusting tile geometry.
    - **Manual Formulaic / Tile Table & `Colors & Materials RAM`**: Switch between **1x1**, **Formulaic** (with **Pattern**: `Linear`, `Interleaved`, or `2D Sheet`, `W:1..16`, `H:1..16`, and **Stride / Cols**), and **Tile Table** (with **Address** `$0000–$FFFF`, `W:1..16`, `H:1..16`, count `N:1..1024`, and **Layout**: `Interleaved (Row-Major)`, `Interleaved (Flip-Y)`, `Interleaved (Col-Major)`, or `Planar (CharPad)`). Expand **Colors & Materials RAM** to read **Tile/Char Colors @** or **Materials @** (256 4-bit character materials, with optional **High Nibble (bits 4-7)**).

![VICE Snapshot Studio — Tileset Stage and Split Map Preview](assets/screenshot_vice_ripper_tileset.png)

/// caption
**Tileset** stage on `tests/boulder_dash-cave1.vsf` with **Grid** and **Split Map** enabled, showing the auto-detected `Formulaic 2x2 · 16-col Sheet` (`64` tiles) on the left and the reconstructed `20×12` cave map on the right alongside **Detected Scenes** and **Detected Tilesets**.
///

- **Stage 3 — `Map`**: Discover, orient, inspect, and crop scrolling or multi-room level maps anywhere in 64 KiB RAM.
    - **Detected Maps & Screen-Anchored `Scan Maps`**: Lists candidate maps with thumbnails, inferred layouts (`Row-Major`, `Flip-Y`, or `Column-Major`), `16-bit` cell badges, and duplicate-half detection. Click **Scan Maps** to run Screen-Anchored discovery using the active **Charset**, **Tileset** (`1×1`, **Formulaic**, or **Tile Table**), and live `40×25` **Screen RAM**: VChar64 decodes the visible screen across sub-tile scroll phases and clipped border tiles, expands verified RAM matches across map boundaries, and automatically recovers the map start address, width, height, layout (`Row-Major`, `Flip-Y`, or `Column-Major`), and cell width (`8-bit` or `16-bit LE`). Verified hits appear pinned at the top of **Detected Maps** with **`Live Match %`** badges ahead of deduplicated statistical fallback candidates.
        - **Two-Tier Confidence & Animated Scenes**: Screen-Anchored matching accepts maps through a two-tier confidence gate—a **high-confidence tier** (`>= 65%` matched screen tiles) for standard or HUD/sprite-occluded screens, and a **partial / animated-scene tier** (`>= 50%` matched screen tiles across `>= 3` distinct visual tile classes) backed by a gapped-anchor fallback that rescues snapshots where animated tiles or moving character-based actors break every contiguous run of tiles.
        - **Contiguous Uncompressed Tile-ID Grid Scope**: Screen-Anchored discovery targets contiguous uncompressed `8-bit` or `16-bit LE` tile-ID grids in RAM (for example, *Rambo*'s `$E000` `16×238` Flip-Y map or *SEUCK*'s `$0900` `8×544` Flip-Y map). Games whose off-screen world map is RLE/LZ-compressed, procedural, split across non-contiguous planes, metatile-indirected, or stored as remapped game object IDs (such as *Boulder Dash*'s cave array) have no contiguous raw tile-ID grid in RAM; on those snapshots, **Scan Maps** cleanly reports no live matches and falls back to **Live Screen** mode or the statistical RAM scan.
    - **Live Screen vs. Custom RAM Map**: Keep **Live Screen** for standard `40×25` screens (automatically reconstructed into tile indices in **Formulaic** mode), or select **Custom RAM Map** to reveal the `$0000–$FFFF` address scrubber (`<`/`>`, slider, and `Step:`), width (`W:1..1024`, with `1/2 W` and `2x W` buttons), height (`H:1..1024` and **Auto H**), **Layout**, and **16-bit LE indices**.
    - **Non-Destructive Map Crop**: Toggle **Crop** in the viewport toolbar and drag across the map canvas to draw a rectangular sub-region crop; right-click or click **Clear Crop** to remove it. When discovery detects a duplicated backup half (such as *Rambo*'s `$E000` `16×238` map), click the one-click **Crop Unique** chip in the inspector or the banner above the canvas to isolate the unique `16×119` half without altering the live preview.
    - **Map-to-Tileset Cross-Link**: Click any cell on the map to highlight it and arm **Inspect Tile** in the viewport toolbar; click **Inspect Tile** to jump to the **Tileset** stage centered on that tile.
- **Stage 4 — `Bitmap`**: Preview and rip full-screen `40×25` C64 bitmaps (`Hi-Res 320x200` or `Multicolor 160x200`).
    - **Auto-Detected Bitmaps**: Lists both active VIC-II bitmaps and dormant 8 KiB bitmaps detected in RAM via stride-320 vertical pixel continuity, with thumbnails and paired Screen RAM addresses.
    - **Bitmap Parameters**: Adjust **Bitmap** (`$0000–$FFFF`) and **Screen** addresses, switch between **Hi-Res (320x200)** and **Multicolor (160x200)**, override **$D021 Background** in Multicolor mode, or expand **Advanced RAM Options** for unaligned addresses and custom Color RAM.

![VICE Snapshot Studio — Map Stage with RAM Map and Crop Overlay](assets/screenshot_vice_ripper_map.png)

/// caption
**Map** stage on `tests/rambo-hiscores.vsf` with **RAM Map** expanded. Shows the 1-click **Detected Level @ `$E000`** scene bundle (`CS $D000 MC · 67x 8x8 @ $EF00 · Map 16x119`), the 64 KiB Memory Map Bar with **Tile Table** and **Sprites** bands, **Detected Maps**, and the non-destructive `16×119` crop overlay.
///

### Destination & Include Footer (`New Project` or `Merge into Current Project`)

Use the compact two-row footer at the bottom of the workbench to choose where ripped assets go (only assets available for the current mode appear in the **Include** checklist):

- **New Project** *(default from Main Window)*: Opens a new project tab with only the assets you check (`Charset`/`Bitmap`, `Tileset`, `Materials`, `Map`, and `Colors`). Any active map crop applies automatically to the imported map.
- **Merge into `"<project>"`**: Merges selected assets directly into your open `.vchar64proj` inside **one single `Ctrl+Z` Undo step** without creating a new tab.
    - **Charset**: Replaces character pixels in Text or ECM projects while keeping existing Materials, Terrains, Tile Tags, Tile Names, Maps, and Animations intact.
    - **Tileset**: Replaces tile dimensions, Arbitrary tile composition table, and ripped tile or char colors in one undoable step. Checking **Tileset** (or **Tileset (1x1)** when merging a Standard `1×1` snapshot into a multi-char project) also unlocks **Map** when the snapshot uses a different tile size.
    - **Materials**: Replaces the 256-entry 4-bit character materials table from the **Tileset** stage's **Materials @** RAM source.
    - **Map**: Choose **New Map Tab** in the inline combo box to append the ripped or cropped map as a new tab (even with different dimensions, such as `16×119` into `40×200`), or choose **Replace Active Map** to overwrite and resize only the active map.
    - **Colors**: Updates `$D021–$D024` in Text or ECM projects, or `$D021` only (`BG ($D021)`) in Bitmap Multicolor targets.
    - **Safety Guards and Action Plan**: When either source or target uses Bitmap mode, incompatible checkboxes disable automatically. Check the **Plan:** summary row to verify cropped dimensions and active-map resizes before clicking **Import as New Project** or **Import into Project**.

---

## Import Modern Images and PETSCII Conversion

Select **`File -> Import Image (PNG/BMP/JPG)...`** to convert `.png`, `.bmp`, `.jpg`, or `.gif` artwork into authentic C64 graphics:

- **Target Modes**: Convert images to **Text Hi-Res**, **Text Multicolor**, **ECM**, **Bitmap Hi-Res (`320×200`)**, **Bitmap Multicolor (`160×200`)**, or **PETSCII Art**. PETSCII mode matches each `8×8` cell to embedded C64 ROM glyphs (`Upper / Graphics` or `Lower / Upper`) across all comparison metrics, respects the source crop region, and disables controls that do not apply to PETSCII.
- **Character Budgeting**: In Character modes, VChar64 merges similar `8×8` cells automatically to fit within the 256-character VIC-II hardware limit.
- **Dithering and Palette**: Choose nearest-color, ordered Bayer, or Floyd-Steinberg dithering using your active palette (`Colodore`, `Pepto`, `VICE`, or custom `.vpl`), and lock or auto-select background registers.

---

## Import TrueType Fonts and Font Kerning

Open **`File -> Import TTF Font...`** or drop a `.ttf` or `.otf` file onto the main window. The importer converts desktop fonts into C64 charsets, Arbitrary tilesets, initial maps, and proportional kerning tables for RPG dialogue, scrollers, or title screens.

### How the Two-Stage Importer Works

`Import TTF Font` runs in two stages so color, threshold, and kerning grid changes update the preview immediately:

1. **Stage 1 — Rasterize and Calibrate**: The importer measures the vertical ink span across your character set so unused leading or descenders do not waste tile height. It aligns all glyphs onto one shared baseline and renders grayscale bitmaps (using 2:1 horizontal averaging in Multicolor modes). VChar64 caches Stage 1 bitmaps up to `64 MiB` so Stage 2 changes do not rasterize the font again.
2. **Stage 2 — Quantize, Deduplicate, and Kern**: VChar64 converts each `8×8` cell to 1bpp (Hi-Res) or 2bpp (Multicolor) and pins the blank glyph (`$00 × 8`) at character index `0`. It deduplicates identical cells and merges excess cells when you enable **Force fit to char limit**. It then creates a `1:1` Arbitrary tile table, builds the initial map, computes kerning metrics, and enables **Font Kerning** export.

![TrueType Font Import Dialog](assets/screenshot_import_ttf.png)

/// caption
TrueType Font Importer (`File -> Import TTF Font...`) converting `Arial Bold.ttf` into a `2×2` (`16×16 px`) Hi-Res alphanumeric font with live optical kerning ([`examples/demo_ttf_font_kerning_2x2.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_ttf_font_kerning_2x2.vchar64proj)).
///

### Import TTF Font Options

#### Font Source

| Option | Values / Default | Description |
| :--- | :--- | :--- |
| **System Font** | Installed families | Selects an installed font family. VChar64 disables this list when you load an external font file. |
| **Monospaced only** | Checked *(default)* / Unchecked | Filters **System Font** to fixed-pitch families. VChar64 shows all families if no fixed-pitch fonts exist. |
| **Load TTF/OTF File...** | `.ttf`, `.otf` | Loads an external font file. Click **Use System Font** to switch back to installed fonts. |
| **Bold** / **Italic** | Unchecked *(default)* | Applies bold or italic style to the active font. |
| **Antialias** | Checked *(default)* / Unchecked | Renders grayscale edges before thresholding for smooth 4-shade Multicolor ramps. Uncheck for sharp 1-bit pixel fonts (`NoAntialias`). |

#### Characters

| Option | Values / Default | Description |
| :--- | :--- | :--- |
| **Preset** | `Uppercase (Space, A-Z)` *(default)*, `Alphanumeric`, `C64 Screen Codes (0-63)`, `Printable ASCII (32-126)`, `Custom` | Fills **Chars** with a built-in glyph set. **Uppercase** has `27` glyphs (Space at tile `0`), **Alphanumeric** has `47`, **C64 Screen Codes** matches screen codes `0..63`, and **Printable ASCII** has `95` (`0x20..0x7E`). |
| **Chars** | Ordered Unicode string | Sets the glyph order so tile index `i` maps `1:1` to character `i` (up to `1,024` tiles in Text modes or `4,096` in Bitmap modes). Editing this box switches **Preset** to **Custom**. |

#### Size & Layout

| Option | Values / Default | Description |
| :--- | :--- | :--- |
| **Height (chars)** | `1..32` *(default `4` = `32 px`)* | Sets tile height in `8 px` character rows (`8 px` to `256 px`). |
| **Auto Width** / **Width (chars)** | Checked *(default)* / `1..32` | Computes the narrowest tile width in `8 px` columns that fits the widest glyph plus **Padding** and a `1 px` antialias halo. Uncheck **Auto Width** to set width manually. |
| **Scale (%)** | `50%..120%` *(default `100%`)* | Scales vertical ink height relative to the usable tile height. Values above `100%` enlarge glyphs and report clipping if ink exceeds tile bounds. |
| **Padding** | `0..16 px` *(default `1 px`)* | Sets the margin inside each tile and the default tracking gap for optical kerning. |
| **Alignment** | `Center` *(default)*, `Left`, `Right` | Sets where each glyph sits horizontally inside its tile width. |
| **Map Layout** | `Specimen Grid` *(default)*, `Single Scroller Row` | **Specimen Grid** wraps tiles into a multi-row grid and pads trailing cells with Space. **Single Scroller Row** places all tiles in one `N×1` row. |
| **Kerning** | `Optical (Pixel Silhouette)` *(default)*, `TrueType Native (TTF)` | **Optical** reads quantized C64 silhouettes to compute margins, advances, Space width (`35%` of median ink width), and pair deltas (up to `256` non-blank glyphs and `65,535` pairs). **TrueType Native** reads HarfBuzz bearings, advances, and `kern`/`GPOS` pairs with ligatures (`liga`, `clig`) disabled (up to `128` non-blank glyphs). |
| **Kerning Grid** | `Pixel (Auto: 1px / 2px MC)` *(default)*, `8 px (Bitmap / ORA)`, `8 px (Char-Cell / Text)` | Sets the horizontal alignment step and collision rule for your C64 renderer. |

#### Choosing a Kerning Grid for 6502 Renderers

VChar64 stores proportional placement with three metrics:

```text
draw_x        = cursor_x - leftMargin
next_cursor_x = cursor_x + advanceWidth + pairDelta(leftTile, rightTile)
```

| Kerning Grid | Alignment Step | Collision Rule | Best C64 Renderer |
| :--- | :--- | :--- | :--- |
| **Pixel (Auto: 1px / 2px MC)** | `1 px` (Hi-Res) or `2 px` (Multicolor) | Pixel-row silhouette clearance | Pixel-shifted bitmap renderers or pre-shifted scrollers that support arbitrary pixel offsets. |
| **8 px (Bitmap / ORA)** | Exact multiples of `8 px` (`leftMargin`, `advanceWidth`, Space width, and `deltaPx`) | Pixel-row silhouette clearance | Byte-aligned Bitmap Mode `ORA` blitters. Every glyph draws at `draw_x % 8 == 0` with zero bit-shifting. Overhanging pairs (such as `T`+`o`) tuck by `-8 px` or `-16 px` when pixel rows do not collide. |
| **8 px (Char-Cell / Text)** | Exact multiples of `8 px` (`leftMargin`, `advanceWidth`, Space width, and `deltaPx`) | Pixel-row clearance plus `8×8` cell non-collision per row (including non-zero ECM banks) | VIC-II `$0400` Screen RAM text-mode renderers that skip blank char `0`. Pairs (such as `T`+`A` or `L`+`T`) tuck by `-8 px` or `-16 px` only when no two non-blank `8×8` cells share a `(col, row)`. |

!!! tip "Use `Left` Alignment with 8-Pixel Kerning Grids"
    When you select **8 px (Bitmap / ORA)** or **8 px (Char-Cell / Text)**, set **Alignment** to **Left**. Left alignment keeps narrow glyphs (such as `'I'`) inside one `8 px` column instead of two. That gives tighter spacing and uses fewer unique `8×8` characters. In **TrueType Native** mode, both 8 px grids snap native advances and deltas to 8-pixel steps and clamp negative tucks against the active Bitmap or Char-Cell clearance limit.

#### VIC-II Mode & Colors

| Option | Values / Default | Description |
| :--- | :--- | :--- |
| **Mode** | `Hi-Res` *(default)*, `Bitmap Hi-Res`, `Multicolor`, `Bitmap Multicolor` | Selects 1bpp (`Hi-Res`) or 2bpp 4-shade (`Multicolor`) output and the char limit (`256` in Text modes, `4,096` in Bitmap modes). TTF import does not support Extended Color Mode (ECM). |
| **Threshold** | `1..255` *(default `128`)* | Sets the 1bpp cutoff in Hi-Res modes, or biases the three 2bpp shade cutpoints in Multicolor modes. Zero coverage always maps to background (`pen 00`). |
| **Color Swatches (`BG`, `FG`, `MC1`, `MC2`)** | C64 colors `0..15` (`FG` `0..7` in Text Multicolor) | Click any visible swatch to pick live C64 colors. VChar64 shows `MC1` and `MC2` only in Multicolor modes. |
| **Force fit to char limit** | Unchecked *(default)* | VChar64 disables **Import** when unique `8×8` cells exceed the mode limit (`256` or `4,096`). Enable this option to merge similar cells down to budget while keeping blank char `0` pinned. |

#### Live Preview, Grid & Stats

- **Live C64 Preview & Grid**: Shows the quantized tile sheet with **Grid** set to **Off**, **Tile Grid**, or **Char Grid (8x8)**.
- **Kerned Preview**: Type up to `128` characters to inspect live proportional spacing and pair kerning. Enable **8x8 Grid** to overlay an `8×8` pixel character-cell grid aligned to cursor origin (`x = 0`).
- **Stats & Warnings**: Shows tile size (`WxH chars` and pixels), tile count, unique and merged char counts, and kerning pair counts. It also shows warnings for clipped glyphs or char-limit overflow, plus tips when a font lacks native kern tables or uses non-Left alignment with an 8 px grid.

### Fine-Tuning in the Font Kerning Editor (`Tile -> Font Kerning...`)

Open **`Tile -> Font Kerning...`** on any imported or hand-drawn font project to adjust spacing before export. Click **OK** to commit all edits as one undoable command, or click **Cancel** to discard changes:

- **Interactive Preview Strip**: Type sample text, pick `1x..4x` **Zoom**, toggle **8x8 Grid** or **Show Guides**, or enable 60 FPS **Scroll**. Click a seam between two glyphs to select that pair, then press `Left` or `Right` to nudge it. Pixel mode nudges by `±1 px` (`±4 px` with `Shift`), and 8 px modes nudge by `±8 px` (`±16 px` with `Shift`).
- **Optical Kerning Toolbar**: Set **Tracking (px)** (`0..64`), **Min Delta (px)** (`1..16`), and **Grid** (`Pixel (Auto)`, `8 px (Bitmap)`, or `8 px (Char-Cell)`). Click **Auto-Calculate (Optical)** to recompute metrics while keeping character labels. Selecting an 8 px **Grid** also sets the **Delta (px)** spinbox step to `8 px`.
- **Glyph Metrics & Kerning Pairs Tables**: Edit **Char**, **Left Margin (px)**, and **Advance (px)** inline, and filter pairs by tile `#`, character, or digram (such as `AV`). Set **Delta (px)** to `0` to delete a pair, or click **Clear Pairs** or **Disable Kerning**.
- **Exporting Kerning Data**: Export compact kerning tables with your charset and tileset via **`File -> Export As...`** or `vchar64-cli --sections kerning`. See [Export, Assemblers & CLI](export_and_cli.md#exportable-sections).

![Font Kerning Editor Dialog](assets/screenshot_font_kerning.png)

/// caption
Font Kerning Editor (`Tile -> Font Kerning...`) inspecting the 47 glyphs and 383 optical kerning pairs saved inside [`examples/demo_ttf_font_kerning_2x2.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_ttf_font_kerning_2x2.vchar64proj).
///

---

## Optimize and Deduplicate Imported Assets

After ripping a snapshot or importing an image, run **`Tools -> Optimize / Compress...`** to reclaim C64 RAM:

- Deletes unused characters and unused tiles while re-indexing every map cell, tile reference, animation, and terrain rule (keeping referenced animation frames intact).
- Merges pixel-identical duplicate characters and tiles.
- Shows exact before/after counts and byte savings before applying in a single undoable step.
