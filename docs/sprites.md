---
icon: material/ghost-outline
description: Draw 64-byte aligned Commodore 64 hardware sprites with Hi-Res outline overlays, animate sprite frames, link sprites to map entities, and export RAW, PRG, ASM, or C.
---

# Hardware Sprites

The Commodore 64 VIC-II chip renders up to 8 movable **hardware sprites** (`24×21` Hi-Res or `12×21` Multicolor) independently of the character background. Each sprite occupies an aligned **64-byte block** (`63` pixel bytes + `1` padding/attribute byte).

VChar64 includes a **C64 Hardware Sprite Editor** (`Tools -> C64 Hardware Sprite Editor...`) so you can author sprites, animations, and level maps inside one `.vchar64proj` project.

---

## Use Cases: When to Use Hardware Sprites

| Use Case | Sprite Mode | Why It Fits C64 Hardware |
| :--- | :--- | :--- |
| **Player character with sharp borders** | **Multicolor body + Hi-Res Overlay** | Combines a 4-color `12×21` body sprite with a 1-pixel `24×21` black outline sprite at the same `(X, Y)` coordinate (classic *Turrican* / *Mayhem* technique). |
| **Enemies, bullets, and pickups** | **Hi-Res** or **Multicolor** | Draws crisp 1-pixel projectiles in Hi-Res or colorful animated enemies sharing `$D025` and `$D026`. |
| **Walk cycles and explosions** | **Sprite Animations** | Groups sprite indices into timed frame loops (including Ping-Pong) so you can check motion at `50 Hz` PAL or `60 Hz` NTSC speed before exporting. |
| **Visual Entity previews on your Map** | **Linked to Entity Types** | Attaches any sprite (with its overlay) to an Entity Type so spawns render at real C64 scale directly on top of your level tiles. See [Entities & Trigger Zones](entities.md). |

---

## VIC-II Sprite Specifications

| Property | Hi-Res Sprite (`1bpp`) | Multicolor Sprite (`2bpp`) |
| :--- | :--- | :--- |
| **Dimensions** | `24 × 21` pixels (`1:1` aspect) | `12 × 21` wide pixels (`2:1` aspect, same screen width) |
| **Pixel Data** | `63` bytes (`3` bytes/row × `21` rows) | `63` bytes (`3` bytes/row × `21` rows) |
| **Aligned Block Size** | `64` bytes (`63` pixel bytes + `1` attribute byte) | `64` bytes (`63` pixel bytes + `1` attribute byte) |
| **Color Registers** | `0`: Transparent, `1`: Sprite Color (`$D027+n`) | `00`: Transparent, `01`: `$D025` MC0, `10`: `$D027+n`, `11`: `$D026` MC1 |
| **Project Capacity** | Up to `256` sprites and `64` sprite animations | Up to `256` sprites and `64` sprite animations |

---

## Step-by-Step: Draw Sprites, Overlays, and Animations

### 1. Open the Hardware Sprite Editor

Open the editor in either of two ways:

- Click the **Sprite Editor** invader icon on the Map toolbar.
- Select **`Tools -> C64 Hardware Sprite Editor...`** from the top menu.

### 2. Add and Paint Sprites

1. Click **`Add`** under **Sprite Bank** on the left to append a sprite slot (`#0`, `#1`, `#2`…). Click **`Duplicate`** to copy an existing frame when building animations.
2. Enter a descriptive **Name** (for example, `Hero Fill`).
3. Toggle **Multicolor (12×21, 2bpp)** on or off:
    - Shared registers **`$D025` (MC0)** and **`$D026` (MC1)** apply across the whole sprite bank.
    - **Sprite Color (`$D027+n`)** sets the unique color for the active sprite.
4. Pick a pen (`0: Trans`, `1: $D025`, `2: Sprite`, or `3: $D026`) and paint on the canvas:
    - **Left-click / drag** paints the active pen.
    - **Right-click / drag** paints transparent (`0`).
    - Use **Flip H**, **Flip V**, **Shift** (wraparound), and **Clear** to adjust frames rapidly.

### 3. Import Sprites Directly from a VICE Snapshot (`.vsf`)

Pull hardware sprites from any C64 or C128 VICE snapshot without leaving the Sprite Editor:

