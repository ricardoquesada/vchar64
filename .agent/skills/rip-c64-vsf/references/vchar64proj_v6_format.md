# VChar64 `.vchar64proj` v6 Binary Format Cheat Sheet

Verified against `src/stateimport.h`, `src/stateimport.cpp`, and
`src/stateexport.cpp`. Always stay under **`500 KB`** (`512,000` bytes) to pass
`.pre-commit-config.yaml`'s `check-added-large-files` hook.

## 1. Fixed Headers (48 Bytes Total)

### `VChar64Header` (32 bytes, little-endian)

```python
# struct.pack("<5sB4sBHBBBBHHHHHBBBBB", ...)
#   id[5]             : b"VChar"
#   version           : 6
#   colors[4]         : bytes([bg, mc1, mc2, fg])   # 0..15 each
#   vic_res           : 0=HiRes, 1=TextMC, 2=ECM, 3=BitmapHiRes, 4=BitmapMC
#   num_chars         : uint16 LE (256 for Text/ECM; 1..4096 for Bitmap v6)
#   tile_width        : uint8 (1..32)
#   tile_height       : uint8 (1..32)
#   char_interleaved  : uint8 (1)
#   color_mode        : 0=Global, 1=PerTile, 2=PerMapCell, 3=PerCharDef
#   map_width         : uint16 LE (map 0 width)
#   map_height        : uint16 LE (map 0 height)
#   address_charset   : uint16 LE (e.g. 0x3000)
#   address_map       : uint16 LE
#   address_attribs   : uint16 LE
#   export_features   : uint8 (0x07=charset+map+attribs; 0x47 adds tiles)
#   export_format     : uint8 (0=RAW)
#   keyboard_mapping  : uint8 (0=C64 Screen Codes, 1=Atari)
#   bg_color_3        : uint8 ($D024 ECM BG #3, 0..15)
#   num_maps          : uint8 (1..255)
```

> **Common Bug:** `vic_res` comes **immediately before** `num_chars` (`H`).

### `VChar64V5ExtHeader` (16 bytes, little-endian)

```python
# struct.pack("<BBHHHBBBHBBB", ...)
#   tile_layout_mode      : 0=Formulaic, 1=Arbitrary, 2=Formulaic2DSheet
#   map_cell_width        : 1 if num_tiles <= 256 else 2
#   num_tiles             : uint16 LE
#   colors_count          : uint16 LE (num_tiles if Arbitrary, else max(256, num_tiles))
#   address_tiles         : uint16 LE (default 0x4800)
#   map_export_width      : uint8 (0=Auto)
#   reserved[0]           : tile_table_cell_width (1 if num_chars <= 256 else 2)
#   reserved[1]           : has_screen_colors (1 for Bitmap modes, 0 for Text/ECM)
#   reserved[2..3]        : uint16 LE address_screen_colors (default 0x4C00)
#   reserved[4]           : v6_flags:
#                             bit 0 (0x01) = kV6FlagHasMetadataChunks
#                             bit 1 (0x02) = kV6FlagVariableMapSizes
#   reserved[5..6]        : 0, 0
```

## 2. Binary Payload Order

Write sections in this **exact** order immediately after the 48-byte header:

1. **`charset`**: `num_chars * 8` bytes.
2. **`tile_colors`**: `colors_count` bytes (each masked `& 0x0F`).
3. **`tile_table`** *(only if `tile_layout_mode == 1` Arbitrary)*:
   `num_tiles * tile_width * tile_height` entries in row-major order per tile
   (`uint8` if `tile_table_cell_width == 1`, else `uint16 LE`).
4. **`variable_map_sizes`** *(only if `reserved[4] & 0x02`)*:
   `num_maps` pairs of `struct.pack("<HH", map_w, map_h)`.
5. **`maps`**: For each map `m = 0..num_maps-1`, `w * h` tile indices (`uint8`
   if `map_cell_width == 1`, else `uint16 LE`).
