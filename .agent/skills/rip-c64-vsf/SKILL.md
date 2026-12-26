---
name: rip-c64-vsf
description: >-
  Rips Commodore 64 charsets, tilesets, palettes, and level maps from VICE
  snapshot (.vsf) files into VChar64 v6 .vchar64proj projects and adds
  regression tests. Use when the user asks to extract, rip, or convert C64 game
  levels, maps, charsets, tilesets, or Room Grid worlds from a .vsf file.
  Don't use for non-VICE binary/CTM imports or unrelated C++ feature work.
---

# Rip C64 VICE Snapshot (`.vsf`) Skill

Extracts authentic Commodore 64 charsets, tilesets, palettes, and full level
maps from a VICE snapshot (`.vsf`) into one or more VChar64 v6 `.vchar64proj`
files under `examples/` and registers headless load tests.

## 1. Probe the Snapshot First

Never guess VIC-II registers, memory layout, or whether a game is single-load.
Run the bundled probe script first:

```bash
./.agent/skills/rip-c64-vsf/scripts/vsf_probe.py <path/to/game.vsf> --render /tmp/probe_live.png
```

Then visually inspect `/tmp/probe_live.png` with `read_file` to verify the live
screen, active charset, HUD vs. playfield boundaries, and VIC-II graphics mode.

Use `--disasm <start_hex> <end_hex>` on the same script to disassemble IRQ,
palette, scroller, and room-loader routines without rewriting a 6502
disassembler:

```bash
./.agent/skills/rip-c64-vsf/scripts/vsf_probe.py <path/to/game.vsf> --disasm 1030 1140
```

## 2. Run the Feasibility Gate (Stop & Ask When Needed)

Before writing a decoder, check these four architectural gates:

1. **Disk Multi-Load (`JSR $FFD5` or external loader):** If only one level
   resides in 64 KB RAM (for example, *Goonies*), stop and report what is
   present rather than fabricating missing stages.
2. **100% Procedural / Non-Tilemap World:** If the game synthesizes terrain via
   PRNG into a rolling ring buffer or draws procedural 3D trapezoids with no
   stored level tables (for example, *Friday the 13th*, *Blue Max*), stop,
   report the disassembly evidence, and offer to skip or rip only the charset
   and live screen.
3. **Per-Room Full-Screen Bitmap Slideshow (No Shared Charset/Tileset):** If
   every room or screen is stored as an independent full-screen VIC-II bitmap
   (Koala-style painting with hundreds of one-off 8×8 cells per screen and no
   reusable charset or tilemap, for example *Leisure Suit Larry* C64 EasyFlash
   port), stop, report the room/bitmap architecture, and ask the user whether
   to skip — VChar64 examples should showcase reusable charsets, tilesets, and
   tilemaps rather than standalone bitmap slideshows.
