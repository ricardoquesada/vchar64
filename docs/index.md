---
icon: material/home
description: Multiplatform Commodore 64 and classic 8-bit charset, tileset, bitmap, map, material, terrain, entity, animation, and hardware sprite editor.
hide:
  - navigation
---

# VChar64

![VChar64 Logo](assets/logo.png){ width="160" }

/// caption
Create Commodore 64, Commodore 128, Atari 8-bit, C16/Plus4, and ZX Spectrum charsets, tilesets, maps, materials, terrains, entities, animations, and hardware sprites.
///

[:material-download: Install & Build](install.md){ .md-button .md-button--primary }
[:material-compass-outline: Guided Tutorial](tutorial.md){ .md-button }
[:material-keyboard-outline: Keyboard Shortcuts](keyboard_shortcuts.md){ .md-button }

VChar64 is a multiplatform graphics editor built for classic 8-bit video hardware. You edit characters, tiles, multi-screen maps, collision materials, autotiled terrains, entities, animations, and 64-byte hardware sprites in one project.

Export assets to 6502 assemblers, C compilers, Koala, Art Studio, or CharPad CTM9. You can also stream live previews into VICE or real Commodore 64 hardware.

---

## Which Feature Should You Use?

VChar64 separates visual artwork, level building, collision rules, and gameplay objects into focused layers. Use this table to pick the right tool for your task:

| Feature | What It Stores | Typical C64 Game Use Cases | Guide |
| :--- | :--- | :--- | :--- |
| **Materials (`M`)** | 4-bit ID (`0–15`) on each **character** (`256` bytes total). | Wall collision, one-way platforms, deadly spikes, water, climbable ladders, destructible blocks. | [Materials & Collision Vision](materials.md) |
| **Terrains (`A`)** | Autotiling rules (`16` patterns) for **editor painting** (writes normal tiles to your map). | Fast painting of connected dungeon walls, brick mazes, pipes, roads, cliffs, and shorelines. | [Terrains & Autotiling](terrains.md) |
| **Entities (`N`)** | Grid-aligned `(x, y, typeId, p0..p3)` **spawn records** on a separate layer. | Player start position, enemy patrol points, pickups, treasure chests, switches, door destinations. | [Entities & Trigger Zones](entities.md) |
| **Trigger Zones (`N`)** | Rectangular `(x, y, w, h, tag)` **regions** on the entity layer. | Boss arena locks, ambush triggers, screen exits, safe zones, camera scroll limits, secret areas. | [Entities & Trigger Zones](entities.md) |
| **Hardware Sprites** | `24×21` Hi-Res or `12×21` Multicolor **64-byte VIC-II sprite bitmaps** and animations. | Player characters, enemies, bullets, HUD icons, Hi-Res outlines over Multicolor bodies, entity previews on maps. | [Hardware Sprites](sprites.md) |
| **Animations (`P`)** | PAL (`50 Hz`) / NTSC (`60 Hz`) tile sequences and 8-byte charset pixel cycles. | Flickering torches, bubbling lava, waterfalls, conveyor belts, parallax starfields. | [Animations & Live Previews](animations_and_preview.md) |

---

## Workspace Highlights

Inspect charset editing, TrueType font import, level maps, collision overlays, autotiling, entities, hardware sprites, and PAL CRT preview in one window:

=== "Charset Editing"

    Edit `8×8` characters and multi-character demoscene fonts pixel by pixel in **Charset Design** layout (`View -> Layouts -> Charset Design`).

    ![VChar64 Charset Design Layout](assets/screenshot_charset_editing.png)

    /// caption
    Charset Design layout editing [`examples/font_subchrist_chrome_2x2.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_subchrist_chrome_2x2.vchar64proj) with the multicolor `A` glyph zoomed in Tile Inspector.
    ///

=== "TrueType Fonts"

    Convert system or external `.ttf` and `.otf` fonts into C64 charsets, tiles, specimen grids, and optical kerning tables (`File -> Import TrueType Font...`).

    ![TrueType Font Import Dialog](assets/screenshot_import_ttf.png){ loading=lazy }

    /// caption
    TrueType Font Importer generating [`examples/demo_ttf_proportional_font.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_ttf_proportional_font.vchar64proj) as a `2×2` Hi-Res alphanumeric font with live kerned preview.
    ///