6. **`color_maps` (ALWAYS PRESENT in v5/v6!)**: For each map `m`, `w * h` bytes
   of per-cell Color RAM (`& 0x0F`).
   - In `FOREGROUND_COLOR_PER_CHAR` (`2`), store real Color RAM (`& 0x0F` in
     Text MC, or `& 0x07` in Bitmap MC when converting from Text MC).
   - In `FOREGROUND_COLOR_GLOBAL` (`0`) or `PER_CHAR_DEF` (`3`), fill with
     canonical `State::TILE_COLORS_DEFAULT = 0x0B` (required by golden corpus
     tests such as `tst_stateimport.cpp`).
7. **`screen_colors`** *(only if `reserved[1] == 1`, i.e., Bitmap modes)*:
   - `tile_screen_colors`: `colors_count` bytes (`(mc1 << 4) | mc2`).
   - `screen_color_maps`: For each map `m`, `w * h` bytes (`(mc1 << 4) | mc2`
     where high nibble = bit-pair `01` `$D022`, low nibble = bit-pair `10`
     `$D023`).
8. **Trailing FourCC Metadata Chunks** *(when `reserved[4] & 0x01`)*:
   Each chunk is `b"<4CC>" + struct.pack("<I", len(payload)) + payload`.

## 3. Trailing Metadata Chunks (FourCC)