4. **Multi-Charset Worlds vs. Runtime-Patched Single Charset:**
   Always honor the game's **original C64 hardware graphics mode**
   (`CHARACTER_MODE_MULTICOLOR`, `CHARACTER_MODE_HI_RES`, `CHARACTER_MODE_ECM`,
   `CHARACTER_MODE_BITMAP_MULTICOLOR`, `CHARACTER_MODE_BITMAP_HIRES`). **Never
   promote a Character Mode game to `CHARACTER_MODE_BITMAP_MULTICOLOR`.**
   - **Multiple charsets across rooms in one world** (for example, *Bruce Lee*,
     where some rooms use one charset and other rooms use a different charset):
     **stop, report the multi-charset architecture, and ask the user** whether
     to skip, rip a single-charset subset of rooms in native Character Mode
     (for example, *Henry's House* Room 1), or split into separate per-charset
     projects. Do **not** promote to Bitmap Multicolor without explicit user
     approval.
   - **Single charset patched at runtime** (for example, *Super Mario Bros. 64*
     or *Bubble Bobble*): allowed as long as each output `.vchar64proj` stays
     in the original native Character Mode (`<= 256` chars — splitting into
     clean native parts if needed, or per-level files as in *Wonder Boy* and
     *Commando*). If a game cannot stay in its original hardware mode, stop and
     ask the user before doing anything else.

## 3. Reverse-Engineer the Engine Pipeline

Follow the code, not assumptions. Trace all four subsystems from RAM (see
[references/c64_engine_patterns.md](./references/c64_engine_patterns.md) for
common C64 engine archetypes):

1. **Master vs. Live Charset:** Check whether live VIC-II charset RAM is
   mutated for HUD digits, craters, or animated tiles, and look for an untouched
   master copy (for example, *1943* copies `$3000 -> $4000`; *Blue Max* copies
   `$3000 -> $2000`). Also check for per-room or per-area char-patching tables
   (*Cauldron II* `$B5A7`, *Super Mario Bros. 64* `$B3CB`/`$B40B`).
2. **Palette & Color RAM Pipeline:** Trace every write to `$D021`–`$D024` and
   `$D800–$DBFF`. Watch for:
   - Global single-color fills (*Commando*, *Boulder Dash*).
   - Per-char color tables (`FOREGROUND_COLOR_PER_CHAR_DEF`, *Giana Sisters*,
     *Wonder Boy*).
   - Parallel per-cell Color RAM (*1943* `ColorAddr = CharAddr + $4B64`).
   - Mid-level register flips (*1943* `$D022` Carrier `$0F` vs. Islands `$07`;
     *Wonder Boy* col-256 `AND #$7F -> AND #$FF`; *SMB64* col-6 Night `$0744`).
   - Bank-out of ROM/I/O (`STA $01` with `$30`/`$E0`) hiding map or color data
     under `$D000–$FFFF`.
3. **Map / Room / Metatile Decoder:** Identify exact dimensions, row/column
   ordering (vertical shooters often store rows south-to-north and must be
   reversed so north is at top), and metatile layout (`1×1`, `2×2`, `4×4`).
   When a game has dozens of procedural object handlers (for example, *Super
   Mario Bros. 64* `AreaParserCore`), execute the game's actual 6502 routine in
   a small Python 6502 runner instead of hand-porting 40 handlers.
4. **Live Viewport Parity Check (Mandatory):** Compare your decoded map and
   colors against live Screen RAM and Color RAM in the `.vsf`. Expect a **100%
   exact match** (or explicitly account for every diff, such as frame-1 falling
   boulders in *Boulder Dash*).

## 4. Choose the Most Hardware-Faithful VChar64 Representation

Always honor the **exact original C64 hardware graphics mode**. Never promote a
Character Mode game to `CHARACTER_MODE_BITMAP_MULTICOLOR`. When a multi-room
world switches between multiple charsets across rooms (like *Bruce Lee*), stop
and ask the user how to proceed (rip a single-charset subset, split by charset,
or skip).

| Game Architecture | VChar64 Mode & Color Mode | Examples |
| :--- | :--- | :--- |
| Native Character Mode (`1` charset `<= 256` chars, static or runtime-patched per stage, with `$D021–$D024` per map or per room) | `CHARACTER_MODE_MULTICOLOR` (or `HI_RES`/`ECM`) + `MCOL` and/or `RCOL` overrides | *Giana Sisters*, *Boulder Dash*, *Commando* L1–L3, *Wonder Boy* Areas 1–4, *Bubble Bobble* Parts 1–2, *H.E.R.O.*, *Pitfall II* (`RCOL`), *1943* (`MCOL`) |
| Native Character Mode with `2×2` metatiles, runtime char patches, and `<= 256` unique `(glyph, color)` pairs | `CHARACTER_MODE_MULTICOLOR` + `TILE_LAYOUT_ARBITRARY` (`2×2`) + `FOREGROUND_COLOR_PER_CHAR_DEF` (`CHCL`) + `MCOL` | *Super Mario Bros. 64* (`230` pairs, `102` `2×2` tiles, `34` maps) |
| Native Bitmap Multicolor (`$D011` `BMM=1`, `$D016` `MCM=1`) with reusable tile/room cells (`<= 4,096` unique 8×8 cells) | `CHARACTER_MODE_BITMAP_MULTICOLOR` + `FOREGROUND_COLOR_PER_CHAR` or `GLOBAL` (+ `RCOL` for per-room `$D021` / registers) | *Zorro* (`RCOL`), *The Goonies* |
| Multi-charset connected world (different rooms use different charsets, like *Bruce Lee*) | **Stop & Ask (Gate #4)** — offer single-charset subset, per-charset split, or skip; never auto-promote to Bitmap Multicolor | *Bruce Lee*, *Antiriad*, *Cauldron II* |

**Room Grid (`ROOM`) Rule:** Enable Room Grid **only** for spatially
connected multi-room worlds (*Montezuma's Revenge*, *Pitfall II*, *Bruce Lee*,
*H.E.R.O.*, *Antiriad*, *Zorro*, *Cauldron II*). Keep Room Grid **OFF** for
discrete screens or scrolling stages (*Henry's House*, *Giana Sisters*,
*Wonder Boy*, *1943*, *Commando*, *Boulder Dash*, *Super Mario Bros. 64*).

## 5. Build, Visually Verify, and Validate `.vchar64proj`

Write temporary generator scripts strictly in `/tmp/` (never inside the repo).
Follow the exact binary layout in
[references/vchar64proj_v6_format.md](./references/vchar64proj_v6_format.md):

1. **Filename Convention:** Name ripped game projects
   `examples/game_<title>_<mode>[_<W>x<H>][_multimap][_room_grid].vchar64proj`:
   - `<mode>`: `charset` (Text Multicolor / Hi-Res), `charset_ecm` (ECM), or
     `bitmap` (Bitmap Multicolor / Hi-Res).
   - `[_<W>x<H>]`: include when using multi-char metatiles (`2x2`, `4x4`, etc.).
   - `[_multimap]`: include when the project contains `> 1` map.
   - `[_room_grid]`: include when `ROOM` Room Grid is enabled.
   - Examples: `game_zorro_world_bitmap_multimap_room_grid.vchar64proj`,
     `game_super_mario_bros_charset_2x2_multimap.vchar64proj`,
     `game_hero_caverns_charset_ecm_multimap_room_grid.vchar64proj`.
2. **Size Budget:** Keep every `.vchar64proj` under **`500 KB`** to pass
   `.pre-commit-config.yaml`'s `check-added-large-files` hook.
3. **CLI Verification:** Run `vchar64-cli` on every generated file:

   ```bash
   ./build/src/vchar64-cli info examples/<project>.vchar64proj
   ./build/src/vchar64-cli export --format raw -o /tmp/verify_exp/out examples/<project>.vchar64proj
   ```

4. **Visual Verification (Mandatory):** Render preview PNGs in `/tmp/` **directly
   from the saved `.vchar64proj` data** covering start, mid-level transitions,
   and distinct biomes/palettes, and inspect them with `read_file`. Fix any
   miscolored tiles, inverted scroll rows, or palette glitches before moving on.

## 6. Add Unit Tests & Clean Up

1. Add a regression test block in
   `TestGuiWorkflows::testBundledDemoExamplesLoadCleanly()` in
   `tests/unit_tests/src/tst_gui_workflows.cpp` (using `edit_file`, never a
   script) asserting mode, foreground color mode, `activeCharCount()`, tile
   layout/size, `getMapCount()`, map names/sizes, key `MCOL`/palette/screen
   colors, and `roomGrid().enabled`.
2. Delete **all** temporary scripts, exports, and PNGs in `/tmp/`.
3. Verify formatting, build, and tests:

   ```bash
   clang-format --dry-run --Werror tests/unit_tests/src/tst_gui_workflows.cpp
   cmake --build build --target tst_gui_workflows --parallel
   QT_QPA_PLATFORM=offscreen ./build/tests/unit_tests/tst_gui_workflows testBundledDemoExamplesLoadCleanly
   ```

4. Check `git status -s` to confirm no scratch files exist in the workspace. Do
   **not** run `git commit` or `git push` unless the user invokes `/commit`.
