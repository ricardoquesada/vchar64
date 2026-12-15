---
icon: material/map-marker-radius
description: Place grid-aligned 8-bit Entities (spawns, enemies, items, doors) and rectangular Trigger Zones on maps, preview linked sprites, and export sorted tables for 6502 ASM or C.
---

# Entities & Trigger Zones

## What Are Entities and Trigger Zones?

A Commodore 64 level consists of two separate things:

1. **The static background map** (walls, floors, trees, rivers — built from characters and tiles).
2. **Dynamic gameplay objects and invisible regions** (where the player starts, where enemies spawn, where pickups sit, and where a boss arena or screen exit activates).

In VChar64, **Entities** and **Trigger Zones** live on a dedicated **Entity Layer** on top of each map. Placing an entity or zone **never overwrites your background map tiles**. Instead, VChar64 exports them as compact 8-bit data tables for your game engine to read at level load or scroll time.

### Two Object Types on the Entity Layer

| Concept | Data Stored | Visual on Map | Typical Examples |
| :--- | :--- | :--- | :--- |
| **Entity** *(point object)* | `(x, y)` tile coordinate, `typeId` (`0..255`), and up to `4` custom byte parameters (`p0..p3`). | Linked **Hardware Sprite** (if set) or a color-coded 2-letter badge (`PL`, `EN`, `IT`). | Player spawn, patrolling soldier, flying bat, ammo crate, treasure chest, key, switch, NPC, door. |
| **Trigger Zone** *(rectangle)* | `(x, y, width, height)` tile rectangle, `8-bit` numeric **Tag** (`0..255`), and ASCII name. | Dashed mint-green rectangle with its name and tag (`BOSS_GATE (#1)`). | Boss arena lock, enemy ambush zone, level exit trigger, camera scroll boundary, safe checkpoint, secret room. |

!!! info "Entities vs. Hardware Sprites vs. Materials"
    - **Entities** store **where objects spawn and their gameplay parameters** (`x`, `y`, `typeId`, `hp`, `speed`, `patrol`). An entity does not require a sprite, and one sprite can serve many entity types.
    - **Hardware Sprites** store the **64-byte VIC-II pixel bitmaps** drawn by the C64 video chip. Linking a sprite to an Entity Type is an optional visual preview on the map. See [Hardware Sprites](sprites.md).
    - **Materials** store **static collision rules on characters** (`Solid`, `Water`, `Hazard`). See [Materials & Collision Vision](materials.md).

---

## Use Cases by C64 Game Genre

Entities and Trigger Zones adapt to every classic 8-bit game architecture:

