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
| **VChar64 Project** | `.vchar64proj` | `File -> Open` or Drag & Drop | Full lossless project storage (`v1–v6`) with all metadata chunks. |
| **CharPad / CharPad Pro** | `.ctm` (`v4–v9`) | `File -> Open` or Drag & Drop | Migrating existing CharPad projects while preserving Arbitrary tiles, materials (`CHARMATRS`), tags (`TILETAGS`), and names (`TILENAMES`). |
| **VICE Snapshot Studio** | `.vsf` (`C64` / `C128`) | `File -> Import VICE Snapshot...` or Drag & Drop | Auto-detecting and ripping or merging charsets, `1×1`–`16×16` tilesets, RAM colors, materials, cropped world maps, and 8 KiB bitmaps across C64 and C128 RAM banks. |
| **Modern Images & PETSCII** | `.png`, `.bmp`, `.jpg`, `.gif` | `File -> Import Image (PNG/BMP/JPG)...` | Converting hand-drawn pixel art, concept paintings, or photos into C64 Text, Bitmap, or PETSCII screens. |
| **Koala Painter** | `.koa`, `.kla` | `File -> Import Koala Image...` or Drag & Drop | Editing or repurposing `10,002` / `10,003`-byte C64 multicolor bitmaps. |
| **TrueType / OpenType Font** | `.ttf`, `.otf` | `File -> Import TTF Font...` | Generating proportional `8×8`..`32×32` game fonts with automatic kerning tables for title screens and RPG dialogue. |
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
Guided Stage Workbench (`ImportVICEDialog`) on the **Charset** stage showing the single-row top header, unified viewport toolbar, side-by-side Charset and Live Screen canvases, right-hand Context Inspector, and compact Destination Footer ([`examples/demo_vice_snapshot_rip.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_vice_snapshot_rip.vchar64proj)).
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
**Tileset** stage on `tests/boulder_dash-cave1.vsf` with **Grid** and **Split Map** enabled, showing the auto-detected `Screen 2x2 (7 tiles)` formulaic tileset on the left and the reconstructed `20×12` cave map on the right alongside **Detected Scenes** and **Detected Tilesets**.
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

Use the Font Importer and Font Kerning editor when building proportional bitmap fonts for C64 RPG dialogue, intro scrollers, or title screens:

1. Select **`File -> Import TTF Font...`** and pick a system font or load an external `.ttf` or `.otf` file.
2. Pick a **Characters Preset** (`Uppercase`, `Alphanumeric`, `C64 Screen Codes`, `Printable ASCII`, or `Custom`) and set **Height (chars)** (`1` for `8px`, `2` for `16px`, up to `32`).
3. Leave **Auto Width** checked to size tiles automatically, choose **Hi-Res** or **Multicolor**, and pick **Optical (Pixel Silhouette)** or **TrueType Native (TTF)** kerning.
4. Inspect the live glyph grid, character budget (`Chars: 127 / 256`), and **Kerned Preview** banner, then click **Import**.

![TrueType Font Import Dialog](assets/screenshot_import_ttf.png)

/// caption
TrueType Font Importer (`File -> Import TTF Font...`) converting `Arial Bold.ttf` into a `2×2` (`16×16 px`) Hi-Res alphanumeric font with live optical kerning ([`examples/demo_ttf_proportional_font.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_ttf_proportional_font.vchar64proj)).
///

5. Open **`Tile -> Font Kerning...`** to test sample phrases live, adjust per-glyph **Left Margin** and **Advance** widths, fine-tune pair **Delta (px)** offsets, or run **Auto-Calculate (Optical)** again.
6. Export compact kerning and advance tables alongside your charset and tileset (`File -> Export...`) for 6502 or C proportional text renderers.

![Font Kerning Editor Dialog](assets/screenshot_font_kerning.png)

/// caption
Font Kerning Editor (`Tile -> Font Kerning...`) inspecting the 47 glyphs and 383 optical kerning pairs saved inside [`examples/demo_ttf_proportional_font.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_ttf_proportional_font.vchar64proj).
///

---

## Optimize and Deduplicate Imported Assets

After ripping a snapshot or importing an image, run **`Tools -> Optimize / Compress...`** to reclaim C64 RAM:

- Deletes unused characters and unused tiles while re-indexing every map cell, tile reference, animation, and terrain rule (keeping referenced animation frames intact).
- Merges pixel-identical duplicate characters and tiles.
- Shows exact before/after counts and byte savings before applying in a single undoable step.
