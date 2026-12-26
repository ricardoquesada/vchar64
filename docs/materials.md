---
icon: material/layers-triple-outline
description: Assign 4-bit C64 character collision and material IDs (0-15), inspect maps with Material Vision, and export MAT_* ASM/C constants.
---

# Materials & Collision Vision

In Commodore 64 games, level collision usually indexes a **4-bit material table by character code** (`0..255`). Each character glyph stores a material ID from `0` to `15`. Your 6502 game loop can test whether the player hit a solid wall, water, ladder, or spike in two instructions.

VChar64 stores a `0–15` material ID on every character glyph. You can assign custom names and colors, inspect levels live with **Material Vision**, and export `MAT_<NAME>` constants automatically.

---

## Use Cases: When to Use Materials

Materials attach gameplay physics directly to **character glyphs** (max `256` bytes for the whole charset). Use Materials when every occurrence of a character shares the same physical behavior:

| C64 Game Genre | Example Material IDs (`0–15`) | How the Game Uses Them |
| :--- | :--- | :--- |
| **Platformer** | `0: Air`, `1: Solid`, `2: Platform` (one-way), `3: Hazard` (spikes), `5: Ladder` | Checks the character under the player's feet to stand, climb, or take damage. |
| **Top-Down Action / RPG** | `0: Walkable`, `1: Wall`, `4: Water`, `6: Bridge`, `7: Tall Grass`, `8: Ice` | Blocks movement into walls and water, triggers random encounters on grass, or slides on ice. |
| **Shoot-'em-Up (Shmup)** | `0: Sky`, `1: Ground`, `2: Destructible`, `3: Wall` | Stops player ships against canyon walls while allowing bullets to destroy turrets or bricks. |
| **Puzzle / Maze** | `0: Floor`, `1: Wall`, `2: Pushable`, `3: Goal`, `4: Pit` | Tests tile-to-tile movement rules with a single table lookup (`LDA materials,X`). |

!!! info "Materials vs. Tile Tags vs. Entities"
    - **Materials (`0–15`, per character)** define **static physics** shared by every instance of a glyph (`Solid`, `Water`, `Hazard`).
    - **Tile Tags (`0–255`, per tile)** attach an extra byte to a whole multi-char tile (for example, terrain footstep sound ID or tile category).
    - **Entities** define **dynamic actors and spawns** at specific `(x, y)` coordinates (enemies, pickups, doors). See [Entities & Trigger Zones](entities.md).

---

## Step-by-Step: How to Use Materials

### 1. Define or Customize Your 16 Material IDs

VChar64 provides five defaults (`1: Solid`, `2: Platform`, `3: Hazard`, `4: Water`, `5: Ladder`). ID `0` stays transparent (`Air / None`) so empty background cells stay uncluttered.

To rename materials, change overlay colors, load genre presets, or bulk-paint materials across your charset:

1. Click the **`...`** button beside the **Material:** dropdown in the **Charset** toolbar (or select **`Map -> Edit Materials...`**).
2. Edit any material's **Name** (`0–15`, up to 32 ASCII characters), click its **Color** swatch to choose a Material Vision tint, or pick a starter set from **Presets** (*Platformer*, *Top-Down RPG / Fortress*, or *Shoot-'em-Up*).
3. Check the **Export Constant** column as it updates live (for example, `"Bridge"` becomes `MAT_BRIDGE`, with warnings if two IDs collide) alongside each material's live assigned **Chars** count.
4. Click any material ID (`0..15`) on the left to select it as your brush, then **Left-click or drag** across the **Charset Material Painter** on the right to bulk-paint characters (**Right-click or drag** clears back to `0: Air`). Check **Isolate selected material** to audit all glyphs using that ID.
5. Click **OK** to save definitions and painted character assignments in one undoable step (++ctrl+z++).

![Material Editor Dialog](assets/screenshot_material_dialog.png)

/// caption
Material Editor (`Map -> Edit Materials...`) mapping 4-bit IDs `0–15` to colors, names, live `MAT_*` constants, and an interactive `16×16` Charset Material Painter in [`examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj).
///

### 2. Assign Materials to Characters

1. Click a character glyph in the **Charset** dock (bottom-right).
2. Open the **Material:** dropdown in the **Charset** toolbar (`0: (Air)`, `1: Solid`, `2: Platform`, …). Each row shows its color swatch and name.
3. Select the material ID for that glyph. Every tile and map cell using that character inherits its material immediately.

!!! tip "Why store materials per character instead of per map cell?"
    Storing collision per map cell doubles level RAM on a 64 KiB Commodore 64. Storing a 4-bit material per character uses at most `256` bytes (or `128` bytes nibble-packed) for the whole game. This matches CharPad's `CHARMATRS` format and survives `.ctm` import and export losslessly.

### 3. Inspect Your Level with Material Vision (++m++)

Press ++m++ (or click the **eye icon** on the Map toolbar, or select `View -> Material Vision`) to toggle **Material Vision**:

- Semi-transparent color overlays and numeric IDs (`1`, `2`, `3`, `4`…) appear across **Map**, **Tileset**, and **Charset** simultaneously.
- Characters with material `0` (`Air`) stay transparent so walkable space stays clear.
- Hover over any map cell to read its tile index, tile tag, and color in the status bar.

![Material Vision Overlay](assets/screenshot_material_vision.png)

/// caption
Material Vision (++m++) active across Map, Tileset, and Charset in [`examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj) with `Material: 1: Solid` selected.
///

---

## Export and Use Materials in 6502 ASM or C

1. Open `File -> Export...` (++ctrl+e++).
2. Check **Char Materials** (default PRG address `$5400`).
3. Choose **ASM** (`64tass`, `KickAssembler`, `ca65`, `ACME`, or `DASM`), **C**, **RAW**, or **PRG**.

When any material has a name, VChar64 writes `MAT_<NAME>` constants above the 256-byte lookup table:

=== "6502 Assembly (64tass)"

    ```asm
    ; Material IDs
    MAT_SOLID = $01
    MAT_PLATFORM = $02
    MAT_HAZARD = $03
    MAT_WATER = $04
    MAT_LADDER = $05

    materials
    .byte $00,$01,$00,$01,$04,$05,$01,$04	; 0
    ; ... 256 bytes total (1 byte per character code)
    MATERIALS_COUNT = 256
    ```

    Check collision at a screen cell in 6502 assembly:

    ```asm
    ; X holds the character screen code under the player
    lda materials,x
    cmp #MAT_SOLID
    beq hit_wall
    cmp #MAT_HAZARD
    beq player_hurt
    ```

=== "ISO C17 (cc65 / oscar64 / clang-mos)"

    ```c
    #include <stdint.h>

    #define MAT_SOLID    1U
    #define MAT_PLATFORM 2U
    #define MAT_HAZARD   3U
    #define MAT_WATER    4U
    #define MAT_LADDER   5U

    const uint8_t materials[256] = {
        0x00, 0x01, 0x00, 0x01, 0x04, 0x05, 0x01, 0x04,
        /* ... */
    };
    ```

    ```c
    uint8_t mat = materials[screen_ram[offset]];
    if (mat == MAT_SOLID) {
        stop_player();
    } else if (mat == MAT_HAZARD) {
        damage_player();
    }
    ```
