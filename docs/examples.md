---
icon: material/folder-multiple-image
description: Curated Commodore 64 and Atari 8-bit example projects (.vchar64proj) showcasing Room Grids, Charset Banks, multi-map worlds, autotiling, materials, entities, animations, and fonts.
hide:
  - navigation
---

# Example Projects

Every `.vchar64proj` file below ships inside the repository's [`examples/`](https://github.com/ricardoquesada/vchar64/tree/main/examples) directory. Click any thumbnail or button to view the project file on GitHub, or open it directly in VChar64.

| Example | Category | Mode & Structure | Features Showcased | Project |
| :--- | :--- | :--- | :--- | :--- |
| [Fortress Complete Showcase](#fortress-complete-showcase) | Demo | Multicolor · `2×2` · `1` map | Materials, Entities, Zones, Animations, Room Grid | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj) |
| [Edge Autotiling Dungeon](#edge-autotiling-dungeon) | Demo | Multicolor · `2×2` · `1` map | 16-pattern Edge 4-bit (`NESW`) Terrain Set | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_autotiling_edges_dungeon.vchar64proj) |
| [Corner Autotiling Coastal](#corner-autotiling-coastal) | Demo | Multicolor · `2×2` · `1` map | 16-pattern Corner 4-bit (`Wang`) Terrain Set | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_autotiling_corners_coastal.vchar64proj) |
| [Bruce Lee](#bruce-lee) | Room Grid | Multicolor · `1×2` · `3` banks | `5×4` Room Grid, 16 room palettes, 10 room banks | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_bruce_lee_world_multi_charset_1x2_room_grid.vchar64proj) |
| [The Sacred Armour of Antiriad](#the-sacred-armour-of-antiriad) | Room Grid | Multicolor · `4×4` Arbitrary · `7` banks | 50-room world, 39 room palettes, 31 room banks | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_antiriad_underground_multi_charset_4x4_room_grid.vchar64proj) |
| [Cauldron II](#cauldron-ii) | Room Grid | Multicolor · `4×4` Arbitrary · `11` banks | `9×26` Castle Grid, 44 room palettes, 98 room banks | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_cauldron2_castle_multi_charset_4x4_room_grid.vchar64proj) |
| [H.E.R.O.](#hero) | Room Grid | ECM · `1×1` · `12` maps | Extended Color Mode, Multi-Map, Room Grid | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_hero_caverns_charset_ecm_multimap_room_grid.vchar64proj) |
| [Hessian](#hessian) | Room Grid | Multicolor · `4×4` Arbitrary · `16` banks · `16` maps | 16 connected Metroidvania levels, `10×1` Room Grid, 912 room palettes, 407 room banks | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_hessian_multi_charset_4x4_multimap_room_grid.vchar64proj) |
| [Montezuma's Revenge](#montezumas-revenge) | Room Grid | Multicolor · `1×1` · `9` maps | Multi-Map pyramids, Room Grid, 8 map palettes | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_montezuma_pyramid_charset_multimap_room_grid.vchar64proj) |
| [Pitfall II: Lost Caverns](#pitfall-ii-lost-caverns) | Room Grid | Multicolor · `1×1` · `320×192` | Connected cavern Room Grid, 8 room palettes | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_pitfall2_caverns_charset_room_grid.vchar64proj) |
| [Rescuing Orc](#rescuing-orc) | Room Grid | Multicolor · `2×1` Arbitrary | 60-room (`12×5`) Room Grid world | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_rescuing_orc_charset_2x1_room_grid.vchar64proj) |
| [Sherwood](#sherwood) | Room Grid | Multicolor · `2×2` Arbitrary · `10` banks | `9×4` Room Grid, 13 room palettes, 27 room banks | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_sherwood_forest_multi_charset_2x2_room_grid.vchar64proj) |
| [Zorro](#zorro) | Room Grid | Bitmap Multicolor · `2` maps | Bitmap Room Grid, 9 room palettes | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_zorro_world_bitmap_multimap_room_grid.vchar64proj) |
| [Ghosts'n Goblins Arcade](#ghostsn-goblins-arcade) | Multi-Map | Multicolor · `1×1` · `12` maps | 12 stage sections, 12 Charset Banks, 10 map palettes | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_ghosts_n_goblins_arcade_multi_charset_multimap.vchar64proj) |
| [Sam's Journey](#sams-journey) | Multi-Map | Multicolor · `4×4` Arbitrary · `14` banks · `63` maps | 30 World 1–3 levels + 32 sub-areas + Intro, 14 Charset Banks, 59 map palettes | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_sams_journey_multi_charset_4x4_multimap.vchar64proj) |
| [Lemmings Reloaded](#lemmings-reloaded) | Multi-Map | Multicolor · `1×1` · `96` banks · `96` maps | All 96 unique terrains (Fun, Tricky, Taxing, Mayhem & Xmas), 96 Charset Banks, 85 map palettes | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_lemmings_reloaded_multi_charset_multimap.vchar64proj) |
| [Maniac Mansion](#maniac-mansion) | Multi-Map | Multicolor · `1×1` · `52` maps | 52 named maps, 52 Charset Banks, variable widths | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_maniac_mansion_multi_charset_multimap.vchar64proj) |
| [Zak McKracken](#zak-mckracken) | Multi-Map | Multicolor · `1×1` · `56` maps | 56 named maps, 56 Charset Banks, 55 map palettes | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_zak_mckracken_multi_charset_multimap.vchar64proj) |
| [Impossible Mission](#impossible-mission) | Multi-Map | Multicolor · `1×1` · `34` maps | 34 maps, 4 Charset Banks, 33 map palettes | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_impossible_mission_multi_charset_multimap.vchar64proj) |
| [Rick Dangerous](#rick-dangerous) | Multi-Map | Multicolor · `4×4` Arbitrary · `4` maps | 4 worlds, 2 Charset Banks, 3 map palettes | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_rick_dangerous_multi_charset_4x4_multimap.vchar64proj) |
| [Commando](#commando) | Multi-Map | Multicolor · `1×1` · `3` maps | Vertical scroller (`40×200`), 3 Charset Banks | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_commando_multi_charset_multimap.vchar64proj) |
| [Bubble Bobble](#bubble-bobble) | Multi-Map | Multicolor · `1×1` · `100` maps | 100 rounds, 2 Charset Banks, 94 map palettes | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_bubble_bobble_multi_charset_multimap.vchar64proj) |
| [Wonder Boy](#wonder-boy) | Multi-Map | Multicolor · `1×1` · `4` maps | Wide horizontal scroller (`552×22`), 4 Banks | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_wonderboy_multi_charset_multimap.vchar64proj) |
| [1943: The Battle of Midway](#1943-the-battle-of-midway) | Multi-Map | Multicolor · `1×1` · `17` maps | 17 vertical scrolling stages (`20×389`) | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_1943_charset_multimap.vchar64proj) |
| [Boulder Dash](#boulder-dash) | Multi-Map | Multicolor · `2×2` Arbitrary · `20` maps | 20 caves, 19 per-map color overrides | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_boulder_dash_charset_2x2_multimap.vchar64proj) |
| [The Great Giana Sisters](#the-great-giana-sisters) | Multi-Map | Multicolor · `1×1` · `39` maps | 39 horizontal stages (`256×20`), 21 map palettes | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_giana_sisters_charset_multimap.vchar64proj) |
| [Super Mario Bros.](#super-mario-bros) | Multi-Map | Multicolor · `2×2` Arbitrary · `34` maps | 34 scrolling worlds, 19 per-map palettes | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_super_mario_bros_charset_2x2_multimap.vchar64proj) |
| [The Goonies](#the-goonies) | Multi-Map | Bitmap Multicolor · `10` maps | 2,585 unique bitmap cells across 10 stages | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_goonies_bitmap_multimap.vchar64proj) |
| [Lode Runner](#lode-runner) | Multi-Map | Bitmap Multicolor · `18` maps | 1,244 unique bitmap cells across 18 levels | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_lode_runner_bitmap_multimap.vchar64proj) |
| [Henry's House](#henrys-house) | Multi-Map | Multicolor · `1×1` · `10` banks · `10` maps | 8 rooms, Finale, and Title Screen (`40×22`), 9 map palettes | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_henrys_house_multi_charset_multimap.vchar64proj) |
| [World Cup Carnival](#world-cup-carnival) | Single-Map | Multicolor · `1×1` · `128×32` | Wide scrolling stadium charset | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_world_cup_carnival_charset.vchar64proj) |
| [PVM Logo & C64 Loader](#pvm-logo-c64-loader) | Single-Map + ASM | Multicolor · `1×1` · `40×11` | Exported 6502 ASM + working C64 loader PRG | [`.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/c64_loader/pvm_logo.vchar64proj) |
| [Classic & Demoscene Fonts (16)](#classic-demoscene-fonts) | Fonts | Hi-Res & Multicolor · `1×1`–`7×8` | TTF import & kerning, Atari profile/keymap, multi-char tiles | [`examples/`](https://github.com/ricardoquesada/vchar64/tree/main/examples) |

---

## Feature Showcases & Demos

### Fortress Complete Showcase

[![Fortress Complete Showcase thumbnail](assets/examples/demo_fortress.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj)

/// caption
Original `20×12` multicolor 4-room fortress used throughout the [Guided Tutorial](tutorial.md).
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `64` (`2×2` Formulaic) · **Map:** `20×12`
- :material-star-outline: **Features:** Character Materials (`Solid`, `Hazard`, `Water`, `Ladder`, `Bridge`, `Gate`), `10` Entities, `3` Trigger Zones, `3` Tile Animations, `2` Charset Cycles, `10×6` Room Grid, and `2` Room Palettes.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_fortress_materials_entities_anims_room_grid.vchar64proj){ .md-button .md-button--primary }

### Edge Autotiling Dungeon

[![Edge Autotiling Dungeon thumbnail](assets/examples/demo_autotiling_edges_dungeon.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_autotiling_edges_dungeon.vchar64proj)

/// caption
Four-room stone dungeon built with a 16-pattern Edge 4-bit (`NESW`) Terrain Set.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `64` (`2×2` Formulaic) · **Map:** `20×12`
- :material-star-outline: **Features:** 4-bit Edge (`NESW`) autotiling terrain set (`Stone Wall`) for the [Terrains & Autotiling](terrains.md) guide.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_autotiling_edges_dungeon.vchar64proj){ .md-button .md-button--primary }

### Corner Autotiling Coastal

[![Corner Autotiling Coastal thumbnail](assets/examples/demo_autotiling_corners_coastal.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_autotiling_corners_coastal.vchar64proj)

/// caption
Coastal islands painted with a 16-pattern Corner 4-bit (`Wang`) Terrain Set.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `64` (`2×2` Formulaic) · **Map:** `20×12`
- :material-star-outline: **Features:** 4-bit Corner (`NW/NE/SW/SE`) autotiling for smooth grass-to-water shorelines.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_autotiling_corners_coastal.vchar64proj){ .md-button .md-button--primary }

---

## Connected Room Grid Worlds

### Bruce Lee

[![Bruce Lee Room Grid thumbnail](assets/examples/game_bruce_lee.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_bruce_lee_world_multi_charset_1x2_room_grid.vchar64proj)

/// caption
All 20 rooms of Datasoft's 1984 C64 classic *Bruce Lee* on one `5×4` Room Grid.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `128` (`1×2` Formulaic) · **Banks:** `3` · **Map:** `200×44`
- :material-star-outline: **Features:** `40×11` Room Grid (`R0..R19`), `3` named Charset Banks (*Pagoda & Caves*, *Fortress Interior*, *Wizard's Lair*), `16` per-room palettes, and `10` room bank overrides.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_bruce_lee_world_multi_charset_1x2_room_grid.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/Bruce_Lee){ .md-button }

### The Sacred Armour of Antiriad

[![Antiriad Underground Room Grid thumbnail](assets/examples/game_antiriad.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_antiriad_underground_multi_charset_4x4_room_grid.vchar64proj)

/// caption
Fifty connected underground rooms from *The Sacred Armour of Antiriad*.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`4×4` Arbitrary) · **Banks:** `7` · **Map:** `80×56`
- :material-star-outline: **Features:** `4×4` Arbitrary metatiles, `7` shared Charset Banks, `39` per-room VIC-II palettes (`RCOL`), and `31` room bank overrides (`RBNK`).

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_antiriad_underground_multi_charset_4x4_room_grid.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/The_Sacred_Armour_of_Antiriad){ .md-button }

### Cauldron II

[![Cauldron II Castle Room Grid thumbnail](assets/examples/game_cauldron2.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_cauldron2_castle_multi_charset_4x4_room_grid.vchar64proj)

/// caption
Full 128-room castle map from *Cauldron II: The Pumpkin Strikes Back*.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`4×4` Arbitrary) · **Banks:** `11` · **Map:** `90×130`
- :material-star-outline: **Features:** `9×26` Room Grid, `11` shared Charset Banks, `44` per-room palettes, and `98` room bank overrides.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_cauldron2_castle_multi_charset_4x4_room_grid.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/Cauldron_2){ .md-button }

### H.E.R.O.

[![H.E.R.O. ECM Caverns thumbnail](assets/examples/game_hero.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_hero_caverns_charset_ecm_multimap_room_grid.vchar64proj)

/// caption
All 12 cavern levels of Activision's *H.E.R.O.* in native Extended Color Mode.
///

- :material-grid: **Mode:** Extended Color (`ECM`) · **Tiles:** `256` (`1×1`) · **Maps:** `12` (`40×30` up to `40×120`)
- :material-star-outline: **Features:** Four ECM background banks (`$D021..$D024`), `40×15` Room Grid, `12` variable-size maps, and `9` per-map palette overrides.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_hero_caverns_charset_ecm_multimap_room_grid.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/H.E.R.O.){ .md-button }

### Hessian

[![Hessian Warehouse and Perimeter Yard thumbnail](assets/examples/game_hessian.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_hessian_multi_charset_4x4_multimap_room_grid.vchar64proj)

/// caption
All 16 connected Metroidvania levels (212 zones) from Covert Bitops's *Hessian* in one multi-bank project.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `55`–`192` per bank (`4×4` Arbitrary, `2,613` total) · **Banks:** `16` · **Maps:** `16` (`40×15` up to `250×42` and `210×52`)
- :material-star-outline: **Features:** `16` named Charset Banks (`BNKS` + `MBNK`), per-char Color RAM (`CHCL`), variable-size multi-map worlds, `10×1`-tile Room Grid, `407` per-zone room bank overrides (`RBNK`), and `912` per-zone VIC-II palette overrides (`RCOL`).

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_hessian_multi_charset_4x4_multimap_room_grid.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: Official Page](https://psytronik.itch.io/hessian){ .md-button }

### Montezuma's Revenge

[![Montezuma's Revenge Pyramid thumbnail](assets/examples/game_montezuma.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_montezuma_pyramid_charset_multimap_room_grid.vchar64proj)

/// caption
All 9 pyramid levels of *Montezuma's Revenge* laid out on a full Room Grid.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`1×1`) · **Maps:** `9` (`760×250` each)
- :material-star-outline: **Features:** Large multi-map Room Grid worlds with `8` per-map VIC-II palette overrides.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_montezuma_pyramid_charset_multimap_room_grid.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/Montezuma%27s_Revenge){ .md-button }

### Pitfall II: Lost Caverns

[![Pitfall II Lost Caverns thumbnail](assets/examples/game_pitfall2.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_pitfall2_caverns_charset_room_grid.vchar64proj)

/// caption
Complete connected cavern world of *Pitfall II: Lost Caverns*.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`1×1`) · **Map:** `320×192`
- :material-star-outline: **Features:** Full-world Room Grid (`8×8` rooms) with `8` per-room color overrides.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_pitfall2_caverns_charset_room_grid.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/Pitfall_II){ .md-button }

### Rescuing Orc

[![Rescuing Orc Room Grid thumbnail](assets/examples/game_rescuing_orc.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_rescuing_orc_charset_2x1_room_grid.vchar64proj)

/// caption
Sixty connected rooms from *Rescuing Orc* using `2×1` Arbitrary tiles.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `86` (`2×1` Arbitrary) · **Map:** `240×110`
- :material-star-outline: **Features:** Asymmetric `2×1` Arbitrary tileset and `12×5` Room Grid layout.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_rescuing_orc_charset_2x1_room_grid.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: Official Site](https://www.usebox.net/jjm/rescuing-orc/){ .md-button }

### Sherwood

[![Sherwood Room Grid thumbnail](assets/examples/game_sherwood_forest.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_sherwood_forest_multi_charset_2x2_room_grid.vchar64proj)

/// caption
Full 36-room (`9×4`) forest, village, castle, and cavern world from *Sherwood*.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `161` (`2×2` Arbitrary) · **Banks:** `10` · **Map:** `180×48`
- :material-star-outline: **Features:** `20×12`-tile Room Grid (`9×4` rooms), `10` shared Charset Banks (`BNKS`), per-char Color RAM (`CHCL`), `13` per-room palettes (`RCOL`), and `27` room bank overrides (`RBNK`).

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_sherwood_forest_multi_charset_2x2_room_grid.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: Official Page](https://psytronik.itch.io/sherwood){ .md-button }

### Zorro

[![Zorro Bitmap Room Grid thumbnail](assets/examples/game_zorro.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_zorro_world_bitmap_multimap_room_grid.vchar64proj)

/// caption
Full Pueblo, Well, and Catacombs world plus Title Screen from *Zorro*.
///

- :material-grid: **Mode:** Bitmap Multicolor · **Tiles:** `688` (`1×1`) · **Maps:** `2` (`360×110` and `40×22`)
- :material-star-outline: **Features:** Bitmap Multicolor Room Grid, variable map sizes, `9` per-room palettes, and `1` per-map color override.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_zorro_world_bitmap_multimap_room_grid.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/Zorro){ .md-button }

---

## Multi-Map & Multi-Bank Games

### Ghosts'n Goblins Arcade

[![Ghosts'n Goblins Arcade Stage 1-1 Graveyard thumbnail](assets/examples/game_ghosts_n_goblins_arcade.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_ghosts_n_goblins_arcade_multi_charset_multimap.vchar64proj)

/// caption
All 11 playable stage sections (Stages 1–7) plus the Overworld Stage Map from the C64 *Ghosts'n Goblins Arcade* port.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`1×1`) · **Banks:** `12` · **Maps:** `12`
- :material-star-outline: **Features:** `12` variable-size maps (`39×18` up to `108×146`), `12` dedicated Charset Banks (`BNKS` + `MBNK`), per-cell `$D800` Color RAM, and `10` per-map palette overrides (`MCOL`).

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_ghosts_n_goblins_arcade_multi_charset_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: CSDb](https://csdb.dk/release/?id=139257){ .md-button }

### Sam's Journey

[![Sam's Journey 1-01 Happy Grassland thumbnail](assets/examples/game_sams_journey.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_sams_journey_multi_charset_4x4_multimap.vchar64proj)

/// caption
All 63 gameplay areas (30 World 1–3 levels, 32 door-linked sub-areas, and the Intro Skydrop) from Knights of Bytes's *Sam's Journey* in one multi-bank project.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `140`–`193` per bank (`4×4` Arbitrary, `2,367` total) · **Banks:** `14` · **Maps:** `63` (`10×6` up to `235×14` and `26×78`)
- :material-star-outline: **Features:** `14` named Charset Banks (`BNKS` + `MBNK`), per-char Color RAM (`CHCL`), variable-size multi-map worlds across Lowlands, Midlands, and Highlands, and `59` per-map VIC-II palette overrides (`MCOL`).

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_sams_journey_multi_charset_4x4_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: Official Site](https://www.knightsofbytes.games/samsjourney/c64){ .md-button }

### Lemmings Reloaded

[![Lemmings Reloaded Fun 01 Just dig! thumbnail](assets/examples/game_lemmings_reloaded.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_lemmings_reloaded_multi_charset_multimap.vchar64proj)

/// caption
All 96 unique level terrains across Fun, Tricky, Taxing, Mayhem, and the 4 Holiday/Xmas Bonus stages from Lunatic Lab's *Lemmings Reloaded* (C64 EasyFlash) in one multi-bank project.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`1×1`) · **Banks:** `96` · **Maps:** `96` (`40×22` up to `186×22`)
- :material-star-outline: **Features:** `96` named Charset Banks (`BNKS` + `MBNK`), per-char Color RAM (`CHCL`), variable-width 22-row scrolling playfields, and `85` per-map VIC-II palette overrides (`MCOL`) including Light Blue `$0E` sky stages.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_lemmings_reloaded_multi_charset_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: Official Page](https://lunaticlab.itch.io/lemmings-reloaded){ .md-button }

### Maniac Mansion

[![Maniac Mansion Front of Mansion thumbnail](assets/examples/game_maniac_mansion.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_maniac_mansion_multi_charset_multimap.vchar64proj)

/// caption
All 52 rooms and cutscenes of Lucasfilm Games' *Maniac Mansion* in one project.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`1×1`) · **Banks:** `52` · **Maps:** `52`
- :material-star-outline: **Features:** `52` named maps with variable widths (`40×17` to `200×17`), `52` shared Charset Banks, and `50` per-map palettes.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_maniac_mansion_multi_charset_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/Maniac_Mansion){ .md-button }

### Zak McKracken

[![Zak McKracken Bedroom thumbnail](assets/examples/game_zak_mckracken.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_zak_mckracken_multi_charset_multimap.vchar64proj)

/// caption
All 56 graphical rooms from *Zak McKracken and the Alien Mindbenders*.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`1×1`) · **Banks:** `56` · **Maps:** `56`
- :material-star-outline: **Features:** `56` named maps, `56` shared Charset Banks, and `55` per-map palette overrides.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_zak_mckracken_multi_charset_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/Zak_McKracken_and_the_Alien_Mindbenders){ .md-button }

### Impossible Mission

[![Impossible Mission Room 01 thumbnail](assets/examples/game_impossible_mission.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_impossible_mission_multi_charset_multimap.vchar64proj)

/// caption
All 32 puzzle rooms, Elevator Corridor, and Pocket Computer HUD from *Impossible Mission*.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`1×1`) · **Banks:** `4` · **Maps:** `34`
- :material-star-outline: **Features:** `34` named maps sharing `4` Charset Banks and `33` per-map color overrides.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_impossible_mission_multi_charset_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/Impossible_Mission){ .md-button }

### Rick Dangerous

[![Rick Dangerous World 1 thumbnail](assets/examples/game_rick_dangerous.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_rick_dangerous_multi_charset_4x4_multimap.vchar64proj)

/// caption
All four worlds of *Rick Dangerous* (South America, Egypt, Castle, and Missile Base).
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `120` (`4×4` Arbitrary) · **Banks:** `2` · **Maps:** `4`
- :material-star-outline: **Features:** `4×4` Arbitrary metatiles across `4` variable-size worlds, `2` Charset Banks, and `3` per-map palettes.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_rick_dangerous_multi_charset_4x4_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/Rick_Dangerous){ .md-button }

### Commando

[![Commando Level 1 thumbnail](assets/examples/game_commando.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_commando_multi_charset_multimap.vchar64proj)

/// caption
Vertical scrolling jungle, fortress, and bridge stages from *Commando* Levels 1–3.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`1×1`) · **Banks:** `3` · **Maps:** `3` (`40×200` each)
- :material-star-outline: **Features:** Vertical scroller layout with `3` shared Charset Banks and per-map color overrides.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_commando_multi_charset_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/Commando){ .md-button }

### Bubble Bobble

[![Bubble Bobble Round 1 thumbnail](assets/examples/game_bubble_bobble.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_bubble_bobble_multi_charset_multimap.vchar64proj)

/// caption
All 100 single-screen rounds from *Bubble Bobble* in one project.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`1×1`) · **Banks:** `2` · **Maps:** `100` (`32×25` each)
- :material-star-outline: **Features:** `100` named maps sharing `2` Charset Banks and `94` per-map color overrides.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_bubble_bobble_multi_charset_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/Bubble_Bobble){ .md-button }

### Wonder Boy

[![Wonder Boy Area 1 thumbnail](assets/examples/game_wonderboy.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_wonderboy_multi_charset_multimap.vchar64proj)

/// caption
Four themed scrolling areas from *Wonder Boy* (Forest, Ocean, Cave, and Castle).
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`1×1`) · **Banks:** `4` · **Maps:** `4` (`552×22` each)
- :material-star-outline: **Features:** Wide horizontal scrolling maps with `4` Charset Banks and `3` per-map palettes.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_wonderboy_multi_charset_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/Wonder_Boy){ .md-button }

### 1943: The Battle of Midway

[![1943 Carrier 43 thumbnail](assets/examples/game_1943.png){ width="340" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_1943_charset_multimap.vchar64proj)

/// caption
All 17 tall vertical scrolling stages from *1943: The Battle of Midway*.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`1×1`) · **Maps:** `17` (`20×303` to `20×439`)
- :material-star-outline: **Features:** Variable-height multi-map vertical scrollers (`17` stages) with per-map palette override.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_1943_charset_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: Lemon64](https://www.lemon64.com/game/1943-the-battle-of-midway){ .md-button }

### Boulder Dash

[![Boulder Dash Cave A thumbnail](assets/examples/game_boulder_dash.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_boulder_dash_charset_2x2_multimap.vchar64proj)

/// caption
All 20 caves (Caves A–P plus Intermissions) from *Boulder Dash*.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `20` (`2×2` Arbitrary) · **Maps:** `20` (`40×22` each)
- :material-star-outline: **Features:** Compact 20-tile `2×2` Arbitrary tileset reused across `20` maps with `19` per-map color overrides.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_boulder_dash_charset_2x2_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/Boulder_Dash){ .md-button }

### The Great Giana Sisters

[![The Great Giana Sisters Stage 01 thumbnail](assets/examples/game_giana_sisters.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_giana_sisters_charset_multimap.vchar64proj)

/// caption
All 39 overworld, underground, and bonus stages from *The Great Giana Sisters*.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`1×1`) · **Maps:** `39` (`256×20` each)
- :material-star-outline: **Features:** `39` horizontal scrolling maps sharing one charset with `21` per-map color overrides.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_giana_sisters_charset_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/The_Great_Giana_Sisters){ .md-button }

### Super Mario Bros.

[![Super Mario Bros. World 1-1 thumbnail](assets/examples/game_super_mario_bros.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_super_mario_bros_charset_2x2_multimap.vchar64proj)

/// caption
All 34 scrolling worlds from the C64 conversion of *Super Mario Bros.*.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `102` (`2×2` Arbitrary) · **Maps:** `34`
- :material-star-outline: **Features:** `2×2` Arbitrary tileset across `34` variable-width scrolling maps with `19` per-map palettes.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_super_mario_bros_charset_2x2_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.de/wiki/Super_Mario_Bros_64){ .md-button }

### The Goonies

[![The Goonies Stage 1 thumbnail](assets/examples/game_goonies.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_goonies_bitmap_multimap.vchar64proj)

/// caption
Ten full-screen multicolor bitmap stages from Datasoft's *The Goonies*.
///

- :material-grid: **Mode:** Bitmap Multicolor · **Tiles:** `2,585` (`1×1`) · **Maps:** `10` (`40×22` each)
- :material-star-outline: **Features:** High-capacity Bitmap Multicolor mode with Screen RAM and `$D800` Color RAM planes across `10` maps.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_goonies_bitmap_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/The_Goonies){ .md-button }

### Lode Runner

[![Lode Runner Level 1 thumbnail](assets/examples/game_lode_runner.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_lode_runner_bitmap_multimap.vchar64proj)

/// caption
Eighteen multicolor bitmap levels from Brøderbund's *Lode Runner*.
///

- :material-grid: **Mode:** Bitmap Multicolor · **Tiles:** `1,244` (`1×1`) · **Maps:** `18` (`40×23` each)
- :material-star-outline: **Features:** Multi-map Bitmap Multicolor project with `1,244` deduplicated `8×8` cells.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_lode_runner_bitmap_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/Lode_Runner){ .md-button }

### Henry's House

[![Henry's House Entrance thumbnail](assets/examples/game_henrys_house.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_henrys_house_multi_charset_multimap.vchar64proj)

/// caption
All 8 house rooms, the Finale, and the Title Screen from English Software's *Henry's House* in one multi-bank project.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`1×1`) · **Banks:** `10` · **Maps:** `10` (`40×22` each)
- :material-star-outline: **Features:** `10` named Charset Banks (`BNKS` + `MBNK`), per-cell `$D800` Color RAM, and `9` per-map VIC-II palette overrides (`MCOL`).

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_henrys_house_multi_charset_multimap.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: C64-Wiki](https://www.c64-wiki.com/wiki/Henry%27s_House){ .md-button }

---

## Single-Map Examples & C64 Loader

### World Cup Carnival

[![World Cup Carnival Stadium thumbnail](assets/examples/game_world_cup_carnival.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_world_cup_carnival_charset.vchar64proj)

/// caption
Scrolling stadium pitch and grandstands from *World Cup Carnival*.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`1×1`) · **Map:** `128×32`
- :material-star-outline: **Features:** Wide multicolor scrolling field in a single `2 KiB` charset.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/game_world_cup_carnival_charset.vchar64proj){ .md-button .md-button--primary }
[:material-open-in-new: Lemon64](https://www.lemon64.com/game/world-cup-carnival-mexico-86){ .md-button }

### PVM Logo & C64 Loader

[![PVM Logo thumbnail](assets/examples/c64_loader_pvm_logo.png){ width="520" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/c64_loader/pvm_logo.vchar64proj)

/// caption
Multicolor PVM logo paired with a complete 6502 C64 loader and `Makefile`.
///

- :material-grid: **Mode:** Text Multicolor · **Tiles:** `256` (`1×1`) · **Map:** `40×11`
- :material-star-outline: **Features:** End-to-end export to 6502 assembly (`logo-charset.s`, `logo-map.s`, `logo-colors.s`) and runnable `loader.prg`.

[:material-github: Project (.vchar64proj)](https://github.com/ricardoquesada/vchar64/blob/main/examples/c64_loader/pvm_logo.vchar64proj){ .md-button .md-button--primary }
[:material-folder-outline: C64 Loader Folder](https://github.com/ricardoquesada/vchar64/tree/main/examples/c64_loader){ .md-button }

---

## Classic & Demoscene Fonts

Every font project below opens directly in **Charset Design** layout (`View -> Layouts -> Charset Design`) for pixel editing and raw `2 KiB` export:

| Font | Preview | Mode & Tile Size | Project |
| :--- | :--- | :--- | :--- |
| **TrueType Font & Kerning** | [![TrueType Font and Kerning](assets/examples/demo_ttf_font_kerning_2x2.png){ width="240" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_ttf_font_kerning_2x2.vchar64proj) | Hi-Res · `2×2` Arbitrary (`47` tiles, `383` [kerning](import_and_ripper.md#import-truetype-fonts-and-font-kerning) pairs) | [`demo_ttf_font_kerning_2x2.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_ttf_font_kerning_2x2.vchar64proj) |
| **Atari 8-Bit Profile & Key Map** | [![Atari 8-Bit Profile and Key Map](assets/examples/demo_atari_profile_keymap.png){ width="240" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_atari_profile_keymap.vchar64proj) | Atari ANTIC Hi-Res · `1×1` (`256` tiles, [`atari` profile & key map](hardware_and_keymaps.md)) | [`demo_atari_profile_keymap.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_atari_profile_keymap.vchar64proj) |
| **Doppel** | [![Doppel 2x2](assets/examples/font_doppel_2x2.png){ width="240" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_doppel_2x2.vchar64proj) | Multicolor · `2×2` (`64` tiles) | [`font_doppel_2x2.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_doppel_2x2.vchar64proj) |
| **Astra** | [![Astra 2x2](assets/examples/font_astra_2x2.png){ width="240" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_astra_2x2.vchar64proj) | Hi-Res · `2×2` (`64` tiles) | [`font_astra_2x2.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_astra_2x2.vchar64proj) |
| **Boulder Dash** | [![Boulder Dash 1x2](assets/examples/font_boulderdash_1x2.png){ width="240" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_boulderdash_1x2.vchar64proj) | Hi-Res · `2×1` (`128` tiles) | [`font_boulderdash_1x2.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_boulderdash_1x2.vchar64proj) |
| **Broadway** | [![Broadway 2x2](assets/examples/font_broadway_2x2.png){ width="240" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_broadway_2x2.vchar64proj) | Hi-Res · `2×2` (`64` tiles) | [`font_broadway_2x2.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_broadway_2x2.vchar64proj) |
| **Caren** | [![Caren 1x2](assets/examples/font_caren_1x2.png){ width="200" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_caren_1x2.vchar64proj) | Hi-Res · `1×2` (`128` tiles) | [`font_caren_1x2.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_caren_1x2.vchar64proj) |
| **Comic Sans** | [![Comic Sans 8x7](assets/examples/font_comic_sans_8x7.png){ width="240" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_comic_sans_8x7.vchar64proj) | Hi-Res · `7×8` Arbitrary (`95` tiles) | [`font_comic_sans_8x7.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_comic_sans_8x7.vchar64proj) |
| **Cuneiform** | [![Cuneiform 2x2](assets/examples/font_cuneiform_2x2.png){ width="240" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_cuneiform_2x2.vchar64proj) | Hi-Res · `2×2` (`64` tiles) | [`font_cuneiform_2x2.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_cuneiform_2x2.vchar64proj) |
| **H.E.R.O. (Atari)** | [![H.E.R.O. Atari 1x1](assets/examples/font_hero_atari_1x1.png){ width="240" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_hero_atari_1x1.vchar64proj) | Hi-Res · `1×1` (`256` tiles) | [`font_hero_atari_1x1.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_hero_atari_1x1.vchar64proj) |
| **Ianmic02** | [![Ianmic02 2x2](assets/examples/font_ianmic02_2x2.png){ width="240" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_ianmic02_2x2.vchar64proj) | Multicolor · `2×2` (`64` tiles) | [`font_ianmic02_2x2.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_ianmic02_2x2.vchar64proj) |
| **Rambo** | [![Rambo 2x2](assets/examples/font_rambo_2x2.png){ width="240" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_rambo_2x2.vchar64proj) | Hi-Res · `2×2` (`64` tiles) | [`font_rambo_2x2.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_rambo_2x2.vchar64proj) |
| **Reset 04** | [![Reset 04 2x3](assets/examples/font_reset04_2x3.png){ width="240" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_reset04_2x3.vchar64proj) | Multicolor · `2×3` (`42` tiles) | [`font_reset04_2x3.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_reset04_2x3.vchar64proj) |
| **Reset 06** | [![Reset 06 3x3](assets/examples/font_reset06_3x3.png){ width="240" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_reset06_3x3.vchar64proj) | Multicolor · `3×3` (`28` tiles) | [`font_reset06_3x3.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_reset06_3x3.vchar64proj) |
| **Reset 07** | [![Reset 07 2x2](assets/examples/font_reset07_2x2.png){ width="240" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_reset07_2x2.vchar64proj) | Multicolor · `2×2` (`64` tiles) | [`font_reset07_2x2.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_reset07_2x2.vchar64proj) |
| **Unknown** | [![Unknown 2x2](assets/examples/font_unknown_2x2.png){ width="240" loading=lazy }](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_unknown_2x2.vchar64proj) | Hi-Res · `2×2` (`64` tiles) | [`font_unknown_2x2.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/font_unknown_2x2.vchar64proj) |
