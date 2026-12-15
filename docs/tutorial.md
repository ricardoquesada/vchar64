---
icon: material/compass-outline
description: Hands-on walkthrough covering Materials, Terrains, Entities, Animations, and Exporting in VChar64.
---

# Guided Tutorial

This tutorial guides you through VChar64 using [`examples/game_commando_l1.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_commando_l1.vchar64proj) as your starting file. To inspect the finished result directly, open [`examples/demo_commando_l1_complete.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_commando_l1_complete.vchar64proj) or [`examples/demo_dungeon_terrains.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_dungeon_terrains.vchar64proj).

---

## 1. Open a Sample Project

1. Start VChar64.
2. Select `File -> Open` (++ctrl+o++).
3. Open [`examples/game_commando_l1.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_commando_l1.vchar64proj) (a `40×200` Commodore 64 Multicolor level map).
4. Inspect the five workspace panels:
    - **Map** (center): Active level canvas with pan, zoom, and corner minimap.
    - **Tile Inspector** (left): Magnified pixel editor for the active tile.
    - **Colors** (right): VIC-II pens (`Background`, `Foreground`, `MC1`, `MC2`, `BG3`), 16-color palette, and video modes.
    - **Tileset** (bottom-left): Project tiles (`1×1` up to `32×32` characters).
    - **Charset** (bottom-right): Raw `8×8` character glyphs.

![VChar64 Main Workspace](assets/screenshot_workspace.png)

/// caption
Commando Level 1 open in the default Map Editing layout ([`examples/demo_commando_l1_complete.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_commando_l1_complete.vchar64proj)).
///

---

## 2. Assign Collision Materials and Toggle Material Vision

In C64 games, collision code indexes a 256-byte table by character screen code (`LDA materials,X`). VChar64 lets you edit and inspect that table visually.

1. Click a solid wall or rock glyph in the **Charset** dock (bottom-right).
2. In the **Charset** toolbar, open the **Material:** dropdown and select **`1: Solid`** (red swatch).
3. Select a water or trench glyph and assign **`4: Water`** or **`3: Hazard`**.
4. Click the `...` button beside **Material:** (or select `Colors -> Edit Material Definitions...`) to rename IDs `0–15` and change overlay colors.
5. Press ++m++ (or click the eye icon on the Map toolbar) to toggle **Material Vision**. Color overlays appear on **Map**, **Tileset**, and **Charset** at once.

![Material Vision Overlay](assets/screenshot_material_vision.png)

/// caption
Material Vision (++m++) showing `1: Solid` (red), `3: Hazard` (magenta), `4: Water` (blue), and `5: Ladder` (green) in [`examples/demo_commando_l1_complete.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_commando_l1_complete.vchar64proj).
///

Read [Materials & Collision Vision](materials.md) for use cases and ASM/C code examples.

---

## 3. Configure an Autotiling Terrain Set

Terrain Sets let you paint connected walls, pipes, or roads without picking corners and T-junctions manually.

1. Press ++a++ (or click the **Terrain** icon on the Map toolbar).
2. In the **contextual Terrain bar** below the Map toolbar, click **Edit Terrain Sets...** (or select `Map -> Edit Terrain Sets...`).
3. Click **`+ Edge 4-bit`** to create an edge-connected set for walls, roads, or pipes.
4. Select **`1: Stone Wall`** on the left. Tag tiles on the right-hand grid:
    - **Left-click near a tile's N, E, S, or W edge** to toggle a connection on that side.
    - **Left-click the center** of an isolated single-tile pillar (`0000`).
    - **Right-click** a tile to clear its tag.
5. Set `Erase Tile` to your empty floor tile index (shown in the top-left badge of each tile).
6. Click **OK**.

![Terrain Editor Dialog](assets/screenshot_terrain_editor.png)

/// caption
Tagging N, E, S, and W edges in the Terrain Editor to cover all 16 wall patterns in [`examples/demo_dungeon_terrains.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_dungeon_terrains.vchar64proj).
///

7. On the Map canvas, select your terrain in the contextual **Terrain:** dropdown.
8. **Left-click or drag** to paint connected walls. **Right-click or drag** to delete walls back to the floor tile while neighbors reconnect automatically.

![Autotiled Dungeon Map](assets/screenshot_terrain_painted.png)

/// caption
Connected stone rooms painted with Terrain Brush (++a++) in [`examples/demo_dungeon_terrains.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_dungeon_terrains.vchar64proj).
///

Read [Terrains & Autotiling](terrains.md) for Edge vs. Corner (`Wang`) use cases and partial-set rules.

---

## 4. Place Entities and Trigger Zones

Now place game entities and a Trigger Zone on your map.

1. Press ++n++ (or click the **Entities** pin icon on the Map toolbar) to enter **Entity Mode**.
2. In the contextual Entity bar below the Map toolbar, click **Edit Entities...** (or select `Map -> Edit Entities & Trigger Zones...`).
3. Click **Presets** to create `Player`, `Enemy`, `Item`, and `Door`, then click **OK**.
4. On the Map canvas:
    - **Left-click** a tile cell to place the active entity.
    - **Shift + Drag** across cells to create a rectangular **Trigger Zone** (such as an ambush area or door exit).
    - **Right-click** an entity or zone to delete it.

![Entities and Trigger Zones on Map](assets/screenshot_entities_sprites.png)

/// caption
Placed Entities inside the `Archway Ambush (#1)` Trigger Zone in [`examples/demo_commando_l1_complete.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_commando_l1_complete.vchar64proj).
///

Read [Entities & Trigger Zones](entities.md) for complete use cases and data formats.

---

## 5. Add Animations and Export Your Assets

1. Open `Map -> Edit Animations...` to add PAL (`50 Hz`) or NTSC (`60 Hz`) tile animations or charset pixel cycles.
2. Press ++p++ to preview animations live on the map without changing your source tiles or charset.
3. Press ++ctrl+e++ (`File -> Export...`) to export Charset, Map, Colors, Materials (`MAT_*`), Tile Tags, and Entities (`ENT_*`).
4. Pick **RAW**, **PRG**, **6502 ASM** (`64tass`, `KickAssembler`, `ca65`, `ACME`, `DASM`), or **ISO C17**.
5. Automate builds with `vchar64-cli` and **External Commands** (++f5++).

Read [Export, Assemblers & CLI](export_and_cli.md) to connect VChar64 to your Makefile or assembler build script.
