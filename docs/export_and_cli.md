---
icon: material/export-variant
description: Export C64 assets to RAW, PRG, 5 6502 assembler dialects, ISO C17, JSON, Koala, Art Studio, CTM9, and 64-byte sprites — via the GUI, External Commands (F5), or headless vchar64-cli.
---

# Export, Assemblers & CLI

VChar64 exports C64 and 8-bit assets using atomic writes (`QSaveFile`), so a failed write never truncates an existing file. Both the GUI Export dialog and headless `vchar64-cli` share the exact same `vchar64_core` exporter and produce identical bytes.

---

## Standard Multi-Section Export (++ctrl+e++)

Open **`File -> Export As...`** (++ctrl+shift+e++) once to configure your project's export settings. Later, press **Quick Export** (++ctrl+e++) to re-export with one keystroke.

### Output Formats and Use Cases

| Format | Extension | Best Use Cases |
| :--- | :--- | :--- |
| **RAW Binary** | `.bin` | Direct inclusion via `.incbin` or `.import binary` in assemblers and asset packers. |
| **C64 PRG** | `.prg` | Prepends a 2-byte little-endian load address (`$2000`, `$3000`, etc.) for direct C64 loading or disk images. |
| **6502 Assembly** | `.asm` / `.s` | Human-readable `.byte` / `.word` tables, labels, and `MAT_*` / `ENT_*` constants in your assembler's native syntax. |
| **ISO C17** | `.c` / `.h` | Flat `const uint8_t[]` / `const uint16_t[]` arrays with `#include <stdint.h>` and `_COUNT` macros for `cc65`, `llvm-mos`, or `oscar64`. |

### Exportable Sections

Select only the sections your game needs (each section writes a suffix like `-charset`, `-map`, `-colors`, `-tiles`, `-materials`, `-tile-tags`, `-entities`, or `-kerning`):

- **Charset**: `8` bytes per glyph (`2,048` bytes for `256` chars. Up to `8,000` bytes in Bitmap modes).
- **Tiles**: Tile composition table with inline tile name comments in ASM and C.
- **Map**: `8-bit` or `16-bit` (`Auto`, `8-bit`, `16-bit`) map cells for all maps or **Current Map Only**.
- **Colors / Screen Colors / Char Colors**: `$D800` Color RAM, Bitmap Screen RAM color nibbles, or per-character attribute bytes.
- **Materials**: 4-bit character material table plus `MAT_<NAME>` constants.
- **Tile Tags**: 8-bit per-tile gameplay tags.
- **Entities & Trigger Zones**: Sorted entity spawn records, trigger zone rectangles, and `ENT_<NAME>` constants.
- **Font Kerning**: Adaptive-width proportional font kerning header, margins, advances, and pair offsets.

---

## 6502 Assembler Dialects

Select your target assembler in the Export dialog or with `--dialect <name>`:

| Dialect | CLI Name | Byte / Word Directives | Constants | Comments | Labels |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Default (Generic)** | `default` | `.byte` / `.word` | `NAME = $01` | `; ...` | `label:` |
| **KickAssembler** | `kickasm` | `.byte` / `.word` | `.const NAME = $01` | `// ...` | `label:` |
| **ca65 (`cc65`)** | `ca65` | `.byte` / `.word` | `NAME = $01` | `; ...` | `label:` |
| **ACME** | `acme` | `!byte` / `!word` | `NAME = $01` | `; ...` | `label` |
| **64tass** | `64tass` | `.byte` / `.word` | `NAME = $01` | `; ...` | `label` |
| **DASM** | `dasm` | `    dc.b` / `    dc.w` | `NAME = $01` | `; ...` | `label:` |

---

## Map Layouts, RLE Compression, and Single-File Bundles

### Map Cell Ordering (`--map-order`)

Match the exported byte order to your scrolling or room-loading engine:

- **Row-Major (`row-major`, default)**: Left-to-right, top-to-bottom rows. Use for static screens and vertical scrollers (*Commando*, *1942*).
- **Column-Major (`column-major`)**: Top-to-bottom columns moving left-to-right. Use for horizontal scrollers (*Giana Sisters*, *Sanxion*) so each incoming screen column is one contiguous ROM slice.
- **Room-Sliced (`room-sliced`)**: Groups cells sequentially by **Flexi-Grid rooms** (from `Map -> Map Properties...`), with each room stored row-major. Use for flip-screen adventures and Metroidvania games.

### 6502-Friendly RLE Compression (`--rle`)

Enable **RLE Compress Map** to shrink repetitive map and color planes using a PackBits-style byte stream built for tiny 6502 decoders:

| Control Byte `c` | Meaning | Payload Following `c` |
| :--- | :--- | :--- |
| `$00` | End of stream | None (stop decoding) |
| `$01` – `$7F` (`1..127`) | **Literal run**: copy next `c` bytes verbatim | `c` literal bytes |
| `$81` – `$FF` (`-127..-1`) | **Repeat run**: write next byte `256 - c` times (`3..127` copies) | `1` repeated byte |

