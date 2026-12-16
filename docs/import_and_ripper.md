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
| **CharPad / CharPad Pro** | `.ctm` (`v4`, `v5`, `v9`) | `File -> Open` or Drag & Drop | Migrating existing CharPad projects while preserving Arbitrary tiles, materials (`CHARMATRS`), tags (`TILETAGS`), and names (`TILENAMES`). |
| **VICE Snapshot Studio** | `.vsf` (`C64` / `C128`) | `File -> Import VICE Snapshot...` or Drag & Drop | Extracting or merging charsets, `1×1`–`16×16` tilesets, RAM colors, materials, cropped world maps, and bitmaps across C64 and C128 RAM banks. |
| **Modern Images & PETSCII** | `.png`, `.bmp`, `.jpg`, `.gif` | `File -> Import Image (PNG/BMP/JPG)...` | Converting hand-drawn pixel art, concept paintings, or photos into C64 Text, Bitmap, or PETSCII screens. |
| **Koala Painter** | `.koa`, `.kla` | `File -> Import Koala Image...` or Drag & Drop | Editing or repurposing `10,002` / `10,003`-byte C64 multicolor bitmaps. |
| **TrueType / OpenType Font** | `.ttf`, `.otf` | `File -> Import TTF Font...` | Generating proportional `8×8`..`32×32` game fonts with automatic kerning tables for title screens and RPG dialogue. |
| **Raw / PRG / Atari Font** | `.raw`, `.bin`, `.prg`, `.64c`, `.fnt` | `File -> Open` or `File -> Import Binary...` | Loading standalone charsets, Atari `.fnt` fonts, or assembling a project from separate charset, map, and color binaries. |

---

## The VICE Snapshot Studio (`.vsf`) { #the-vice-snapshot-importer-vsf }

Save a snapshot in VICE (`Snapshot -> Save snapshot image...`) and drop the `.vsf` file onto VChar64 to inspect all 64 KiB of C64 RAM or all C128 RAM banks.

### Open a Snapshot, Switch C128 Banks, and Load Recipes

