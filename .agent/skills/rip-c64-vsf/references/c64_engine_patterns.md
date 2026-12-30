# C64 Game Engine Ripping Patterns & Gotchas

Lessons extracted from reverse-engineering 17 C64 VICE snapshots for VChar64.

## 1. Engine Archetypes

### A. Single Charset + Per-Stage Palette (`CHARACTER_MODE_MULTICOLOR` + `MCOL`)
- **Examples:** *The Great Giana Sisters* (`39` stages, `$C000` charset, `$AB00`
  per-char colors), *Boulder Dash* (`20` caves, `$3000` charset, `2×2` tiles
  at `$5F28`, global Color RAM `$2415`).
- **Recipe:** Keep the exact unmodified 256-char charset and attach `MCOL`
  per-map overrides for `$D021/$D022/$D023` (and `PEN_FOREGROUND` when global).

### B. Separate 256-Char Charset Per Level (`BNKS` + `MBNK` + `MCOL`)
- **Examples:** *Wonder Boy* (4 RLE charsets `$AB1F..$B7D1` -> `$7800`, 4
  nibble color tables, `552×22`), *Commando* (3 charsets `$C000/$C800/$D800`,
  3 raw `40×200` maps `$6000/$8000/$A000`, global Color RAM `$40DA`), *Rick
  Dangerous* (2 banks, 4 worlds, `4×4` metatiles), *Impossible Mission* (4
  banks across 34 maps), *Ghosts'n Goblins Arcade* (12 banks across 12 stage
  sections).
- **Recipe:** Store all levels in **one** native `CHARACTER_MODE_MULTICOLOR`
  `.vchar64proj` (`*_multi_charset_multimap.vchar64proj`) using `BNKS` (v2)
  for the per-level 256-char banks, `MBNK` to bind each map to its bank, and
  `MCOL` for per-level palettes — preserving exact 1-to-1 C64 screen codes
  with zero Bitmap Multicolor emulation.
- **Wonder Boy Gotcha:** The left viewport register `$47/$48` triggers the
  biome bank switch (`AND #$7F -> AND #$FF`) at `$06C0` (`col 216`), which
  corresponds to streamed **right-edge column `216 + 40 = 256`**. Always check
  whether scroll thresholds compare against the left edge or streamed right edge.

### C. Mid-Stage `$D022` Switch Inside One Scrolling Level
- **Example:** *1943: The Battle of Midway* (`101`-segment playlist at
  `$1427`, `965×20` Screen RAM `$6900–$B463` + parallel Color RAM at `+$4B64`
  under `$01 = $E0`, unmodified 256-char `$3000` charset). Carrier 43 sets
  `$D022 = $0F` Light Gray, then 26 sea rows later (`$B1F8`) flips
  `$D022 = $07` Yellow for tropical islands.
- **Recipe:** Honor the original `CHARACTER_MODE_MULTICOLOR` hardware mode — do
  not promote to Bitmap Multicolor. Keep the unmodified 256-char `$3000`
  charset with per-cell Color RAM (`FOREGROUND_COLOR_PER_CHAR`) and `MCOL`
  per-map palettes (e.g., splitting a `$D022`-flipped section like Carrier 43
  into its own map if needed).
- **Vertical Shooter Gotcha:** Upward-flying shooters stream new rows at the
  top of the screen, so map rows in RAM are often stored **south-to-north**
  (bottom-to-top) and must be reversed (`rows.reverse()`) so north is at `y=0`.

### D. Multi-Charset Connected Worlds & Runtime Character Patching (`BNKS` + `RBNK`)
- **Single-bank runtime patching (`<= 256` chars total):** *Super Mario Bros.
  64* (`230 <= 256` chars in one native `CHARACTER_MODE_MULTICOLOR` bank).
- **Multi-charset connected Room Grid worlds (`2..128` banks):** Games where
  different rooms switch `$D018` across multiple distinct charsets or assemble
  per-room dynamic charsets from a master pool (*Bruce Lee* `3` banks,
  *Antiriad* `2` banks `$7000/$7800`, *Cauldron II* `11` banks from
  `$7000/$7800` + 57 patch chains, *Sherwood Forest* `10` dynamic charset
  groups from a `425`-char master pool) fit cleanly in **one** native
  `CHARACTER_MODE_MULTICOLOR` `.vchar64proj` (`*_multi_charset_*_room_grid.vchar64proj`)
  using **`BNKS` (v2) + `RBNK` + `RCOL` + `ROOM`**. Each bank holds its own
  native `256`-char charset, `CHCL` colors, and Arbitrary metatile table!