| Game Genre | Entities (`x, y, typeId, p0..p3`) | Trigger Zones (`x, y, w, h, tag`) | Recommended Export Sort |
| :--- | :--- | :--- | :--- |
| **Horizontal Scroller / Platformer** (*Giana Sisters*, *Turrican*) | `ENT_PLAYER` (`facing`), `ENT_ENEMY` (`patrol_dist`, `speed`), `ENT_COIN` (`value`), `ENT_PLATFORM` (`axis`, `range`). | Checkpoints, boss scroll-lock arenas, instant-death pits, secret bonus warps. | **By X** — stream enemies in as `camera_x` advances right. |
| **Vertical Shoot-'em-Up** (*Commando*, *1942*, *Uridium*) | `ENT_SOLDIER` (`ai_pattern`, `fire_rate`), `ENT_BUNKER` (`hp`), `ENT_AMMO` (`count`). | Ambush wave triggers (`Archway Ambush`), bridge collapse zones, end-of-stage gate. | **By Y** — activate enemies row-by-row as the screen scrolls. |
| **Flip-Screen / Metroidvania** (*Montezuma's Revenge*, *Knight Lore*) | `ENT_BAT` (`speed`, `dir`), `ENT_KEY` (`color_id`), `ENT_DOOR` (`dest_map`, `spawn_id`). | Dark room lighting switches, trap floors, exit portals. | **By Room** — groups entities by your **Flexi-Grid** room size (`R0`, `R1`, `R2`…). |
| **Top-Down RPG / Adventure** (*Ultima*, *Gauntlet*) | `ENT_NPC` (`dialog_id`, `wander`), `ENT_CHEST` (`item_id`, `locked`), `ENT_SPAWNER` (`enemy_type`, `rate`). | Town entrances, shop zones, poison swamp regions, dungeon stairs. | **By Room** or **None**. |

---

## Step-by-Step: How to Use Entities and Trigger Zones

### 1. Enter Entity Mode (++n++)

1. Press ++n++ (or click the **Entities** pin icon on the Map toolbar).
2. The **contextual Entity bar** appears directly below the Map toolbar. It shows:
    - **Entity Type:** dropdown (`0: Player`, `1: Enemy`, `2: Item`, `3: Door`, or your custom types).
    - **Edit Entities & Sprites...** button (opens `Map -> Edit Entities & Trigger Zones...`).
    - Quick interaction hint (`LMB: Place • Shift+Drag: Zone • RMB: Delete`).

### 2. Place Entities and Draw Trigger Zones on the Map

- **Place an Entity**: Pick a type in **Entity Type:** and **Left-click** any map cell. On a blank project, VChar64 seeds four default types (`Player`, `Enemy`, `Item`, `Door`) automatically in one undo step.
- **Replace an Entity**: **Left-click** a cell that already holds an entity to replace it with the active Entity Type and its default parameters.
- **Draw a Trigger Zone**: Hold ++shift++ and **Left-drag** across any rectangular region. Release the mouse to create the zone.
- **Delete an Entity or Zone**: **Right-click** an entity to delete it. Right-clicking an empty cell inside a Trigger Zone deletes that zone.
- **Inspect Under Cursor**: Hover over any placed entity or zone to see its name in the status bar (`Entity: Player | Zone: Archway Ambush`).
- **Toggle Visibility**: Toggle **`View -> Entities & Trigger Zones`** to show or hide the overlay while editing tiles in other modes.

![Entities and Trigger Zones on Map](assets/screenshot_entities_sprites.png)

/// caption
Entity Mode (++n++) in [`examples/demo_commando_l1_complete.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_commando_l1_complete.vchar64proj) showing linked sprites, the `Archway Ambush` Trigger Zone, and Flexi-Grid rooms.
///

### 3. Define Custom Entity Types, Parameters, and Linked Sprites

Click **Edit Entities & Sprites...** in the contextual bar (or select `Map -> Edit Entities & Trigger Zones...`) to open the 3-tab **Entity & Trigger Zone Editor**:

#### Tab 1: Entity Types *(Project-Wide)*

Define up to `256` reusable entity archetypes (`Type ID 0..255`) shared across all maps in your project:

1. Click **Add** (or **Presets** to insert `Player`, `Enemy`, `Item`, `Door`).
2. Set **Type ID** (`0..255`), **Name** (exported as `ENT_<NAME>`), and **Badge Color**.
3. Optionally pick a **Preview Sprite** from your project's Sprite Bank (live thumbnails appear in the dropdown). Set to **None (Badge Only)** to show a compact colored badge instead.
4. Set **Parameters (`0..4`)** to the number of extra `uint8_t` bytes your engine reads for this type.
5. Name each active parameter (for example, `patrol`, `speed`, `dest_map`, `spawn_id`) and set its **Default** byte value (`0..255`).

![Entity and Trigger Zone Editor](assets/screenshot_entity_editor.png)

/// caption
Entity & Trigger Zone Editor configuring Entity Types, live **Preview Sprite** linking, and `uint8_t` parameters in [`examples/demo_commando_l1_complete.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_commando_l1_complete.vchar64proj).
///

#### Tab 2: Placed Entities *(Active Map)*

Fine-tune every entity placed on the current map:

- Select an entity in the list (each row shows `(X, Y)  Name ($ID)`).
- Edit its exact tile **X**, **Y**, **Type ID**, and per-instance parameter bytes.
- Active parameter labels show the custom names from Tab 1 (for example, `patrol (p0):`, `speed (p1):`). Unused parameters beyond `paramCount` appear disabled so you know exactly which bytes VChar64 exports.

#### Tab 3: Trigger Zones *(Active Map)*

Edit every Trigger Zone on the current map:

- Rename zones (for example, `BOSS_GATE`, `EXIT_DOOR`).
- Adjust exact tile coordinates (**X**, **Y**, **Width**, **Height**) and the 8-bit **Tag** (`0..255`).

!!! note "Automatic Map Transform Sync"
    Entities and Trigger Zones stay aligned when you edit your map. Cropping, resizing, flipping horizontally or vertically, and scrolling regions (`Map` menu) move or clamp entities and zones automatically. Each map in a multi-map project owns its own independent entity layer.

---

## Export Entities and Trigger Zones for 6502 ASM, C, or Binary

1. Open `File -> Export As...` (++ctrl+shift+e++) or `File -> Export...` (++ctrl+e++).
2. Check **Entities & Trigger Zones**.
3. Choose an **Entity Sort Order** (`None`, `By X`, `By Y`, or `By Room`).
4. Pick **ASM** (any of 5 dialects), **C**, **RAW**, or **PRG**. You can also export from the command line with `vchar64-cli --sections entities --entity-sort x`.

### Binary / ASM Layout

- On maps `<= 255×255`, VChar64 writes compact 8-bit coordinates: `x, y, typeId, p0..pN` (only the `paramCount` active parameter bytes), ending with `$ff`. Zones write `x, y, w, h, tag`.
- On wide maps (`width > 255` or `height > 255`), VChar64 upgrades coordinates to 16-bit little-endian `.word` values automatically for both entities and trigger zones.

=== "6502 Assembly (64tass)"

    ```asm
    ; Entity Type IDs
    ENT_PLAYER = $00
    ENT_ENEMY = $01
    ENT_ITEM = $02

    entities
    .byte $15, $66, ENT_PLAYER, $00
    .byte $0c, $63, ENT_ENEMY, $02, $01
    .byte $1c, $63, ENT_ENEMY, $01, $00
    .byte $16, $60, ENT_ITEM, $0a
    .byte $ff	; end sentinel
    ENTITIES_COUNT = 4

    entities_zones
    .byte $0e, $5e, $0e, $08, $01	; Archway Ambush
    ENTITIES_ZONES_COUNT = 1
    ```

=== "ISO C17 (cc65 / llvm-mos / oscar64)"

    ```c
    #include <stdint.h>

    #define ENT_PLAYER 0U
    #define ENT_ENEMY 1U
    #define ENT_ITEM 2U

    #define ENTITIES_COUNT 4U
    typedef struct {
        uint16_t x;
        uint16_t y;
        uint8_t type;
        uint8_t params[4];
    } entities_entry_t;

    const entities_entry_t entities[4] = {
        { 21U, 102U, ENT_PLAYER, { 0U, 0U, 0U, 0U } },
        { 12U, 99U, ENT_ENEMY, { 2U, 1U, 0U, 0U } },
        { 28U, 99U, ENT_ENEMY, { 1U, 0U, 0U, 0U } },
        { 22U, 96U, ENT_ITEM, { 10U, 0U, 0U, 0U } }
    };

    #define ENTITIES_ZONES_COUNT 1U
    typedef struct {
        uint16_t x;
        uint16_t y;
        uint16_t w;
        uint16_t h;
        uint8_t tag;
    } entities_zone_t;

    const entities_zone_t entities_zones[1] = {
        { 14U, 94U, 14U, 8U, 1U }
    };
    ```