??? example "Tiny 6502 RLE Decoder (~35 bytes)"

    ```asm
    ; Decompress RLE stream at (src_lo/hi) to (dst_lo/hi)
    rle_decode:
        ldy #$00
    @next_packet:
        lda (src_lo),y
        beq @done               ; $00 = end of stream
        bmi @repeat             ; bit 7 set = repeat run

        ; Literal run: copy A bytes (1..127)
        tax
        jsr @inc_src
    @lit_loop:
        lda (src_lo),y
        sta (dst_lo),y
        jsr @inc_src
        jsr @inc_dst
        dex
        bne @lit_loop
        beq @next_packet

    @repeat:
        eor #$ff                ; A = (256 - c) - 1, then +1
        clc
        adc #$01
        tax                     ; X = repeat count
        jsr @inc_src
        lda (src_lo),y          ; value to repeat
        jsr @inc_src
    @rep_loop:
        sta (dst_lo),y
        jsr @inc_dst
        dex
        bne @rep_loop
        beq @next_packet
    @done:
        rts
    ```

### Single-File Bundle (`--bundle`)

Check **Single-File Bundle** (for ASM or C) to write every enabled section into **one self-contained `.asm` or `.c` source file** instead of separate per-section files.

---

## Native C64 and Interchange Formats (`File -> Export Native / Data`)

- **JSON (`.json`)**: Structured project dump (metadata, palettes, charsets, tiles, maps, materials, entities, animations, sprites) for custom Python, Node, or Rust scripts.
- **Koala Painter (`.koa`)**: Standard `10,003`-byte C64 multicolor bitmap PRG (default `$6000`).
- **OCP Art Studio Hi-Res (`.art`)** (`9,009` bytes) and **Advanced Art Studio Multicolor (`.ocp`)** (`10,018` bytes).
- **CharPad Pro CTM v9 (`.ctm`)**: Lossless export back to CharPad Pro v9 format.
- **PNG Images (`File -> Export As Image...`)**: Raster renders of your Map or Tileset with optional grid lines.

---

## External Build and Run Commands (++f5++)

Use External Commands to assemble your game and launch VICE directly from inside VChar64:

1. Select **`Tools -> Configure External Command...`**.
2. Enter your command using built-in macro placeholders:

| Macro | Expands To |
| :--- | :--- |
| `%projectfile` | Full path to the active `.vchar64proj` file |
| `%projectdir` | Directory containing the active project |
| `%projectname` | Project base filename without extension |
| `%exportfile` | Last exported output file path |
| `%exportdir` | Directory of the last exported output |
| `%clibin` | Full path to the bundled `vchar64-cli` executable |

3. Check **Save project before running** or **Quick-export before running**.
4. Press ++f5++ (`Tools -> Run External Command`) to save, export, assemble, and launch your build. VChar64 shows command stdout and stderr inside the dialog.

```bash
# Example External Command (KickAssembler + VICE):
java -jar ~/tools/KickAss.jar %projectdir/main.asm && x64sc %projectdir/main.prg
```

---

## Headless `vchar64-cli` Reference

`vchar64-cli` links only against `vchar64_core` (`Qt6::Core` and `Qt6::Gui`) and needs no X11, Wayland, or window server. Use it inside `Makefile`, `CMakeLists.txt`, or CI pipelines so `.vchar64proj` files stay your single source of truth.

### Syntax

```bash
vchar64-cli <info|export> <project> [options]
```

### Subcommands and Options

| Option | Values | Description |
| :--- | :--- | :--- |
| `info <project>` | `--json` | Prints project summary (hardware profile, mode, char/tile/sprite/animation/map counts) as text or JSON. |
| `export <project>` | `-o`, `--out <path>` | Output base filename or destination directory (required for `export`). |
| `-f`, `--format` | `raw`, `prg`, `asm`, `c`, `json`, `koa`, `art`, `ocp`, `ctm9`, `sprites-raw`, `sprites-prg`, `sprites-asm`, `sprites-c` | Target export format. |
| `--dialect` | `default`, `kickasm`, `ca65`, `acme`, `64tass`, `dasm` | 6502 assembler syntax for `asm` and `sprites-asm`. |
| `--addr` | `$2000` or `0x2000` | Load address for `prg` and `sprites-prg`. |
| `--sections` | `all` or comma list: `charset`, `map`, `colors`, `char-colors`, `tiles`, `screen-colors`, `materials`, `tile-tags`, `kerning`, `entities` | Sections to emit. |
| `--map-order` | `row-major`, `column-major`, `room-sliced` | Map cell serialization order. |
| `--rle` | *(flag)* | Compresses exported map and color planes with PackBits RLE. |
| `--bundle` | *(flag)* | Combines all ASM or C sections into one output file. |
| `--map-width` | `auto`, `8`, `16` | Forces 8-bit or 16-bit map cell width. |
| `--current-map` | `0`, `1`, … | Exports only the specified 0-based map index. |
| `--entity-sort` | `none`, `x`, `y`, `room` | Entity table export sort order. |
| `--vpl` | `<palette.vpl>` | Loads a custom VICE `.vpl` palette before exporting. |

### Makefile Integration Example

```makefile
ASSETS_DIR := assets
BUILD_DIR  := build
VCHAR_CLI  := vchar64-cli

$(BUILD_DIR)/level1.asm: $(ASSETS_DIR)/level1.vchar64proj
	@mkdir -p $(BUILD_DIR)
	$(VCHAR_CLI) export $< \
		--format asm --dialect kickasm --bundle \
		--map-order column-major --rle --entity-sort x \
		--sections charset,tiles,map,colors,materials,entities \
		--out $@

$(BUILD_DIR)/sprites.prg: $(ASSETS_DIR)/level1.vchar64proj
	@mkdir -p $(BUILD_DIR)
	$(VCHAR_CLI) export $< --format sprites-prg --addr '$$2000' --out $@

assets: $(BUILD_DIR)/level1.asm $(BUILD_DIR)/sprites.prg
```