1. Drop a `.vsf` file onto VChar64 or select **`File -> Import VICE Snapshot...`**.
2. VChar64 parses `C64MEM` or `C128MEM` (both 128 KiB 2-bank and 256 KiB 4-bank snapshots), `$D800` Color RAM, and VIC-II display registers (`$D011`–`$D024`). It remembers the last opened `.vsf` path and loads it again automatically when you reopen the dialog.
3. For Commodore 128 snapshots, use the **RAM Bank** selector (`Bank 0`–`Bank 3`) in the top bar to switch banks. Empty banks show an `(empty)` label.
4. Read the single-line **Hardware Summary Bar** to see the machine badge (`[C64]`, `[C128 B0–B3]`, or `[SEUCK]`), decoded video mode, active 16 KiB **VIC Bank**, and background colors (hover for raw `$D011`/`$D016`/`$D018` register values).
5. Click **Presets** in the top bar to reveal saved local presets (`Load`, `Save...`, `Delete`) and JSON recipe buttons, or click **Reset** to restore detected hardware values.
6. Inside **Presets**, click **Export JSON...** and **Import JSON...** to share complete extraction configurations as `.vchar64vice.json` recipe files. Each recipe stores RAM bank, addresses, video mode, palette overrides, tile table settings, and map crop region. Try the bundled *Rambo* starter recipe at [`examples/rambo_gameplay.vchar64vice.json`](https://github.com/ricardoquesada/vchar64/blob/main/examples/rambo_gameplay.vchar64vice.json).

![VICE Snapshot Studio — Charset & Screen Tab](assets/screenshot_vice_ripper.png)

/// caption
Two-column VICE Snapshot Studio (`ImportVICEDialog`) in its default view showing the Found in Snapshot sidebar, single-line summary bar, dual Charset and Screen canvases, and clean footer ([`examples/demo_vice_snapshot_rip.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_vice_snapshot_rip.vchar64proj)).
///

### 64 KiB Visual Memory Map Bar and Found in Snapshot Sidebar

The Studio uses a two-column layout (`1280×860` default) with progressive disclosure so common imports stay uncluttered while power tools remain one click away:

- **Collapsible 64 KiB Visual Memory Map (`RAM Map`)**: Click **RAM Map** in the top bar to reveal the 256-page visual memory map (`$0000`–`$FFFF`) with its color legend. Regions cover 6502 code, charsets, screen RAM, world maps, bitmaps, and empty pages, with draggable pointer pins (`CS`, `SR`, `TL`, `MP`).
    - Click any classified region to jump its matching pointer and switch directly to that asset tab.
    - Click an unclassified region to move the active tab's focused address pointer.
    - Drag any pin (`CS`, `SR`, `TL`, `MP`) across the bar to scrub through RAM live.
- **Collapsible Found in Snapshot Sidebar (`Discovery`)**: Click **Discovery** in the top bar to show or hide the left sidebar. It collapses automatically below `1000 px` width. A background analyzer scans the active 64 KiB bank without blocking you.
    - **Live Screen**: Restores the live VIC-II screen, charset, and palette with one click.
    - **Charsets**: Lists detected 2 KiB charsets with `32×32` mini-thumbnails, Hi-Res/Multicolor labels, and code-reference tags.
    - **Color Palettes**: Scans 6502 code for hidden `$D021`–`$D024` and `$D018` write clusters (such as gameplay palettes hidden behind a title screen). Click any palette card to apply those colors immediately.
    - **Candidate Maps**: Collapsible section (expanded automatically on the **Map** tab or after a Tile-Table scan) showing map thumbnails discovered in RAM. When a map contains a duplicated backup half, a one-click **Crop** chip isolates the unique map region.
    - **Undo Last Pick**: Appears at the top of the sidebar whenever a one-click sidebar selection can be reverted.

### Free-Camera Navigation Across All Canvases

Every preview canvas in the Studio uses VChar64's free-camera viewport engine:

- **Pan**: Scroll with the mouse wheel, use two-finger trackpad pan, or middle-drag across the canvas.
- **Zoom**: Pinch on a trackpad, hold `Ctrl`/`Cmd` while scrolling the mouse wheel, or click **Fit**, **100%**, and **200%**.
- **RAM Scrub (`Alt`+Wheel)**: Hold `Alt`/`Option` and scroll the mouse wheel over a canvas to step the active RAM address. You can also drag the 64 KiB sliders, use spinbox arrows, or drag pins on the Memory Map Bar.
- **Grid and CRT Previews**: Toggle **Grid** to inspect cell or tile boundaries, and toggle **CRT** for PAL chroma-bleed and scanline rendering.

### Three Focused Workspace Tabs

- **Tab 1 — `Charset & Screen`**: Inspect `16×16` Charset and `40×25` Screen RAM canvases side by side.
    - **Inspect and Cross-Link**: Move the pointer over either canvas to read exact `Char #`, `Tile #`, and `$xxxx` RAM addresses. Click any cell in Screen RAM to highlight its character glyph in the Charset canvas.
    - **Video Mode and Palette Overrides**: Switch **Mode** (`Hi-Res`, `Multicolor`, `Extended Color (ECM)`) and **FG Color** (`One Per Char ($D800)`, `One Per Tile`, `Global`, or `Per Char (Charset RAM)`). The **Palette** row displays only the swatches used by the active mode (`BG`/`FG` in Hi-Res, plus `MC1`/`MC2` in Multicolor or `BG0`–`BG3` in ECM). Click any swatch to override preview colors, and click **Reset Colors** to restore snapshot defaults.
    - **Advanced RAM Options**: Expand the collapsible **Advanced RAM Options** drawer to jump between 16 KiB **VIC Banks** (**B0 `$0000`**–**B3 `$C000`**), adjust fine **Charset/Screen Step** increments, enable **Allow unaligned** addressing, or read **Color RAM @** from main RAM instead of `$D800`.
- **Tab 2 — `Tiles & Bitmap`**: Choose a tile or bitmap layout and optional RAM attribute tables:
    - **Standard 1x1 Chars**: Uses the `40×25` character layout configured on Tab 1.
    - **Tile Table (`1x1..16x16`)**: Set **Tile Table @** (`$0000–$FFFF`, with `<` / `>` step buttons and slider), width (`W:1..16`), height (`H:1..16`), count (`N:1..1024`), and **Layout** (`Interleaved (Row-Major)`, `Interleaved (Flip-Y)`, `Interleaved (Col-Major)`, or `Planar (CharPad)`). This supports `2×2`/`4×4` games and `8×8` (`64×64 px`) tile games like *Rambo*.
    - **Advanced RAM Options**: Expand **Advanced RAM Options** to read **Tile/Char Colors @** or **Materials @** (256 4-bit character materials) from main RAM. Check **High Nibble (bits 4-7)** for packed CharPad-style tables.
    - **Bitmap Picture (`40x25`)**: Enter **Bitmap @** and **Screen @**, then choose **Hi-Res (320x200)** or **Multicolor (160x200)** to preview and rip full-screen C64 bitmaps.
- **Tab 3 — `Map`**: Discover, inspect, and crop scrolling or multi-room level maps anywhere in 64 KiB RAM.
    - **Live Screen RAM vs. Custom RAM Map**: Keep **Live Screen RAM** for standard `40×25` screens (custom address/dimension controls stay hidden until needed). Select **Custom RAM Map** to reveal the `$0000–$FFFF` address scrubber (`<`/`>`, slider, and `Step:`) and custom geometry controls.
    - **Dimensions and Layout**: Set **W:** (`1..512`, with `1/2 W` and `2x W` buttons) and **H:** (`1..512`), or click **Auto H** to fit contiguous valid tiles. Choose **Row-Major**, **Row-Major (Flip-Y)**, or **Column-Major**, and check **16-bit LE** for 16-bit indices.
    - **Scan Maps and Sidebar Shortcut**: Click **Scan Maps** to run a tile-range map scan into the **Candidate Maps** section of the sidebar. When the sidebar is hidden, click **Show Discovered Maps** above the canvas to open it directly.
    - **Non-Destructive Map Crop**: Click **Crop** and drag across the map canvas to draw a rectangular sub-region crop. Right-click or click **Clear Crop** to clear it. When discovery detects a duplicated backup half (such as *Rambo*'s `$E000` `16×238` map), click the one-click **Crop** banner or sidebar chip. This isolates the unique `16×119` half without changing the live preview.
    - **Map-to-Tileset Cross-Link**: Click any cell on the map to switch to Tab 2 and center that tile. You can also click **Inspect Tile in Tileset**.

![VICE Snapshot Studio — Rambo Gameplay Recipe, RAM Map, and Map Crop](assets/screenshot_vice_ripper_map.png)

/// caption
Tab 3 (`Map`) on `tests/rambo.vsf` with [`examples/rambo_gameplay.vchar64vice.json`](https://github.com/ricardoquesada/vchar64/blob/main/examples/rambo_gameplay.vchar64vice.json) and **RAM Map** expanded. Shows the 64 KiB Memory Map Bar with legend, `$D000` charset, `$1745` palette, and `16×119` map crop overlay.
///

### Incremental Project Merge (`Merge into Current Project`)

Use the bottom **Destination & Include** panel to choose where ripped assets go (only assets available for the current mode appear in the checklist):

- **Create New Project** *(default from Main Window)*: Opens a new project tab with only the assets you check (`Charset`/`Bitmap`, `Tileset`, `Materials`, `Map`, and `Colors`). Any active map crop applies automatically to the imported map.
- **Merge into Current Project**: Merges selected assets directly into your open `.vchar64proj` inside **one single `Ctrl+Z` Undo step** without creating a new tab.
    - **Charset (`256 chars`)**: Replaces character pixels in Text or ECM projects while keeping existing Materials, Terrains, Tile Tags, Tile Names, Maps, and Animations intact.
    - **Tileset**: Replaces tile dimensions, Arbitrary tile composition table, and ripped tile or char colors in one undoable step. Checking **Tileset** (or **Tileset (1x1)** when merging a Standard `1×1` snapshot into a multi-char project) also unlocks **Map** when the snapshot uses a different tile size.
    - **Materials**: Replaces the 256-entry 4-bit character materials table from Tab 2's **Materials @** RAM source.
    - **Map**: Select **New Map Tab** to append the ripped or cropped map as a new tab, even with different dimensions (such as `16×119` into `40×200`). Select **Replace Active Map** to overwrite and resize only the active map.
    - **Colors**: Updates `$D021–$D024` in Text or ECM projects, or `$D021` only in Bitmap Multicolor targets.
    - **Safety Guards and Action Plan**: When either source or target uses Bitmap mode, incompatible checkboxes disable automatically. Check the **Plan:** bar to inspect cropped dimensions and active-map resizes before clicking **Import into Project**.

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