=== "Main Workspace"

    Edit the Map, Tile Inspector, Tileset, Charset, and VIC-II Color Palette side by side with an interactive minimap and dockable layouts.

    ![VChar64 Main Workspace](assets/screenshot_workspace.png){ loading=lazy }

    /// caption
    Main workspace editing [`examples/demo_commando_l1_complete.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_commando_l1_complete.vchar64proj) with Tile Inspector, Map canvas, Minimap, Tileset, Charset, and Colors dock.
    ///

=== "Materials & Vision"

    Assign 4-bit collision IDs (`0–15`) to characters. Press ++m++ to inspect color-coded `Solid`, `Platform`, `Hazard`, `Water`, and `Ladder` overlays across Map, Tileset, and Charset.

    ![Material Vision Overlay](assets/screenshot_material_vision.png){ loading=lazy }

    /// caption
    Material Vision (++m++) highlighting character collision zones in [`examples/demo_commando_l1_complete.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_commando_l1_complete.vchar64proj).
    ///

=== "Terrains & Autotiling"

    Define 4-bit Edge (`NESW`) or Corner (`Wang`) terrain sets. Paint connected dungeon walls, roads, and shorelines with one brush (++a++).

    ![Terrain Autotiling on Map](assets/screenshot_terrain_painted.png){ loading=lazy }

    /// caption
    Terrain Brush (++a++) painting connected 16-pattern stone walls in [`examples/demo_dungeon_terrains.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_dungeon_terrains.vchar64proj).
    ///

=== "Entities & Trigger Zones"

    Place 8-bit spawn records and rectangular Trigger Zones (++n++) over your level map. Link any Entity Type to a hardware sprite for live map previews.

    ![Entities and Trigger Zones on Map](assets/screenshot_entities_sprites.png){ loading=lazy }

    /// caption
    Entity Mode (++n++) showing linked hardware sprites, the `Archway Ambush` Trigger Zone, and Flexi-Grid rooms in [`examples/demo_commando_l1_complete.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_commando_l1_complete.vchar64proj).
    ///

=== "Hardware Sprite Editor"

    Paint 64-byte aligned `24×21` Hi-Res and `12×21` Multicolor sprites with `$D025`, `$D026`, and `$D027+n` colors. Combine Hi-Res outlines with Multicolor bodies and preview animations.

    ![C64 Hardware Sprite Editor](assets/screenshot_sprite_editor.png){ loading=lazy }

    /// caption
    C64 Hardware Sprite Editor editing the Multicolor Hero and Hi-Res Outline overlay from [`examples/demo_commando_l1_complete.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_commando_l1_complete.vchar64proj).
    ///

=== "CRT / PAL Preview"

    Preview PAL horizontal chroma bleed and scanlines on your map before you test on a real television or emulator.

    ![CRT PAL Chroma Preview](assets/screenshot_crt_preview.png){ loading=lazy }

    /// caption
    CRT / PAL Chroma Preview (`View -> CRT / PAL Preview`) active on [`examples/demo_commando_l1_complete.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_commando_l1_complete.vchar64proj).
    ///

---

## Core Capabilities

| Feature | What It Does |
| :--- | :--- |
| :material-grid: **5 VIC-II Video Modes** | Edit Text Hi-Res, Text Multicolor, Extended Color Mode (`ECM`), Bitmap Hi-Res, and Bitmap Multicolor (up to `4,096` unique `8×8` cells). |
| :material-layers-triple-outline: **Materials & Material Vision** | Assign 4-bit collision IDs (`0–15`) per character, toggle Material Vision (++m++), and export `MAT_<NAME>` ASM/C constants. |
| :material-wall: **4-Bit Edge & Corner Terrains** | Tag tiles with 4-bit `NESW` edges or `NW/NE/SW/SE` corners and paint connected walls, rivers, and roads (++a++). |
| :material-map-marker-radius: **8-Bit Entities, Zones & Rooms** | Define compact 8-bit Entity types (up to 4 byte parameters), draw Trigger Zones (++shift++ + drag), overlay Flexi-Grid rooms, and export sorted tables. |
| :material-space-invaders: **C64 Hardware Sprite Editor** | Draw `24×21` Hi-Res and `12×21` Multicolor 64-byte aligned sprites with `$D025`/`$D026` colors, Hi-Res overlays, and sprite animations. |
| :material-play-box-multiple: **Tile & Charset Animations** | Build PAL `50 Hz` or NTSC `60 Hz` tile sequences and zero-extra-char charset pixel cycles with live playback (++p++). |
| :material-memory: **Advanced VICE Snapshot Ripper** | Rip charsets, maps, `1×1..4×4` tile tables, custom Color RAM, `40×25` bitmaps, hardware sprites, and sprite entities from `.vsf` snapshots. |
| :material-chip: **Hardware Profiles & Key Maps** | Switch between C64 VIC-II, Atari 8-bit ANTIC/GTIA, C16/Plus4 TED, C128 VDC, and ZX Spectrum, plus 7 Text Mode Key Map presets and `.kmp` files. |
| :material-console: **Multi-Dialect Export & CLI** | Export to 64tass, KickAssembler, ca65, ACME, DASM, ISO C17, JSON, Koala, Art Studio, and CTM9 via GUI, External Commands (++f5++), or `vchar64-cli`. |

