---
icon: material/wall
description: Create 4-bit Edge (NESW) and Corner (Wang) Terrain Sets and paint self-connecting dungeon walls, roads, and coastlines automatically.
---

# Terrains & Autotiling

Drawing connected walls, pipes, rivers, or coastlines one tile at a time is slow. Every corner, T-junction, end-cap, and straight segment needs a different tile from your Tileset.

VChar64's **Terrain Brush** (++a++) implements **4-bit Autotiling** sized for C64 character budgets (at most `16` patterns per terrain). When you paint a cell, VChar64 selects the matching tile for that cell and all adjacent neighbors automatically.

---

## Use Cases: Edge 4-Bit vs. Corner 4-Bit (Wang)

Terrains are an **authoring tool** that writes regular tile indices directly into your map. Your C64 game needs **zero extra runtime code or RAM** to use autotiled maps.

Pick the matching mode that fits your artwork:

| Mode | Matches On | Max Tiles | Best C64 Use Cases |
| :--- | :--- | :--- | :--- |
| **Edge 4-bit (`NESW`)** | `North`, `East`, `South`, `West` edges (`4` neighbors) | `16` | Dungeon walls, brick mazes, factory pipes, city roads, wooden fences, circuit traces. |
| **Corner 4-bit (`Wang`)** | `NW`, `NE`, `SW`, `SE` corners (`8` neighbors) | `16` (for 2-terrain transitions) | Organic grass-to-dirt islands, lake shorelines, cliff plateaus, snow banks, sand dunes. |

### Concrete Examples

- **Top-down dungeon or maze (`Edge 4-bit`)**: Paint corridors in seconds. Intersections become T-junctions or 4-way crosses automatically, and right-clicking cuts clean doorways.
- **Overworld RPG island (`Corner 4-bit`)**: Paint a Grass terrain on top of a Water background. Smooth rounded coastlines and diagonal bays appear automatically around every stroke.
- **Small character budgets (`Partial sets`)**: Have only `6` or `8` wall tiles left in your 256-char budget? Tag only the tiles you drew. VChar64 picks the nearest matching pattern automatically.

!!! tip "Partial sets work automatically"
    You do not need all 16 tiles to start autotiling. When a pattern is missing, VChar64 picks the tagged tile with the smallest Hamming distance (fewest mismatched edges or corners). The Terrain Editor shows your exact coverage (`X / 16 patterns tagged`) at the bottom.

---

## Step-by-Step: Create and Paint with Terrains

### 1. Open the Terrain Editor

Open **Edit Terrain Sets** in either of two ways:

- Press ++a++ to select **Terrain Brush**, then click **Edit Terrain Sets...** in the contextual Terrain bar below the Map toolbar.
- Select `Map -> Edit Terrain Sets...` from the top menu.

### 2. Create a Terrain Set and Name Terrains

1. Click **`+ Edge 4-bit`** (for walls or roads) or **`+ Corner 4-bit`** (for organic transitions).
2. Double-click the set name in **Terrain Sets** to rename it (for example, `Dungeon Walls`).
3. Set `Erase Tile` to the tile index that **Right-click** writes when you delete terrain (usually `0`, your empty floor tile). Check the small index badge in the top-left corner of each tile on the right.
4. Double-click `1: Terrain 1` under **Terrains in Set** to rename it (for example, `Stone Wall`).
5. Click **Color** to pick its overlay color, or click **`+ Terrain`** to add more terrains to the set (up to `15`).

### 3. Tag Tiles on the Right-Hand Grid

Hover over a tile in the right-hand grid to see a white highlight of the zone your next click toggles. A tooltip shows the tile index and zone name:

=== "Edge 4-bit Mode (NESW)"

    - **Left-click near the Top, Right, Bottom, or Left edge** of a tile to toggle connection to the **North, East, South, or West** neighbor.
    - **Left-click the center** of a tile to mark an isolated tile (zero neighbors, bitmask `0000`).
    - **Right-click** any tile to clear its tag.

=== "Corner 4-bit Mode (Wang)"

    - **Left-click any of the four quadrants** (`NW`, `NE`, `SW`, `SE`) to assign the active terrain to that corner. Click again to clear it.
    - **Right-click** a quadrant to clear only that corner.

Check the coverage readout at the bottom:

> `Coverage for "Stone Wall": 16 / 16 patterns tagged (partial sets auto-match nearest neighbor).`

Click **OK** to save your Terrain Sets into the `.vchar64proj` v6 file ([`"TRRN"` chunk](file_format.md#trrn-terrain-sets-autotiling), undoable with ++ctrl+z++).

![Terrain Editor Dialog](assets/screenshot_terrain_editor.png)

/// caption
Terrain Editor showing the 16-pattern Edge 4-bit `Stone Wall` set in [`examples/demo_autotiling_edges_dungeon.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_autotiling_edges_dungeon.vchar64proj) with tile index badges (`0..16`) and N, E, S, and W tags.
///

### 4. Paint and Delete Live on the Map

1. Press ++a++ (or click the **Terrain** icon on the Map toolbar).
2. Choose your terrain in the **Terrain:** dropdown inside the contextual Terrain bar below the Map toolbar (for example, `Dungeon Walls: Stone Wall`).
3. **Left-click or drag** on the Map canvas. The hovered cell highlights in the terrain color, and every painted cell and neighbor updates to the matching wall, corner, or junction.
4. **Right-click or drag** to delete terrain back to your `Erase Tile`. Adjacent wall tiles close their open edges automatically.
5. Each continuous drag records as a single Undo step (++ctrl+z++).

![Autotiled Dungeon Map](assets/screenshot_terrain_painted.png)

/// caption
Connected stone dungeon painted with Terrain Brush (++a++) in [`examples/demo_autotiling_edges_dungeon.vchar64proj`](https://github.com/ricardoquesada/vchar64/blob/main/examples/demo_autotiling_edges_dungeon.vchar64proj).
///

---

## Troubleshooting

- **"No Terrain Sets defined yet"**: Click **Edit Terrain Sets...** in the contextual bar and create a set first.
- **"Terrain Set has no tagged tiles"**: Open **Edit Terrain Sets...** and left-click at least one tile's edges or corners on the right-hand grid before painting.
- **Right-click leaves the wrong floor tile**: Open **Edit Terrain Sets...**. Check your floor tile's top-left index badge, and set `Erase Tile` to that number.
