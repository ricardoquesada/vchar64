---
icon: material/movie-open-play-outline
description: Author PAL 50 Hz / NTSC 60 Hz tile frame-sequence and zero-extra-char charset pixel-cycling animations, preview PAL CRT chroma bleed, and stream live over TCP/IP to a real Commodore 64.
---

# Animations & Live Previews

Static pixel grids do not show how Commodore 64 artwork looks in motion or on a CRT monitor. VChar64 includes three preview and animation tools inside one window:

- **Tile and Charset Animations (++p++)**: Preview animated backgrounds at PAL (`50 Hz`) or NTSC (`60 Hz`) rates.
- **PAL / CRT Preview**: Inspect horizontal PAL chroma blending and scanlines on the Map canvas.
- **Contiki TCP/IP Server Preview**: Stream live graphics over Ethernet to a real Commodore 64 or Ultimate 64.

---

## Part 1: Tile and Charset Animations

Open **`Map -> Edit Animations...`** to configure background animations stored in `.vchar64proj` v6 ([`"ANIM"` chunk](file_format.md#anim-tile-and-charset-animations)).

### Use Cases: Tile Sequences vs. Charset Pixel-Cycling

Pick the animation method that matches your C64 RAM budget and visual goal:

| Technique | Extra Char Cost | How It Works on C64 | Best Use Cases |
| :--- | :--- | :--- | :--- |
| **Tile Frame-Sequence** | Uses `2+` tiles (`A -> B -> C`) | Replaces a source tile with sequential frame tiles at PAL (`50 Hz`) or NTSC (`60 Hz`) frame counts. Supports Ping-Pong loops. | Flickering torches, bubbling lava, blinking computers, swaying trees, animated water tiles. |
| **Charset Pixel-Cycling** | **Zero extra chars** (`8` bytes shifted in RAM) | Cyclically shifts one character's `8` bytes Up, Down, Left, or Right (`1` bit in Hi-Res, or `2`-bit pixel pairs in Multicolor). | Flowing waterfalls, conveyor belts, parallax starfields, rushing rivers, falling rain. |

### Step-by-Step: Create and Play Animations

1. Select **`Map -> Edit Animations...`**.
2. Choose your target **Video Standard**:
   - **PAL (50 Hz)**: `20 ms` per video frame (`50` frames = `1` second).
   - **NTSC (60 Hz)**: `~16.67 ms` per video frame (`60` frames = `1` second).
3. To add a **Tile Frame Animation**:
   - Click **`Add`** (or **`Duplicate`**), name it (for example, `Torch Flicker`), and **Right-click** any tile in the **Tileset Picker** to set the **Source Tile** placed on your map.
   - **Double-click** tiles in the **Tileset Picker** to append frames onto the horizontal **Frame Sequence Filmstrip**. **Left-click** a tile to swap the selected frame, or reorder frames with **`◀` / `▶`**. Set frame durations (or click **`All`** to apply one duration across every frame), and check **Ping-Pong** for a back-and-forth loop.
4. To add a **Charset Pixel-Cycle Animation**:
   - Switch to **Charset Pixel Cycles** and click **`Add Cycle`** (or **Right-click** any glyph in the **Charset Picker**). Name the cycle (for example, `Canal Flow L`), then **Left-click** a glyph in the **Charset Picker** to assign its **Character Index** (`0..255`).
   - Pick **Direction** (`↑ Up`, `↓ Down`, `← Left`, `→ Right`), set **Interval** (`frames`), and check **Multicolor 2-bit horizontal step** when scrolling `Left` or `Right` on multicolor glyphs.
5. Use **Pause / Play**, **`◀` / `▶`** single-step, and **Speed (`0.5x`, `1x`, `2x`)** beside the **Live Preview** to inspect timing before clicking **OK**.
6. Press ++p++ (or toggle **`Map -> Play Animations`**) to watch every animated tile and cycling character run on the Map canvas.

![Animation Editor Dialog](assets/screenshot_animation_editor.png)

/// caption
Animation Editor (`Map -> Edit Animations...`) in [`examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj) showing the playback transport, horizontal frame filmstrip, and inline Tileset Picker for PAL 50 Hz `Torch Flicker`, `Water Ripples`, and `Lava Bubble` animations.
///

!!! note "Non-Destructive Playback"
    Pressing ++p++ animates the canvas renderer only. It never modifies your map cells or charset bytes. Pressing ++p++ again stops playback and restores frame `0` immediately.

---

## Part 2: PAL Chroma Bleed and CRT Scanline Preview

Commodore 64 pixel artists often use checkerboard dithering to create intermediate shades on PAL televisions. Toggle **`View -> CRT / PAL Preview`** to evaluate those blends inside VChar64:

- **Use case**: Check checkerboard dither patterns, color clashes, and horizontal line readability before you copy assets to real hardware.
- **Horizontal YUV chroma mixing** simulates PAL delay-line color blending across adjacent pixels without blurring luminance detail.
- **Scanline darkening** renders on odd rows when zoom is `>= 2×`.

![CRT and PAL Preview Filter](assets/screenshot_crt_preview.png)

/// caption
`View -> CRT / PAL Preview` active on [`examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj), showing PAL horizontal chroma blending and scanlines.
///

---

## Part 3: Live Preview on Real C64 Hardware (Contiki TCP/IP)

Use the **Contiki TCP/IP server** for live previews on a real Commodore 64 CRT over Ethernet (RR-Net, 1541 Ultimate-II+, Ultimate 64, or ETH64):

1. Build or load `vchar64-server` from VChar64's `server/` directory on your Commodore 64.
2. Read the IP address shown on your C64 screen.
3. In VChar64, select **`Preview -> TCP/IP Server -> Connect`**, enter your C64's IP address, and click **Connect**.
4. VChar64 streams live charset, tile, color, and `40×25` screen updates over TCP while honoring the C64 receive buffer.

```mermaid
flowchart LR
    V["VChar64 Editor"] -->|"Contiki TCP/IP<br/>Port 6464"| C64["Real C64 / Ultimate 64<br/>(server/vchar64-server.prg)"]
```