| FourCC | Binary Payload Layout | Notes |
| :--- | :--- | :--- |
| `MNAM` | `uint16 LE count`, then `count` × (`uint16 LE len` + UTF-8 bytes) | `count` is **16-bit LE** (not `uint8`). |
| `TLNM` | `uint16 LE num_tiles`, then `num_tiles` × (`uint16 LE len` + ASCII bytes) | Human-readable tile names for Bank 0 tileset. |
| `CHCL` | `uint16 LE num_chars`, `num_chars` × (`color & 0x0F`), `uint8 has_scr (0\|1)`, optional `num_chars` × `char_screen_color` | Required for Bank 0 `FOREGROUND_COLOR_PER_CHAR_DEF` (`3`). Set `has_scr = 1` in Bitmap modes. |
| `MCOL` | `uint8 version=1`, `uint16 LE num_maps`, then `num_maps` × `6` bytes: `(enabled, bg, mc1, mc2, fg, bg3)` | Exact `State::Pen` order: `0=BG, 1=MC1, 2=MC2, 3=FG, 4=BG3`. Set `enabled=0` when identical to base header colors. |
| `RCOL` | `uint8 version=1`, `uint32 LE count`, then `count` × `10` bytes: `struct.pack("<HHBBBBBB", map_index, room_index, enabled, bg, mc1, mc2, fg, bg3)` | Sparse per-room VIC-II color overrides. `room_index = (cell_y // room_h) * rooms_x + (cell_x // room_w)`. |
| `ROOM` | `uint8 version=1`, `uint8 enabled`, `uint16 LE room_w`, `uint16 LE room_h`, `uint8 show_indices` | Only emit for spatially connected multi-room Room Grid worlds. |
| `BNKS` | **v2 Multi-Bank Charsets/Tilesets** (`1..128` banks — see §3.1 below) | Bank 0 assets live in the primary v6 body + Bank-0 chunks; `BNKS` stores all bank names (`0..N-1`) plus full independent assets for banks `1..N-1`. |
| `MBNK` | `uint8 version=1`, `uint16 LE count`, then `count` × `uint8 bank_index` | Per-map default bank index (`0..bank_count-1`). |
| `RBNK` | `uint8 version=1`, `uint32 LE count`, then `count` × `5` bytes: `struct.pack("<HHB", map_index, room_index, bank_index)` | Sparse per-room bank override inside a Room Grid (overrides map's default bank for `room_index`). |
| `MSCR` | `uint8 version=1`, `uint16 LE entry_count`, then strictly increasing `(uint16 LE map_index, w*h bytes)` | Sparse per-map Bitmap Screen RAM color planes when a multi-bank project mixes Text and Bitmap banks. |
| `ANIM` | `uint8 ver (1\|2)`, `uint8 video_std`, `uint16 LE tile_cnt`, `uint16 LE cycle_cnt`, then tile anims + char cycles | v2 inserts `uint8 bank_index` after each anim/cycle name when any `bankIndex != 0` (`src/core/animation.cpp`). |

Other optional v6 chunks supported by `stateimport.cpp` / `stateexport.cpp`:
`CHMT` (per-char materials), `MTNM` (material names), `TLTG` (tile tags),
`ENTY` (entities & zones), `TRRN` (terrain autotiling), `KERN` (font kerning),
`XOPT` (extended export options), `HWP0` (hardware profile), `KMAP` (key map).

### 3.1 `BNKS` (Version 2) Binary Layout

Verified against `ParseCharsetBanksChunk()` in `src/stateimport.cpp` and
`BuildCharsetBanksChunkPayload()` in `src/stateexport.cpp` (`kMaxCharsetBanks = 128`):

```python
# Header:
#   version    : uint8 (MUST be 2)
#   bank_count : uint8 (1..128)
#
# Bank names for ALL banks b = 0..bank_count-1:
#   name_len   : uint16 LE (<= 256)
#   name_utf8  : name_len bytes
#
# Full bank payloads for banks b = 1..bank_count-1 (Bank 0 is the primary body):
#   character_mode     : uint8 (0=HiRes, 1=TextMC, 2=ECM, 3=BitmapHiRes, 4=BitmapMC)
#   fg_color_mode      : uint8 (0=Global, 1=PerTile, 2=PerMapCell, 3=PerCharDef)
#   tile_width         : uint8 (1..32)
#   tile_height        : uint8 (1..32)
#   interleaved        : uint8 (1 for Arbitrary)
#   tile_layout_mode   : uint8 (0=Formulaic, 1=Arbitrary, 2=Formulaic2DSheet)
#   char_count         : uint16 LE (256 for Text/ECM; 1..4096 for Bitmap)
#   charset            : char_count * 8 bytes
#   num_tiles          : uint16 LE
#   colors_count       : uint16 LE (num_tiles if Arbitrary, else max(256, num_tiles))
#   tile_colors        : colors_count bytes (each & 0x0F)
#   tile_screen_colors : colors_count bytes  [ONLY if Bitmap mode]
#   tile_table         : [ONLY if tile_layout_mode == 1 (Arbitrary)]
#                          uint8 cell_w (1 if char_count <= 256 else 2)
#                          num_tiles * tile_width * tile_height entries (u8 or u16 LE)
#   flags              : uint8 bitmask (valid bits 0x1F):
#                          0x01 = has_char_colors
#                          0x02 = has_char_materials
#                          0x04 = has_tile_tags
#                          0x08 = has_tile_names
#                          0x10 = has_char_screen_colors (Bitmap modes only)
#   Optional sections in EXACT wire order (0x01, 0x10, 0x02, 0x04, 0x08):
#     [if 0x01] uint16 LE count + count bytes (each & 0x0F)
#     [if 0x10] uint16 LE count + count bytes
#     [if 0x02] uint16 LE count + count bytes
#     [if 0x04] uint16 LE count + count bytes
#     [if 0x08] uint16 LE count + count * (uint16 LE len + ASCII bytes)
```

> **Gotcha:** Note the wire order of optional sections in `BNKS`: **`0x10`
> (`char_screen_colors`) comes immediately after `0x01` (`char_colors`)**,
> *before* `0x02`, `0x04`, and `0x08`!

## 4. Bitmap Multicolor vs. Text Multicolor Bit-Pairs

Both modes share the exact same 2-bit pixel encoding, so **no glyph bit-recoding
is needed** when promoting a Text Multicolor asset to Bitmap Multicolor:

| Bit-Pair | Text Multicolor (`vic_res=1`) | Bitmap Multicolor (`vic_res=4`) |
| :--- | :--- | :--- |
| `00` | `$D021` (`PEN_BACKGROUND`) | `$D021` (`PEN_BACKGROUND`) |
| `01` | `$D022` (`PEN_MULTICOLOR1`) | `screen_color >> 4` (high nibble) |
| `10` | `$D023` (`PEN_MULTICOLOR2`) | `screen_color & 0x0F` (low nibble) |
| `11` | `Color RAM & 7` (when bit 3 = 1) | `Color RAM & 0x0F` (all 16 colors; no bit-3 Hi-Res gating) |

> **Warning:** Bitmap Multicolor has no Hi-Res bit-3 escape. If a Text
> Multicolor game uses Hi-Res chars (`Color RAM < 8`), check whether Hi-Res
> glyphs actually appear in the playfield before promoting to Bitmap Multicolor.
