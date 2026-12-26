---
icon: material/map-marker-radius
description: Place grid-aligned 8-bit Entities (spawns, enemies, items, doors) and rectangular Trigger Zones on maps, and export sorted tables for 6502 ASM or C.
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
| **Entity** *(point object)* | `(x, y)` tile coordinate, `typeId` (`0..255`), and up to `4` custom byte parameters (`p0..p3`). | Color-coded 2-letter badge (`PL`, `EN`, `IT`). | Player spawn, patrolling soldier, flying bat, ammo crate, treasure chest, key, switch, NPC, door. |
| **Trigger Zone** *(rectangle)* | `(x, y, width, height)` tile rectangle, `8-bit` numeric **Tag** (`0..255`), and ASCII name. | Dashed mint-green rectangle with its name and tag (`BOSS_GATE (#1)`). | Boss arena lock, enemy ambush zone, level exit trigger, camera scroll boundary, safe checkpoint, secret room. |

!!! info "Entities vs. Materials"
    - **Entities** store **where objects spawn and their gameplay parameters** (`x`, `y`, `typeId`, `hp`, `speed`, `patrol`).
    - **Materials** store **static collision rules on characters** (`Solid`, `Water`, `Hazard`). See [Materials & Collision Vision](materials.md).

---

## Use Cases by C64 Game Genre

Entities and Trigger Zones adapt to every classic 8-bit game architecture:

