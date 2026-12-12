/****************************************************************************
Copyright 2026 Ricardo Quesada

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
****************************************************************************/

#pragma once

/**
 * @file documentimagerenderer.h
 * @brief Display-server-free `QImage` rasterizer for charset, tileset, and map PNG exports.
 *
 * Eliminates the legacy coupling where `State::exportPNG` grabbed pixels from live
 * `TilesetWidget*` and `MapWidget*` UI instances. Uses pure CPU `QImage::Format_ARGB32`
 * scanlines so PNG exports execute identically in GUI sessions and under `QTEST_GUILESS_MAIN`.
 */

#include <QImage>

class State;

/**
 * @brief Pure headless `QImage` rasterizer for charset, tileset, and map PNG exports.
 */
class DocumentImageRenderer {
public:
    /**
     * @brief Renders all active charset glyphs as a `32`-column character sheet
     *        (`256 x (ceil(activeCharCount() / 32) * 8)` pixels).
     * @param state Source document providing charset bytes and VIC-II color modes.
     * @param transparentBackground When `true`, background pen (`00` / `0`) pixels emit `alpha == 0`.
     */
    [[nodiscard]] static QImage renderCharset(const State& state, bool transparentBackground = false);

    /**
     * @brief Renders all active tiles arranged in `max(1, 32 / tw)` columns.
     * @param state Source document providing charset, tile dimensions/interleaving, and Color RAM.
     * @param transparentBackground When `true`, background pen pixels emit `alpha == 0`.
     */
    [[nodiscard]] static QImage renderTileset(const State& state, bool transparentBackground = false);

    /**
     * @brief Renders map `mapIndex` at `(mapWidth * tw * 8) x (mapHeight * th * 8)` pixels.
     * @param state Source document providing map cells, tileset geometry, and VIC-II pens.
     * @param mapIndex Zero-based index of the map to rasterize.
     * @param transparentBackground When `true`, background pen pixels emit `alpha == 0`.
     */
    [[nodiscard]] static QImage renderMap(const State& state, int mapIndex, bool transparentBackground = false);

    /**
     * @brief Renders the active map at `(mapWidth * tw * 8) x (mapHeight * th * 8)` pixels.
     * @param state Source document providing map cells, tileset geometry, and VIC-II pens.
     * @param transparentBackground When `true`, background pen pixels emit `alpha == 0`.
     */
    [[nodiscard]] static QImage renderMap(const State& state, bool transparentBackground = false);

    /**
     * @brief Rasterizes all `tileWidth x tileHeight` sub-characters of `tileIndex` into `image`
     *        starting at pixel coordinates `(destPixelX, destPixelY)`.
     *
     * Supports all 5 VIC-II modes (`Hi-Res`, `Multicolor`, `Extended Color`, `Bitmap Hi-Res`,
     * and `Bitmap Multicolor`). When `forcedForegroundColor >= 0`, overrides the 4-bit `$D800`
     * Color RAM nibble; when `forcedScreenColor >= 0`, overrides the packed `(VmxHi << 4) | VmxLo`
     * Screen RAM byte in Bitmap modes. Used by `MapWidget` for direct Bitmap `PER_CHAR` rendering.
     */
    static void drawTileToImage(
        const State& state,
        QImage& image,
        int destPixelX,
        int destPixelY,
        int tileIndex,
        int tileWidth,
        int tileHeight,
        bool transparentBackground = false,
        int forcedForegroundColor = -1,
        int forcedScreenColor = -1);
};

namespace vchar64 {
using ::DocumentImageRenderer;
} // namespace vchar64