1. Click **`Import VICE (.vsf)...`** beneath the **Add** / **Dup** / **Delete** buttons.
2. VChar64 opens the **Hardware Sprites** tab directly in sprites-only merge mode and reloads your last opened `.vsf` file automatically when it exists on disk.
3. Choose **Active VIC (`0-7`)** or **RAM Bank @** (`1..256` sprites), check the exact frames you want (or click **Select Non-Empty**), and pick **Append** or **Replace**.
4. Click **Import N Sprites** to update your live Sprite Editor bank.
    - On an empty project with an unedited `"Sprite 0"` placeholder, importing replaces `"Sprite 0"` at slot `#0` and adopts `$D025` and `$D026`.
    - On a populated or edited bank, **Append** adds frames after your existing sprites, keeps existing animations intact, and leaves **Update shared `$D025`/`$D026`** unchecked by default.
    - **Replace** replaces all sprites, updates `$D025` and `$D026`, clears stale animations, and stops animation playback.
5. Click **OK** in the Sprite Editor to commit the updated sprite bank to your project in one single Undo step. See [The VICE Snapshot Importer](import_and_ripper.md#the-vice-snapshot-importer-vsf) for full `.vsf` ripping details.

### 4. Attach a Hi-Res Outline Overlay

1. Draw your multicolor body in sprite `#0` (`Hero Fill`).
2. Click **`Add`**, uncheck **Multicolor**, set its color to `Black` (`0`), and draw crisp `1px` borders in sprite `#1` (`Hero Outline`).
3. Select sprite `#0` and choose **`#1 Hero Outline`** in the **Overlay Sprite:** dropdown (live thumbnails appear in the menu).
4. VChar64 composites sprite `#1` on top of sprite `#0` across the editor canvas, bank thumbnails, animations, and linked Map entities.

![C64 Hardware Sprite Editor](assets/screenshot_sprite_editor.png)

/// caption
C64 Hardware Sprite Editor editing the Multicolor Hero, Hi-Res Outline overlay (`#1 Hero Outline`), and walk cycle in [`examples/demo_commando_l1_complete.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_commando_l1_complete.vchar64proj).
///

### 5. Create Sprite Animations

1. Under **Sprite Animations**, click **`Add Anim`** and name the cycle (for example, `Hero Walk`).
2. Type comma-separated sprite indices in **Frames** (for example, `0, 2` or `0, 1, 2, 3`). Changes apply live as you type.
3. Set **Duration** in video frames per step (`8` frames ≈ `160 ms` on PAL 50 Hz) and optionally check **Ping-Pong**.
4. Click **Play** to preview the animated sequence with overlays enabled.

!!! info "64th Attribute Byte (SpritePad-Compatible)"
    VIC-II sprites use `63` pixel bytes inside each `64`-byte hardware block. VChar64 stores SpritePad-compatible metadata in byte `63` so your C64 loader can initialize `$D01C` and `$D027+n` from the exported data:

    - **Bit 7 (`$80`)**: `1` = Multicolor, `0` = Hi-Res
    - **Bit 4 (`$10`)**: `1` = Overlay companion sprite attached
    - **Bits 3..0 (`$0F`)**: Per-sprite color (`0..15`, ready for `$D027+n`)

---

## Export 64-Byte Aligned Sprites

- **From the Sprite Editor**: Click **Export RAW...**, **Export PRG...**, **Export ASM...**, or **Export C...** to write contiguous 64-byte aligned blocks.
- **From `vchar64-cli`** (for Makefiles and CI):

```bash
vchar64-cli export examples/demo_commando_l1_complete.vchar64proj --format sprites-prg --addr '$2000' --out build/sprites.prg
vchar64-cli export examples/demo_commando_l1_complete.vchar64proj --format sprites-asm --out build/sprites.asm
vchar64-cli export examples/demo_commando_l1_complete.vchar64proj --format sprites-c --out build/sprites.c
```

!!! tip "VIC-II Sprite Pointer Math"
    When you load `sprites.prg` at `$2000` inside VIC Bank 0 (`$0000–$3FFF`), sprite `#0` starts at `$2000`, so its VIC-II sprite pointer at `$07F8` is `$2000 / 64 = $80` (`128`). Sprite `#1` is `$81`, sprite `#2` is `$82`, and so on.