| Game Genre | Entities (`x, y, typeId, p0..p3`) | Trigger Zones (`x, y, w, h, tag`) | Recommended Export Sort |
| :--- | :--- | :--- | :--- |
| **Horizontal Scroller / Platformer** (*Giana Sisters*, *Turrican*) | `ENT_PLAYER` (`facing`), `ENT_ENEMY` (`patrol_dist`, `speed`), `ENT_COIN` (`value`), `ENT_PLATFORM` (`axis`, `range`). | Checkpoints, boss scroll-lock arenas, instant-death pits, secret bonus warps. | **By X** — stream enemies in as `camera_x` advances right. |
| **Vertical Shoot-'em-Up** (*Commando*, *1942*, *Uridium*) | `ENT_SOLDIER` (`ai_pattern`, `fire_rate`), `ENT_BUNKER` (`hp`), `ENT_AMMO` (`count`). | Ambush wave triggers, bridge collapse zones, end-of-stage gate. | **By Y** — activate enemies row-by-row as the screen scrolls. |
| **Flip-Screen / Metroidvania** (*Montezuma's Revenge*, *Knight Lore*) | `ENT_BAT` (`speed`, `dir`), `ENT_KEY` (`color_id`), `ENT_DOOR` (`dest_map`, `spawn_id`). | Dark room lighting switches, trap floors, exit portals. | **By Room** — groups entities by your **Room Grid** size (`R0`, `R1`, `R2`…). |
| **Top-Down RPG / Adventure** (*Ultima*, *Gauntlet*) | `ENT_NPC` (`dialog_id`, `wander`), `ENT_CHEST` (`item_id`, `locked`), `ENT_SPAWNER` (`enemy_type`, `rate`). | Town entrances, shop zones, poison swamp regions, dungeon stairs. | **By Room** or **None**. |

---

## Step-by-Step: How to Use Entities and Trigger Zones

### 1. Enter Entity Mode (++n++)

1. Press ++n++ (or click the **Entities** pin icon on the Map toolbar).
2. The **contextual Entity bar** appears directly below the Map toolbar. It shows:
    - **Entity Type:** dropdown (`0: Player`, `1: Enemy`, `2: Item`, `3: Door`, or your custom types).
    - **Edit Entities...** button (opens `Map -> Edit Entities & Trigger Zones...`).
    - Quick interaction hint (`LMB: Place • Shift+Drag: Zone • RMB: Delete`).

### 2. Place Entities and Draw Trigger Zones on the Map

- **Place an Entity**: Pick a type in **Entity Type:** and **Left-click** any map cell. On a blank project, VChar64 seeds four default types (`Player`, `Enemy`, `Item`, `Door`) automatically in one undo step.
- **Replace an Entity**: **Left-click** a cell that already holds an entity to replace it with the active Entity Type and its default parameters.
- **Draw a Trigger Zone**: Hold ++shift++ and **Left-drag** across any rectangular region. Release the mouse to create the zone.
- **Delete an Entity or Zone**: **Right-click** an entity to delete it. Right-clicking an empty cell inside a Trigger Zone deletes that zone.
- **Inspect Under Cursor**: Hover over any placed entity or zone to see its name in the status bar (`Entity: Boss | Zone: Boss Arena`).
- **Toggle Visibility**: Toggle **`View -> Entities & Trigger Zones`** to show or hide the overlay while editing tiles in other modes.

![Entities and Trigger Zones on Map](assets/screenshot_entities_sprites.png)

/// caption
Entity Mode (++n++) in [`examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj) showing 10 placed entities, the `Ambush`, `Boss Arena`, and `Key` Trigger Zones, and `10×6` Room Grid rooms (`R0..R3`).
///

### 3. Define Custom Entity Types and Parameters

Click **Edit Entities...** in the contextual bar (or select `Map -> Edit Entities & Trigger Zones...`) to open the 3-tab **Entity & Trigger Zone Editor**:

#### Tab 1: Entity Types *(Project-Wide)*

Define up to `256` reusable entity archetypes (`Type ID 0..255`) shared across all maps in your project:

1. Click **Add** (or **Presets** to insert `Player`, `Enemy`, `Item`, `Door`).
2. Set **Type ID** (`0..255`), **Name** (exported as `ENT_<NAME>`), and **Badge Color**.
3. Set **Parameters (`0..4`)** to the number of extra `uint8_t` bytes your engine reads for this type.
4. Name each active parameter (for example, `patrol`, `speed`, `dest_map`, `spawn_id`) and set its **Default** byte value (`0..255`).

![Entity and Trigger Zone Editor](assets/screenshot_entity_editor.png)

/// caption
Entity & Trigger Zone Editor configuring 6 Entity Types (`Player`, `Guard`, `Item`, `Door`, `Boss`, `Switch`) and `uint8_t` parameters in [`examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj).
///

#### Tab 2: Placed Entities *(Active Map)*

Fine-tune every entity placed on the current map:

- Filter by Entity Type or sort by **Order**, **By X**, **By Y**, or **By Room**.
- **Drag any entity badge** directly on the **live map preview** to reposition it, **Right-click** any tile to place the selected entity there, or **Double-click** an empty tile to add a new entity at that location.
- Use **Add Entity**, **Duplicate**, or **Remove** to manage instances directly inside the dialog.
- Change the entity's **Type** from the color-badged dropdown (click **Apply Defaults** to reset its parameters to the new type's defaults), and fine-tune **X**, **Y**, and per-instance parameter bytes. Unused parameters beyond `paramCount` appear disabled so you know exactly which bytes VChar64 exports.

#### Tab 3: Trigger Zones *(Active Map)*

Edit every Trigger Zone on the current map:

- **Drag a zone** on the **live map preview** to move it, **drag its corners or edges** to resize it, or **Right-click / Right-drag** to reposition or redraw it directly (or use **Add Zone**, **Duplicate**, and **Remove**).
- Rename zones (for example, `Ambush`, `Boss Arena`, `Key`), adjust clamped tile coordinates (**X**, **Y**, **W**, **H**) and the 8-bit **Tag** (`0..255`), and inspect live tile coverage and entity counts inside the zone.

!!! note "Automatic Map Transform Sync"
    Entities and Trigger Zones stay aligned when you edit your map. Cropping, resizing, flipping horizontally or vertically, and scrolling regions (`Map` menu) move or clamp entities and zones automatically. Each map in a multi-map project owns its own independent entity layer.

---

## Export Entities and Trigger Zones for 6502 ASM, C, or Binary

1. Open `File -> Export As...` (++ctrl+shift+e++) or `File -> Export...` (++ctrl+e++).
2. Check **Entities & Trigger Zones**.
3. Choose an **Entity Sort Order** (`None`, `By X`, `By Y`, or `By Room`).
4. Pick **ASM** (any of 5 dialects), **C**, **RAW**, or **PRG**. You can also export from the command line with `vchar64-cli --sections entities --entity-sort x`.