---

## Typical Game Asset Workflow

```mermaid
flowchart LR
    Art["`**1. Draw or Rip**
    Charset · Tiles · Fonts
    Images · VICE .vsf`"] --> World["`**2. Build Levels**
    Stamps · Terrains (A)
    Materials (M) · Flexi-Grid`"]
    World --> Actors["`**3. Animate & Populate**
    Animations (P) · Sprites
    Entities & Zones (N)`"]
    Actors --> Ship["`**4. Preview & Export**
    VICE Monitor · CRT
    ASM/C/PRG · vchar64-cli`"]
```

Follow the [Guided Tutorial](tutorial.md) for a 10-minute walkthrough, or read [Materials](materials.md), [Terrains](terrains.md), [Entities & Trigger Zones](entities.md), and [Hardware Sprites](sprites.md).

---

## Example Projects in This Guide

Every example shown in this documentation ships inside the repository's `examples/` folder. Open any `.vchar64proj` file in VChar64 to inspect or modify it live:

| Project File | What It Demonstrates | Guide Section |
| :--- | :--- | :--- |
| [`font_subchrist_chrome_2x2.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_subchrist_chrome_2x2.vchar64proj) | Classic C64 multicolor `2×2` demoscene font and Charset Design workflow. | [Charset Editing](workspace.md#charset-editing-vchar64s-core-workflow) |
| [`game_hero_ecm.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_hero_ecm.vchar64proj) | Classic `1×1` (`8×8`) Extended Color Mode (`ECM`) charset with 4 background banks. | [Charset Editing](workspace.md#charset-editing-vchar64s-core-workflow) |
| [`game_commando_l1.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_commando_l1.vchar64proj) | Clean starting Commando Level 1 map (`40×200` multicolor) for the tutorial. | [Guided Tutorial](tutorial.md) |
| [`demo_commando_l1_complete.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_commando_l1_complete.vchar64proj) | Complete showcase with Materials, Hardware Sprites, Entities, Trigger Zone, Animations, and Flexi-Grid. | [Materials](materials.md), [Entities](entities.md), [Sprites](sprites.md), [Animations](animations_and_preview.md) |
| [`demo_dungeon_terrains.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_dungeon_terrains.vchar64proj) | 16-pattern Edge 4-bit (`NESW`) Stone Wall terrain set and autotiled dungeon fortress. | [Terrains & Autotiling](terrains.md) |
| [`demo_ttf_proportional_font.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_ttf_proportional_font.vchar64proj) | TrueType imported `2×2` Hi-Res alphanumeric font with 383 optical kerning pairs. | [TrueType Fonts & Kerning](import_and_ripper.md#import-truetype-fonts-and-font-kerning) |
| [`demo_vice_snapshot_rip.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_vice_snapshot_rip.vchar64proj) | Ripped VICE snapshot containing Charset, Screen RAM, 4 active VIC sprites, and linked entities. | [VICE Snapshot Ripper](import_and_ripper.md#the-upgraded-vice-snapshot-ripper-vsf) |
| [`demo_atari_antic_profile.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_atari_antic_profile.vchar64proj) | Atari 8-bit ANTIC/GTIA hardware profile with Atari internal Key Map and `1×1` font. | [Hardware Profiles & Key Maps](hardware_and_keymaps.md) |

---

## Community & Support

- **Discord:** Join the discussion on [Discord](https://discord.gg/r5aMn6Cw5q).
- **GitHub Issues:** Report bugs or request features on [GitHub Issues](https://github.com/ricardoquesada/vchar64/issues).
