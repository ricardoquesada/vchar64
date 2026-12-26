---
icon: material/chip
description: Target Commodore 64 (VIC-II), Atari 8-bit (ANTIC/GTIA), C16/Plus4 (TED), C128 (VDC), and ZX Spectrum, load custom VICE .vpl palettes, and customize Text Mode Key Maps (.kmp).
---

# Hardware Profiles & Key Maps

VChar64 models classic 8-bit target machines through pluggable **Hardware Profiles** ([`"HWP0"` chunk](file_format.md#hwp0-target-hardware-profile)) and customizable **Text Mode Key Maps** ([`"KMAP"` chunk](file_format.md#kmap-text-mode-key-map)).

---

## Part 1: Target Hardware Profiles

Open **`Tools -> Target Hardware Profile...`** to inspect or switch the active project's video chip profile. VChar64 saves the profile in `.vchar64proj` v6 and reports it in `vchar64-cli info`. You can also resize the active map to match the target machine's default screen dimensions.

### Supported Profiles and Use Cases

| Profile | CLI Name | Native Screen | Chars | Palette | Typical Use Cases |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Commodore 64 (VIC-II)** | `c64` | `40 × 25` | `256` | `16` colors | Standard C64 games, demos, charsets, tiles, and Koala bitmaps (`$D800` Color RAM). |
| **Atari 8-bit (ANTIC / GTIA)** | `atari` | `40 × 24` | `128` | `128` GTIA colors | Atari XL/XE ANTIC Mode 4/5 games where screen code `bit 7` selects `PF3` over `PF2`, and `.fnt` editing. |
| **Commodore 16 / Plus/4 (TED)** | `ted` | `40 × 25` | `256` | `121` colors (`16` hues × `8` luma) | C16 and Plus/4 games using TED luminance-plus-hue attribute bytes. |
| **Commodore 128 80-Col (VDC)** | `vdc` | `80 × 25` | `512` | `16` RGBI colors | 80-column C128 tools, text adventures, and productivity UI with 512-glyph charsets. |
| **Sinclair ZX Spectrum** | `zx` | `32 × 24` | `256` | `16` colors (`8` INK/PAPER × `BRIGHT`) | ZX Spectrum `32×24` tile maps, ASCII fonts, and attribute-grid level planning. |

![Target Hardware Profile Dialog](assets/screenshot_hardware_profile.png)

/// caption
Target Hardware Profile dialog (`Tools -> Target Hardware Profile...`) displaying the Atari 8-bit ANTIC/GTIA profile saved in [`examples/demo_atari_profile_keymap.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_atari_profile_keymap.vchar64proj).
///

---

## Part 2: Palettes, Luminance Ramp, and Custom VICE `.vpl` Files

Open **`Colors -> Palette`** to change how the 16 colors appear on your monitor. Your project's color indices (`0..15`) stay unchanged:

- **Built-in C64 Palettes**: Choose **Colodore**, **Pepto**, **VICE**, **CCS64**, **Frodo**, or **Grayscale**.
- **Sort by Luminance (Ramp)** (`Colors -> Palette -> Sort by Luminance (Ramp)`): Sorts palette swatches from darkest (`Black`, `Blue`, `Brown`) to brightest (`Yellow`, `White`). Use this when picking shading gradients or anti-aliasing ramps without changing VIC-II color numbers.
- **Custom VICE Palette (`.vpl`)**: Select **`Colors -> Palette -> Load Custom VICE Palette (.vpl)...`** to load a custom VICE `.vpl` palette file.

---

## Part 3: Text Mode Key Maps (`.kmp`)

Press ++t++ (**Text Mode**) to type directly on the Map canvas. VChar64 maps each ASCII key to a screen code or tile index using your active **Key Map**.

Open **`Map -> Text Mode Key Map...`** to pick one of 7 presets or edit all `128` ASCII entries (`$00..$7F`):

| Preset | Mapping Behavior | Best Use Cases |
| :--- | :--- | :--- |
| **C64 Uppercase / Graphics Screen Codes** *(default)* | `A–Z` -> `1..26`, `@` -> `0`, `Space` -> `32`, `0–9` -> `48..57` | Standard C64 games, HUD text, and uppercase ROM charsets. |
| **C64 Lowercase / Uppercase Screen Codes** | `a–z` -> `1..26`, `A–Z` -> `65..90` | Mixed-case C64 RPG dialogue and adventure screens. |
| **PETSCII (Unshifted)** | Raw PETSCII unshifted byte codes | Custom PETSCII loaders and KERNAL `CHROUT` strings. |
| **PETSCII (Shifted)** | Raw PETSCII shifted byte codes (`A–Z` in `$C1..$DA`) | Shifted PETSCII art and BBS screens. |
| **Atari 8-bit ANTIC Internal** | Atari internal screen codes (`Space` -> `$00`, `A–Z` -> `$21..$3A`) | Atari XL/XE maps and `.fnt` font projects. |
| **ASCII 1:1 Identity** | `code = ascii` directly (`A` -> `65`, `0` -> `48`) | ASCII-ordered game fonts, ZX Spectrum, and C128 VDC projects. |
| **User Custom Table** | Editable 128-entry `ASCII -> Screen/Tile Code` table | Packed custom fonts (for example, `A–Z` stored at tiles `0..25` to save charset space). |

![Text Mode Key Map Editor](assets/screenshot_keymap_editor.png)

/// caption
Text Mode Key Map Editor (`Map -> Text Mode Key Map...`) open on [`examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj) showing presets, live preview, and `.kmp` Import and Export buttons.
///

### Create and Share `.kmp` Key Map Files

Use a custom `.kmp` file when your game packs letters and digits into arbitrary tile indices:

1. Open **`Map -> Text Mode Key Map...`** and select **User Custom Table**.
2. Edit the **Screen / Tile Code** column for your glyphs and check the **Live Preview** field.
3. Click **Export `.kmp`...** to save a plain-text `.kmp` file for Git or other projects (or click **Import `.kmp`...** to load one):

```ini
# VChar64 Key Map (.kmp)
# Format: <ascii_hex_or_char>=<screen_code_hex_or_dec>
'A'=$00
'B'=$01
'C'=$02
'0'=$1A
0x20=$24
```
