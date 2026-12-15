# VChar64

[![discord](https://img.shields.io/discord/775177861665521725.svg)](https://discord.gg/r5aMn6Cw5q)
[![CI](https://github.com/ricardoquesada/vchar64/actions/workflows/ci.yml/badge.svg)](https://github.com/ricardoquesada/vchar64/actions/workflows/ci.yml)
[![GitHub release (latest by date)](https://img.shields.io/github/v/release/ricardoquesada/vchar64)](https://github.com/ricardoquesada/vchar64/releases)

![VChar64 screenshot](docs/vchar64_screenshot.png)

## About

VChar64 is a multiplatform graphics editor for Commodore 64 and classic 8-bit computers. It edits charsets, tilesets, bitmaps, proportional fonts, maps, collision materials, autotiled terrains, entities, animations, and hardware sprites.

Read the full User Guide in [docs/index.md](docs/index.md) (built with MkDocs Material via `mkdocs serve`).

I built VChar64 for my own C64 projects. You can send pull requests, report bugs, or suggest improvements on GitHub.

## Features

### VIC-II Display, Palettes, and Hardware Profiles

- **5 VIC-II modes**:
  - Hi-Res (`256` chars)
  - Multicolor (`256` chars)
  - Extended Color Mode (`64` active chars and `4` background colors)
  - Bitmap Hi-Res (up to `4,096` unique `8×8` cells with Screen RAM colors)
  - Bitmap Multicolor (up to `4,096` unique `8×8` cells with Screen RAM and `$D800` Color RAM)
- **Foreground color modes**: Global, One Per Tile, One Per Char (`$D800` Color RAM), and Per Char Definition.
- **Palettes**: Pepto, VICE, CCS64, Frodo, Grayscale, Colodore, luminance ramp sorting, and custom VICE `.vpl` files.
- **5 target hardware profiles**: Commodore 64 (VIC-II), Atari 8-bit (ANTIC/GTIA), C16/Plus4 (TED), C128 80-column (VDC), and ZX Spectrum.

### Character, Tile, Map, Material, Terrain, and Entity Editing

- **Character and tile tools**: Cut, Copy, Paste (including reference-only paste), Clear, Invert, Flip, Rotate, Shift, Pixel Flood Fill, Symmetry Mirror, and Swap Pens.
- **Tile system**: Edit tiles from `1×1` to `32×32` characters in Formulaic or Arbitrary Tile Composition layouts (up to `1,024` tiles in Text/ECM or `4,096` in Bitmap).
- **Multi-map editor**: Store up to `255` named maps per project with independent dimensions, per-map color overrides, and Flexi-Grid rooms. Use multi-tile stamps, Random Stamp mode, Stamp Memory (`1–9`), and 7 Text Mode Key Maps (`.kmp`).
- **Materials and Material Vision (`M`)**: Assign 4-bit collision IDs (`0–15`) per character, edit material names and overlay colors, inspect levels with Material Vision, and export `MAT_*` constants.
- **Terrains and Autotiling (`A`)**: Define 4-bit Edge (`NESW`) or Corner (`Wang`) terrain sets and paint connected walls, pipes, roads, and coastlines automatically.
- **Entities and Trigger Zones (`N`)**: Place grid-aligned 8-bit objects (spawns, enemies, pickups, doors) with up to 4 byte parameters. Draw Trigger Zones (`Shift+Drag`), preview linked sprites, and export sorted tables.

### Hardware Sprites, Animations, Fonts, and Live Previews

- **C64 Hardware Sprite Editor**: Draw 64-byte aligned `24×21` Hi-Res and `12×21` Multicolor sprites with shared `$D025`/`$D026` colors, Hi-Res outline overlays, and sprite animations.
- **Tile and Charset Animations (`P`)**: Author PAL (`50 Hz`) or NTSC (`60 Hz`) tile frame sequences and zero-extra-char charset pixel cycles with non-destructive playback.
- **Live previews**: Toggle PAL chroma-bleed and CRT scanlines, stream live into VICE (`-binarymonitor`, port `6502`), or stream over TCP/IP to real C64 hardware with the [TCP/IP server](server/README.md).
- **Fonts, Kerning, and Optimizer**: Import `.ttf`/`.otf` fonts, compute optical or TrueType kerning tables, and delete duplicate or unused characters and tiles.

### Import, Export, and Headless CLI

- **Import (drag-and-drop)**: Open `.vchar64proj` (`v1–v6`), CharPad `.ctm` (`v4`, `v5`, `v9`), Koala (`.koa`, `.kla`), and OCP Art Studio (`.art`, `.ocp`). Import images (including PETSCII), VICE `.vsf` snapshots, TrueType/OpenType fonts, and raw/PRG binaries.
- **Export**: Write RAW (`.bin`), PRG (`.prg`), 6502 Assembly (64tass, KickAssembler, ca65, ACME, DASM), ISO C17 (`.c`), JSON (`.json`), Koala (`.koa`), Art Studio (`.art`/`.ocp`), CharPad CTM9 (`.ctm`), PNG, and 64-byte hardware sprites.
- **Build automation**: Run row-major, column-major, room-sliced, RLE-compressed, or single-file bundled exports from the GUI, External Commands (`F5`), or headless `vchar64-cli`.

## Requirements

- **Qt 6.8 or later** (version 1.0 and later do not support Qt 5)
- **CMake 3.16 or later**
- **C++20 compiler**

## How to Compile

### Install Qt

- Download [Qt 6.8 or later](https://www.qt.io/download).
- You can also install Qt with a package manager, such as `brew install qt` on macOS.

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

## Documentation

Build or preview the MkDocs User Guide locally with a Python virtual environment:

```bash
python3 -m venv docs/venv
./docs/venv/bin/pip install -r docs/requirements.txt
./docs/venv/bin/mkdocs serve
```

Run `./docs/venv/bin/mkdocs build --strict` to check all links and assets.

## Supported Platforms

- Linux
- macOS
- Windows

## Download Binaries

- <https://github.com/ricardoquesada/vchar64/releases>

## License

- [Apache v2](http://www.apache.org/licenses/LICENSE-2.0)
