---
icon: material/file-import-outline
description: Rip charsets, tile tables, and 40x25 bitmaps from VICE snapshots (.vsf), convert PNG/BMP/JPEG photos to C64 graphics or PETSCII, import CharPad (.ctm), Koala (.koa), Art Studio (.art/.ocp), and TrueType fonts.
---

# Import, VICE Ripper & Fonts

VChar64 opens and imports classic Commodore 64 formats, modern bitmap images, and scalable desktop fonts. Drag and drop any supported file directly onto the main window.

---

## Supported Formats and Use Cases

| Format | Extensions | How to Open | Best Use Cases |
| :--- | :--- | :--- | :--- |
| **VChar64 Project** | `.vchar64proj` | `File -> Open` or Drag & Drop | Full lossless project storage (`v1–v6`) with all metadata chunks. |
| **CharPad / CharPad Pro** | `.ctm` (`v4`, `v5`, `v9`) | `File -> Open` or Drag & Drop | Migrating existing CharPad projects while preserving Arbitrary tiles, materials (`CHARMATRS`), tags (`TILETAGS`), and names (`TILENAMES`). |
| **VICE Snapshot Ripper** | `.vsf` (`C64` / `C128`) | `File -> Import -> VICE Snapshot...` or Drag & Drop | Extracting charsets, maps, `2×2`/`4×4` tile tables, bitmaps, hardware sprites, and active sprite entities from VICE. |
| **Modern Images & PETSCII** | `.png`, `.bmp`, `.jpg`, `.gif` | `File -> Import Image...` | Converting hand-drawn pixel art, concept paintings, or photos into C64 Text, Bitmap, or PETSCII screens. |
| **Koala Painter** | `.koa`, `.kla` | `File -> Import Koala...` or Drag & Drop | Editing or repurposing `10,002` / `10,003`-byte C64 multicolor bitmaps. |
| **OCP Art Studio** | `.art`, `.ocp` | `File -> Import OCP Art Studio (.art / .ocp)...` | Editing Hi-Res (`.art`, `9,002`/`9,009 B`) and Advanced Multicolor (`.ocp`, `10,018 B`) pictures. |
| **TrueType / OpenType Font** | `.ttf`, `.otf` | `File -> Import TrueType Font...` | Generating proportional `8×8`..`32×32` game fonts with automatic kerning tables for title screens and RPG dialogue. |
| **Raw / PRG / Atari Font** | `.raw`, `.bin`, `.prg`, `.64c`, `.fnt` | `File -> Open` or `File -> Import Binary...` | Loading standalone charsets, Atari `.fnt` fonts, or assembling a project from separate charset, map, and color binaries. |

---

## The Upgraded VICE Snapshot Ripper (`.vsf`)

Save a snapshot in VICE (`Snapshot -> Save snapshot image...`) and drop the `.vsf` file onto VChar64 to inspect all 64 KiB of C64 RAM.

### Basic Ripping Workflow

1. Drop a `.vsf` file onto VChar64 (or select **`File -> Import -> VICE Snapshot...`**).
2. VChar64 reads `C64MEM` / `C128MEM`, `$D800` Color RAM, and VIC-II registers (`$D018`, `$D016`, `$D021`–`$D023`). It fills in the active **Charset Address** and **Screen RAM Address** automatically (and detects SEUCK games).
3. Switch **Character Mode** (`Hi-Res`, `Multicolor`, `Extended Color`) and **Foreground Color** (`Per-Tile`, `Global`, `Per-Char`) while inspecting the live Charset and `40×25` Screen RAM previews.

![VICE Snapshot Ripper Dialog](assets/screenshot_vice_ripper.png)