- **Multi-bank discrete stages:** *Bubble Bobble* (2 native banks in one
  `*_multi_charset_multimap.vchar64proj` via `BNKS` + `MBNK`).

### E. Mixed-Color `2×2` Metatiles Fitting `<= 256` `(Glyph, Color)` Pairs
- **Example:** *Super Mario Bros. 64* (`34` areas, `102` unique `2×2` metatiles,
  per-area high-nibble Color RAM slot patcher at `$91F5`, plus 4 Castle brick
  and 2 Water wave patched chars).
- **Recipe:** Deduplicating `(glyph_bytes, color_nibble)` across all 34 areas
  yields only **`230` chars (`<= 256`)** — allowing **100% pure native
  `CHARACTER_MODE_MULTICOLOR` + `TILE_LAYOUT_ARBITRARY` (`2×2`) +
  `FOREGROUND_COLOR_PER_CHAR_DEF` (`CHCL`) + `MCOL`** in just `175 KB`!
- **6502 Execution Trick:** Instead of hand-porting 40+ level object handlers,
  run the game's actual pure-RAM `AreaParserCore` (`$2028`, `$17FF`, `$16DE`)
  in a minimal Python 6502 emulator. Also check for column-`N` palette/sky
  modifiers (`World 3-1` & `6-1` set Night `$0744` at `col = 6`).

### F. PRNG + Vector Cave Generators
- **Example:** *Boulder Dash* (`20` caves at `$582E+`, 16-bit PRNG `$6CED` +
  point/line/rect vector stream `$8180` + `2×2` table `$5F28`).
- **Gotcha:** Emulate 6502 carry propagation **instruction by instruction**
  (Peter Liepa's `$6D05/$6D07` runs two consecutive `ADC` instructions without
  an intervening `CLC`, which subtle Python integer math will get wrong!).

### G. When to Skip (Report & Ask the User)
- **Multi-load disk games** (`JSR $FFD5` with only 1 level in RAM): *Goonies*
  (from single-load `.vsf`; full rips require the disk/cartridge assets).
- **Procedural 3D / PRNG-only engines** with no stored maps: *Friday the 13th*
  (runtime trapezoid renderer), *Blue Max* (`128×48` ring buffer `$8000–$97FF`
  fed by a 10-state PRNG `$4AD5`).
- **Mid-screen raster multi-charset splits** where a single room/screen cannot
  fit in one 256-char bank without promoting to Bitmap Multicolor: stop and ask
  the user rather than auto-promoting to Bitmap Multicolor.
- **Per-room full-screen bitmap slideshows** with no reusable charset or
  tilemap: *Leisure Suit Larry* and *A Pig Quest* C64 EasyFlash ports (hand-drawn
  Koala-style multicolor bitmaps with thousands of one-off 8×8 cells). Stop and
  ask before generating `.vchar64proj` files, since standalone bitmap paintings
  do not showcase VChar64's charset/tileset/tilemap workflow.

## 2. VICE `.vsf` Version Differences

| VICE Era | `MAINCPU` Offset | `VIC-II` Module Version | Color RAM & Register Location |
| :--- | :--- | :--- | :--- |
| VICE 2.x | `0x25` | `v1.1` (size `~1251`) | Color RAM near start (`+43`, `1024` bytes); `$D000–$D02E` registers near end (`+1120+`). |
| VICE 3.6 | `0x3A` (after `VICE Version`) | `v1.3` (`CARTEF` possible) | Color RAM at `+43` (`1024` bytes); `$D000–$D02E` around `+1120+`. |
| VICE 3.8+ | `0x3A` | `v1.x` (size `~123415`) | `$D000–$D02E` at `vic[1 + reg]`; Color RAM at `vic[761 : 761 + 1024]`. |

Always use `scripts/vsf_probe.py` — it locates `MAINCPU` dynamically and
cross-checks VIC-II register writes in RAM so version differences never trip
you up.
