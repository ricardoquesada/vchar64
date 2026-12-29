# VChar64

[![discord](https://img.shields.io/discord/775177861665521725.svg)](https://discord.gg/r5aMn6Cw5q)
[![CI](https://github.com/ricardoquesada/vchar64/actions/workflows/ci.yml/badge.svg)](https://github.com/ricardoquesada/vchar64/actions/workflows/ci.yml)
[![GitHub release (latest by date)](https://img.shields.io/github/v/release/ricardoquesada/vchar64)](https://github.com/ricardoquesada/vchar64/releases)

![VChar64 screenshot](docs/vchar64_screenshot.png)

![Bruce Lee — 20-room Room Grid and 3 Charset Banks](docs/assets/screenshot_room_grid.png)

*Bruce Lee (`5×4` Room Grid, per-room palettes, 3 Charset Banks)*

![Maniac Mansion — 52 maps and 52 Charset Banks](docs/assets/screenshot_multimap.png)

*Maniac Mansion (52 named maps, 52 Charset Banks)*

## About

VChar64 is a multiplatform graphics editor for Commodore 64 and classic 8-bit computers (Linux, macOS, Windows). It edits charsets, tilesets, bitmaps, maps, fonts, materials, terrains, entities, and animations.

I built VChar64 for my own C64 projects. Send pull requests, bug reports, or ideas on GitHub.

## Features

- **Video modes & profiles**: 5 VIC-II modes (Hi-Res, Multicolor, ECM, Bitmap Hi-Res/Multicolor) plus Atari 8-bit, C16/Plus4, C128 VDC, and ZX Spectrum profiles.
- **Colors & palettes**: Global, Per Tile, Per Map Cell (`$D800`), and Per Char colors. Includes Colodore, Pepto, VICE, CCS64, Frodo, Grayscale, luminance sorting, and `.vpl` files.
- **Tiles & Charset Banks**: Edit `1×1` to `32×32` tiles (Formulaic or Arbitrary) across up to `64` shared Charset/Tileset Banks, each with its own VIC-II mode (Text or Bitmap), foreground color mode, and tile size.
- **Maps & Room Grid**: Store up to `255` named maps per project with per-map and per-room palettes, Room Grid overlays, stamps, and 7 Key Maps.
- **Level layers**: Paint 4-bit character **Materials** (`M`), 4-bit Edge/Corner **Terrains** (`A`), and 8-bit **Entities & Trigger Zones** (`N`).
- **Animations & live previews**: Author PAL (`50 Hz`) and NTSC (`60 Hz`) tile and charset animations (`P`), preview PAL CRT scanlines, or stream to a C64 over TCP/IP ([server](server/README.md)).
- **Fonts & optimizer**: Import `.ttf`/`.otf` fonts with pixel or 8-pixel kerning tables, and delete duplicate or unused characters and tiles.
- **Imports & VICE Ripper**: Open `.vchar64proj`, CharPad `.ctm` (`v4–v9`), Koala (`.koa`/`.kla`), images/PETSCII, raw/PRG/Atari `.fnt`, and C64/C128 VICE `.vsf` snapshots.
- **Exports & CLI**: Export RAW, PRG, 6502 ASM (`64tass`, `KickAssembler`, `ca65`, `ACME`, `DASM`), ISO C17, and PNG via GUI, External Commands (`F5`), or `vchar64-cli`.

## Download

Download pre-built binaries for Linux, macOS, and Windows from [GitHub Releases](https://github.com/ricardoquesada/vchar64/releases).

## Build from Source

Requires **Qt 6.8+**, **CMake 3.16+**, and a **C++20** compiler:

```bash
git clone https://github.com/ricardoquesada/vchar64.git
cd vchar64
cmake -B build
cmake --build build --parallel
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure
```

See [docs/install.md](docs/install.md) for Qt setup, sanitizer builds, Qt Creator steps, and local MkDocs builds.

## Documentation & Examples

- **User Guide**: <https://retro.moe/vchar64/>
- **Examples Gallery**: <https://retro.moe/vchar64/examples/> ([`examples/`](examples/))

## License

[Apache v2](http://www.apache.org/licenses/LICENSE-2.0)