/// caption
Upgraded VICE Snapshot Ripper (`ImportVICEDialog`) ripping Charset, Screen RAM, 4 active VIC-II sprites, and 3 map entities into [`examples/demo_vice_snapshot_rip.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_vice_snapshot_rip.vchar64proj).
///

### Advanced Ripper Controls and Use Cases

The bottom **Advanced Ripper** panel extracts every asset type VChar64 supports:

- **Addr Step (`+2048`, `+256`, `+64`, `+8`, `+1`)**: By default, spinboxes step by VIC-II boundaries (`$0800` / `$0400`). Switch to `+256`, `+64`, `+8`, or `+1` (with **Allow invalid VIC addresses** checked) to inspect unaligned fonts or packed buffers anywhere in `$0000–$FFFF`.
- **Picture Rip Mode (`40×25 Bitmap`)**: Rip `320×200` Bitmap Hi-Res or `160×200` Bitmap Multicolor screens from an 8,000-byte bitmap, Screen RAM, and Color RAM.
- **Custom Color RAM (`Color RAM @ $xxxx`)**: Some games store off-screen level color buffers in main RAM instead of `$D800`. Check **Color RAM @** and enter the RAM address (`$0000–$FFFF`) to read those color bytes.
- **Tile Table Scanner (`Tile Table @ $xxxx`, `W:1..4`, `H:1..4`, `N:1..256`)**: Games like *Commando*, *Turrican*, and *Giana Sisters* build maps from `2×2` or `4×4` tile lookup tables in RAM. Enable **Tile Table @** and enter its address, dimensions, and count to decode an Arbitrary Tileset directly.
- **Hardware Sprite Ripper (`Sprites:`)**: Import C64 hardware sprites into your project's Sprite Bank with a live 2× preview strip.
    - **`Active VIC (0-7)`** *(auto-selected when `$D015 != 0`)*: Reads enabled sprites from `$D015`, `$D01C`, `$D025–$D02E`, and Screen RAM `+$03F8..$03FF`. Automatically links Hi-Res outlines to Multicolor sprites at matching `(X, Y)`.
    - **`Entities` checkbox** *(with `Active VIC`)*: Creates linked Entity Types and places active sprites at their VIC-II screen coordinates on the map.
    - **`RAM Bank @ $xxxx`** (`N:1..256`, `MC` toggle): Rips contiguous 64-byte hardware sprite blocks anywhere in C64 RAM. Uses `$D025` and `$D026` from the snapshot to extract full animation banks.
- **Saveable Rip Presets (`Load` / `Save...` / `Delete`)**: Click **Save...** to store a game's addresses, tile table, and sprite rip settings in preferences for one-click reuse later.

---

## Import Modern Images and PETSCII Conversion

Select **`File -> Import Image...`** to convert `.png`, `.bmp`, `.jpg`, or `.gif` artwork into authentic C64 graphics:

- **Target Modes**: Convert images to **Text Hi-Res**, **Text Multicolor**, **ECM**, **Bitmap Hi-Res (`320×200`)**, **Bitmap Multicolor (`160×200`)**, or **PETSCII Art**. PETSCII mode matches each `8×8` cell to C64 ROM glyphs.
- **Character Budgeting**: In Character modes, VChar64 merges similar `8×8` cells automatically to fit within the 256-character VIC-II hardware limit.
- **Dithering and Palette**: Choose nearest-color, ordered Bayer, or Floyd-Steinberg dithering using your active palette (`Colodore`, `Pepto`, `VICE`, or custom `.vpl`), and lock or auto-select background registers.

---

## Import TrueType Fonts and Font Kerning

Use the Font Importer and Font Kerning editor when building proportional bitmap fonts for C64 RPG dialogue, intro scrollers, or title screens:

1. Select **`File -> Import TrueType Font...`** and pick a system font or load an external `.ttf` or `.otf` file.
2. Pick a **Characters Preset** (`Uppercase`, `Alphanumeric`, `C64 Screen Codes`, `Printable ASCII`, or `Custom`) and set **Height (chars)** (`1` for `8px`, `2` for `16px`, up to `32`).
3. Leave **Auto Width** checked to size tiles automatically, choose **Hi-Res** or **Multicolor**, and pick **Optical (Pixel Silhouette)** or **TrueType Native (TTF)** kerning.
4. Inspect the live glyph grid, character budget (`Chars: 127 / 256`), and **Kerned Preview** banner, then click **Import**.

![TrueType Font Import Dialog](assets/screenshot_import_ttf.png)

/// caption
TrueType Font Importer (`File -> Import TrueType Font...`) converting `Arial Bold.ttf` into a `2×2` (`16×16 px`) Hi-Res alphanumeric font with live optical kerning ([`examples/demo_ttf_proportional_font.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_ttf_proportional_font.vchar64proj)).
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

- Deletes unused characters and unused tiles while re-indexing every map cell and tile reference.
- Merges pixel-identical duplicate characters and tiles.
- Shows exact before/after counts and byte savings before applying in a single undoable step.
