# VChar64

[![discord](https://img.shields.io/discord/775177861665521725.svg)](https://discord.gg/r5aMn6Cw5q)
[![CI](https://github.com/ricardoquesada/vchar64/actions/workflows/ci.yml/badge.svg)](https://github.com/ricardoquesada/vchar64/actions/workflows/ci.yml)
[![GitHub release (latest by date)](https://img.shields.io/github/v/release/ricardoquesada/vchar64)](https://github.com/ricardoquesada/vchar64/releases)

![VChar64 screenshot](docs/vchar64_screenshot.png)

## About

VChar64 is a multiplatform editor for Commodore 64, Commodore 128, and Atari 8-bit graphics. It edits charsets, tilesets, bitmaps, proportional fonts, and maps.

I built VChar64 for my own needs. You can send patches, report bugs, or suggest improvements.

## Features

### VIC-II Display and Color Modes

- **5 VIC-II modes**:
  - Hi-Res (256 chars)
  - Multicolor (256 chars)
  - Extended Color Mode (64 active chars and 4 background colors)
  - Bitmap Hi-Res (up to 4,096 unique 8x8 cells with Screen RAM colors)
  - Bitmap Multicolor (up to 4,096 unique 8x8 cells with Screen RAM and `$D800` Color RAM)
- **Foreground color modes**:
  - Global
  - One Per Tile
  - One Per Char (per-cell `$D800` Color RAM)
- **Palettes**: Pepto, VICE, CCS64, Frodo, Grayscale, and Colodore

### Character, Tile, and Map Editing

- **Character and tile actions**: Cut, Copy, Paste (including reference-only paste), Clear, Invert, Flip Horizontally or Vertically, Rotate, Shift, and Undo/Redo.
- **Tile system**:
  - Edit tile sizes from **1x1 to 32x32** characters.
  - Use **Formulaic** layouts with linear order or a custom interleave stride.
  - Use **Arbitrary Tile Composition** for up to 1,024 tiles in Text or ECM, and up to 4,096 tiles in Bitmap modes.
  - Drag glyphs from the Charset dock to compose tiles, and detach shared characters.
- **Multi-map editor**:
  - Store up to 255 maps per project in `.vchar64proj` v6 with custom map names and drag-to-reorder tabs.
  - Store per-map `$D800` Color RAM and Screen RAM color planes.
  - Use Paint, Select, Flood Fill, Incremental Fill, and row or column insert and delete tools.
  - Type directly on maps in Text mode with screen-code keyboard layouts for C64 and Atari 8-bit.
  - Use the 40x25 screen grid, interactive minimap, paint preview, and trackpad or wheel pan and zoom.

### Fonts, Kerning, and Optimization

- **TrueType and OpenType font import**: import `.ttf` and `.otf` fonts with a live VIC-II preview.
- **Font Kerning editor**:
  - Calculate **Optical** silhouette kerning or extract **TrueType** kerning.
  - Inspect sample text live and edit per-glyph margins, advances, and pairwise kerning deltas.
  - Export compact kerning tables for C64 code.
- **Asset Optimizer and Compressor**:
  - Delete duplicate or unused characters and tiles, keep index 0 fixed, and sort tiles by color.
  - Preview byte savings before you apply changes.

### Import and Export

- **Import** (with drag-and-drop):
  - VChar64 projects (`.vchar64proj` v1–v6)
  - CharPad projects (`.ctm` v4 / 1.8, v5 / 2.0, and v9 / CharPad Pro)
  - Images (`.png`, `.bmp`, `.jpg`, `.gif`, `.webp`) converted to Text, ECM, or Bitmap modes
  - Koala Painter multicolor bitmaps (`.koa`, `.kla`) — [Demo Video](https://www.youtube.com/watch?v=wIBTINBCngs)
  - VICE snapshots (`.vsf`, C64 and C128, including `$D800` Color RAM)
  - TrueType and OpenType fonts (`.ttf`, `.otf`)
  - Raw binary, PRG, and 64C dumps of charsets, maps, and colors (`.raw`, `.bin`, `.fnt`, `.prg`, `.64c`)
- **Export**:
  - Export Charset, Map (8-bit or 16-bit LE, all maps or active map), Tile Colors, and Char Colors (`$D800`).
  - Export Tile Composition Tables, Screen RAM Colors, and Font Kerning tables.
  - Write **Raw (`.bin`)**, **PRG (`.prg`)**, **6502 Assembly (`.s`)**, **ISO C17 (`.c` for `cc65`, `oscar64`, and `clang-mos`)**, and **PNG** files.
  - Review output filenames, exact byte sizes, PRG load addresses, and overwrite warnings in the Export dialog.

### Workspace and Live Preview

- **Dockable workspace**: save named layout presets, open projects from the Welcome screen, and view the Keyboard Shortcuts reference.
- **Appearance and localization**: switch between Light and Dark mode with theme-tinted vector icons, and use English or Spanish translations.
- **Live Preview mode**: send updates over TCP/IP to real C64 hardware with the [TCP/IP server](server/README.md) — [Demo Video](https://www.youtube.com/watch?v=yNCK_wZbo40)

## Roadmap

In no particular order:

- Convert images to PETSCII
- Add character and tile animation
- Add sprite editing and animation

## Requirements

- **Qt 6.8 or later** (version 1.0 and later do not support Qt 5)
- CMake 3.16 or later
- C++20 compiler

## How to compile

### Install Qt

- Download [Qt 6.8 or later](https://www.qt.io/download).
- You can also install Qt with your system package manager, such as `brew install qt` on macOS.

### Command Line

```bash
git clone https://github.com/ricardoquesada/vchar64.git
cd vchar64
cmake -B build
cmake --build build --parallel
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure
```

Build with AddressSanitizer and UndefinedBehaviorSanitizer:

```bash
cmake -B build_san -DVCHAR64_ENABLE_SANITIZERS=ON
cmake --build build_san --parallel
QT_QPA_PLATFORM=offscreen ctest --test-dir build_san --output-on-failure
```

Update or compile translations:

```bash
# Update .ts translation files
cmake --build build --target update_translations

# Compile .qm translation binaries
cmake --build build --target release_translations
```

### Qt Creator

1. Open `CMakeLists.txt` in Qt Creator.
2. Configure the project for Desktop.
3. Build and run the project.

## Supported platforms

- Linux
- macOS
- Windows

## Download binaries

- <https://github.com/ricardoquesada/vchar64/releases>

## License

- [Apache v2](http://www.apache.org/licenses/LICENSE-2.0)