### Binary / ASM Layout

- On maps `<= 255×255`, VChar64 writes compact 8-bit coordinates: `x, y, typeId, p0..pN` (only the `paramCount` active parameter bytes), ending with `$ff`. In RAW and PRG binary exports, trigger zones follow immediately after the entity end sentinel as `x, y, w, h, tag` records terminated by a `$ff` zone end sentinel.
- On wide maps (`width > 255` or `height > 255`), VChar64 upgrades coordinates to 16-bit little-endian `.word` values automatically for both entities and trigger zones, and emits a 2-byte `$ffff` (`0xFFFF`) end sentinel instead of 1-byte `$ff`.

=== "6502 Assembly (64tass)"

    ```asm
    ; Entity Type IDs
    ENT_PLAYER = $00
    ENT_GUARD = $01
    ENT_ITEM = $02
    ENT_DOOR = $03
    ENT_BOSS = $04
    ENT_SWITCH = $05

    entities
    .byte $02, $02, ENT_ITEM, $01, $01
    .byte $07, $03, ENT_GUARD, $02, $01, $04
    .byte $0e, $03, ENT_BOSS, $01, $02, $14
    .byte $0e, $05, ENT_DOOR, $01, $01
    .byte $12, $01, ENT_ITEM, $03, $64
    .byte $02, $07, ENT_ITEM, $02, $19
    .byte $04, $0a, ENT_PLAYER, $00, $0a
    .byte $06, $08, ENT_GUARD, $03, $01, $03
    .byte $0c, $09, ENT_GUARD, $03, $02, $04
    .byte $11, $06, ENT_SWITCH, $01, $01
    .byte $ff	; end sentinel
    ENTITIES_COUNT = 10

    entities_zones
    .byte $03, $07, $05, $03, $01	; Ambush
    .byte $0b, $02, $07, $03, $02	; Boss Arena
    .byte $01, $01, $03, $03, $03	; Key
    .byte $ff	; end sentinel
    ENTITIES_ZONES_COUNT = 3
    ```

=== "ISO C17 (cc65 / llvm-mos / oscar64)"

    ```c
    #include <stdint.h>

    #define ENT_PLAYER 0U
    #define ENT_GUARD 1U
    #define ENT_ITEM 2U
    #define ENT_DOOR 3U
    #define ENT_BOSS 4U
    #define ENT_SWITCH 5U

    #define ENTITIES_COUNT 10U
    typedef struct {
        uint16_t x;
        uint16_t y;
        uint8_t type;
        uint8_t params[4];
    } entities_entry_t;

    const entities_entry_t entities[10] = {
        { 2U, 2U, ENT_ITEM, { 1U, 1U, 0U, 0U } },
        { 7U, 3U, ENT_GUARD, { 2U, 1U, 4U, 0U } },
        { 14U, 3U, ENT_BOSS, { 1U, 2U, 20U, 0U } },
        { 14U, 5U, ENT_DOOR, { 1U, 1U, 0U, 0U } },
        { 18U, 1U, ENT_ITEM, { 3U, 100U, 0U, 0U } },
        { 2U, 7U, ENT_ITEM, { 2U, 25U, 0U, 0U } },
        { 4U, 10U, ENT_PLAYER, { 0U, 10U, 0U, 0U } },
        { 6U, 8U, ENT_GUARD, { 3U, 1U, 3U, 0U } },
        { 12U, 9U, ENT_GUARD, { 3U, 2U, 4U, 0U } },
        { 17U, 6U, ENT_SWITCH, { 1U, 1U, 0U, 0U } }
    };

    #define ENTITIES_ZONES_COUNT 3U
    typedef struct {
        uint16_t x;
        uint16_t y;
        uint16_t w;
        uint16_t h;
        uint8_t tag;
    } entities_zone_t;

    const entities_zone_t entities_zones[3] = {
        { 3U, 7U, 5U, 3U, 1U },
        { 11U, 2U, 7U, 3U, 2U },
        { 1U, 1U, 3U, 3U, 3U }
    };
    ```
