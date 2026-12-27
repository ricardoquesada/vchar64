# VChar64

[![discord](https://img.shields.io/discord/775177861665521725.svg)](https://discord.gg/r5aMn6Cw5q)
[![CI](https://github.com/ricardoquesada/vchar64/actions/workflows/ci.yml/badge.svg)](https://github.com/ricardoquesada/vchar64/actions/workflows/ci.yml)
[![GitHub release (latest by date)](https://img.shields.io/github/v/release/ricardoquesada/vchar64)](https://github.com/ricardoquesada/vchar64/releases)

![VChar64 screenshot](docs/vchar64_screenshot.png)

*VChar64 workspace showing Tile Inspector, Map canvas, VIC-II Colors, Tileset, and Charset docks.*

![VChar64 Room Grid — Bruce Lee 20-room, 3-bank world](docs/assets/screenshot_room_grid.png)

*Room Grid (`5×4` rooms, `40×11` tiles per room) editing [`examples/game_bruce_lee_world_multi_charset_1x2_room_grid.vchar64proj`](examples/game_bruce_lee_world_multi_charset_1x2_room_grid.vchar64proj) with per-room VIC-II palettes and 3 shared Charset/Tileset Banks.*

![VChar64 Multi-Map — Maniac Mansion 52-room, 52-bank project](docs/assets/screenshot_multimap.png)

*Multi-map workspace editing [`examples/game_maniac_mansion_multi_charset_multimap.vchar64proj`](examples/game_maniac_mansion_multi_charset_multimap.vchar64proj) with 52 named room tabs, independent map dimensions, and 52 shared Charset/Tileset Banks.*

## About

VChar64 is a multiplatform graphics editor for Commodore 64 and classic 8-bit computers. It edits charsets, tilesets, bitmaps, proportional fonts, multi-map worlds, Room Grids, collision materials, autotiled terrains, entities, and animations.

Read the full User Guide online at [retro.moe/vchar64](https://retro.moe/vchar64/) or locally in [docs/index.md](docs/index.md) (built with MkDocs Material via `mkdocs serve`).

I built VChar64 for my own C64 projects. You can send pull requests, report bugs, or suggest improvements on GitHub.

## Features

### VIC-II Modes, Palettes, and Hardware Profiles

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
- **Tile system**: Edit tiles from `1×1` to `32×32` characters. Use Formulaic (**Linear**, **Interleaved**, or **2D Charset Sheet**) or **Arbitrary Tile Composition** layouts (`1,024` tiles in Text/ECM, `4,096` in Bitmap).
- **Shared Charset / Tileset Banks**: Store up to `64` independent Charset/Tileset Banks per project in Character modes (`Hi-Res`, `Multicolor`, `ECM`). Banks resolve as `Room -> Map -> Bank 0` with live dock switching and a Bank Manager.
- **Multi-map editor and Room Grid**: Store up to `255` named maps per project with independent dimensions, per-map and per-room VIC-II palettes, and Room Grid overlays (`R0`, `R1`, `R{N} · B{K}`). Edit room colors live in the Colors dock, use multi-tile stamps, Random Stamp mode, Stamp Memory (`1–9`), and 7 Text Mode Key Maps (`.kmp`).
- **Materials and Material Vision (`M`)**: Assign 4-bit collision IDs (`0–15`) per character and bulk-paint glyphs in the `16×16` Charset Material Painter. Inspect levels with Material Vision and export `MAT_*` constants.
- **Terrains and Autotiling (`A`)**: Define 4-bit Edge (`NESW`) or Corner (`Wang`) terrain sets with a 16-pattern checklist and test sandbox. Paint connected walls, pipes, roads, and coastlines automatically.
- **Entities and Trigger Zones (`N`)**: Place grid-aligned 8-bit objects (spawns, enemies, pickups, doors) with up to 4 byte parameters. Drag objects on live map previews, draw Trigger Zones (`Shift+Drag`), and export sorted tables.

### Animations, Fonts, and Live Previews

- **Tile and Charset Animations (`P`)**: Author PAL (`50 Hz`) or NTSC (`60 Hz`) tile sequences and zero-extra-char charset pixel cycles. Edit frames with the filmstrip, inline pickers, and non-destructive live playback.
- **Live previews**: Toggle PAL chroma-bleed and CRT scanlines, or stream live graphics over TCP/IP to real C64 hardware with the [TCP/IP server](server/README.md).
- **Fonts, Kerning, and Optimizer**: Import `.ttf`/`.otf` fonts and compute optical or TrueType kerning tables on Pixel or 8-pixel (`Bitmap/ORA` and `Char-Cell`) grids. Deduplicate unused characters and tiles per bank or across all banks.

### Import, Export, Examples, and Headless CLI

- **Import (drag-and-drop)**: Open `.vchar64proj` (`v1–v6`), CharPad `.ctm` (`v4–v9`), and Koala (`.koa`, `.kla`). Import images (including PETSCII), TrueType/OpenType fonts, and raw/PRG/Atari `.fnt` binaries. Rip C64/C128 **VICE `.vsf` snapshots** in the **VICE Snapshot Studio** with a 64 KiB RAM Map, Screen-Anchored map discovery, non-destructive crop, multi-bank import, and merge-into-project.
- **Export**: Write RAW (`.bin`), PRG (`.prg`), 6502 Assembly (64tass, KickAssembler, ca65, ACME, DASM), ISO C17 (`.c`), and PNG. Export shared banks, per-room color tables, materials, tile tags, entities, and kerning tables.
- **Build automation**: Run row-major, column-major, room-sliced, RLE-compressed, or single-file bundled exports from the GUI, External Commands (`F5`), or headless `vchar64-cli`.
- **Bundled examples**: Explore 30+ `.vchar64proj` projects in [`examples/`](examples/). The collection includes authentic C64 game worlds (*Bruce Lee*, *Maniac Mansion*, *Antiriad*, *Cauldron II*, *H.E.R.O.*, *Commando*, *Zak McKracken*, *Impossible Mission*, *Rick Dangerous*, *Boulder Dash*). It also includes classic fonts and feature demos.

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
