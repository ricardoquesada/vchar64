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

#ifndef VCHAR64_CORE_DOCUMENTIMAGERENDERER_H_
#define VCHAR64_CORE_DOCUMENTIMAGERENDERER_H_

#include <cstdint>
#include <vector>

#include <QImage>
#include <QPoint>
#include <QRgb>

class State;

// Display-server-free `QImage` rasterizer for charset, tileset, and map
// rendering and PNG exports. Uses pure CPU `QImage::Format_ARGB32` scanlines so
// exports and caches execute identically in GUI sessions and under
// `QTEST_GUILESS_MAIN`.
class DocumentImageRenderer {
public:
    // Renders charset glyphs for `bankIndex` (active bank when `< 0`) as a
    // `columns`-column character sheet
    // (`(columns * 8) x (ceil(resolvedChars / columns) * 8)` pixels). When
    // `maxChars > 0`, renders `maxChars` slots instead of
    // `state.activeCharCountForBank(bankIndex)`. When `transparentBackground`
    // is true, background pen (`00` / `0`) pixels emit `alpha == 0`.
    [[nodiscard]] static QImage renderCharset(
        const State& state,
        bool transparentBackground = false,
        int roomIndex = -1,
        int columns = 32,
        int maxChars = -1,
        int bankIndex = -1);

    // Renders all active tiles arranged in `max(1, 32 / tw)` columns. When
    // `transparentBackground` is true, background pen pixels emit `alpha == 0`.
    [[nodiscard]] static QImage renderTileset(
        const State& state,
        bool transparentBackground = false,
        int bankIndex = -1);

    // Renders map `mapIndex` at `(mapWidth * tw * 8) x (mapHeight * th * 8)`
    // pixels. When `transparentBackground` is true, background pen pixels emit
    // `alpha == 0`.
    [[nodiscard]] static QImage renderMap(const State& state, int mapIndex, bool transparentBackground = false);

    // Renders the active map at `(mapWidth * tw * 8) x (mapHeight * th * 8)`
    // pixels. When `transparentBackground` is true, background pen pixels emit
    // `alpha == 0`.
    [[nodiscard]] static QImage renderMap(const State& state, bool transparentBackground = false);

    // Incrementally re-rasterizes only the character indices in `charIndices`
    // into an existing 32-column charset sheet `image`. Uses a single linear
    // tile-table scan when `charIndices.size() > 1` in Arbitrary `PER_TILE`
    // mode so multi-char dirty updates stay linear in tile-table size.
    static void drawCharsetChars(
        const State& state,
        QImage& image,
        const std::vector<int>& charIndices,
        bool transparentBackground = false,
        int roomIndex = -1);

    // Rasterizes a single 8x8 character glyph (`charIndex`) into `image` at
    // `(destPixelX, destPixelY)`. Supports `QImage::Format_ARGB32` and
    // `QImage::Format_ARGB32_Premultiplied` targets identically because all
    // palette colors are opaque (`alpha == 255`) and transparent background is
    // `0x00000000`. Fills out-of-range `charIndex` cells with the resolved
    // background color so reused atlas slots never leak stale pixels.
    static void drawCharToImage(
        const State& state,
        QImage& image,
        int destPixelX,
        int destPixelY,
        int charIndex,
        int tileIndex,
        bool transparentBackground = false,
        int forcedForegroundColor = -1,
        int forcedScreenColor = -1,
        int roomIndex = -1,
        int bankIndex = -1);

    // Rasterizes a caller-supplied 8-byte glyph (`glyphBytes`, such as an
    // evaluated pixel-cycled animation frame) into `target` at `(destX, destY)`
    // using direct ARGB32 scanlines. Resolves all five VIC-II display modes
    // (Hi-Res, Multicolor including Color RAM bit-3 gating, Extended Color
    // 4-bank backgrounds, Bitmap Hi-Res, and Bitmap Multicolor) and all four
    // foreground color modes (`GLOBAL`, `PER_TILE`, `PER_CHAR`, `PER_CHAR_DEF`).
    // When `mapCoord.x() >= 0 && mapCoord.y() >= 0` in `FOREGROUND_COLOR_PER_CHAR`
    // mode, samples per-cell `$D800` and Bitmap Screen RAM colors from
    // `mapIndex` (active map when `< 0`).
    static void drawCharGlyphToImage(
        const State& state,
        QImage& target,
        int destX,
        int destY,
        const uint8_t glyphBytes[8],
        int charIndex,
        int tileIndex = -1,
        int mapIndex = -1,
        const QPoint& mapCoord = QPoint(-1, -1),
        int bankIndex = -1);

    // Rasterizes all `tileWidth x tileHeight` sub-characters of `tileIndex`
    // into `image` starting at pixel coordinates `(destPixelX, destPixelY)`.
    // Supports all five VIC-II modes (Hi-Res, Multicolor, Extended Color,
    // Bitmap Hi-Res, and Bitmap Multicolor). When `forcedForegroundColor >= 0`,
    // overrides the 4-bit `$D800` Color RAM nibble; when
    // `forcedScreenColor >= 0`, overrides the packed `(VmxHi << 4) | VmxLo`
    // Screen RAM byte in Bitmap modes. When `roomIndex >= 0`, resolves
    // room-level color overrides before map/base colors. Used by
    // `TileAtlasCache` and `MapWidget`.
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
        int forcedScreenColor = -1,
        int roomIndex = -1,
        int bankIndex = -1);

    // Samples representative pixel `(4, 4)` of the center sub-character of
    // `tileIndex` at `mapCell` across all five VIC-II modes without allocating
    // an atlas (respecting per-room color overrides when Room Grid is enabled).
    [[nodiscard]] static QRgb sampleTileCenterPixel(
        const State& state,
        int tileIndex,
        const QPoint& mapCell,
        bool usePerCharColors,
        QRgb globalBgRgb);

    // Samples representative pixel `(4, 4)` of the center sub-character of
    // `tileIndex` in `bankIndex` (active bank when `< 0`) across all five VIC-II
    // modes without allocating an atlas or performing map room-bank lookup. When
    // `roomIndex >= 0`, applies that room's VIC-II pen overrides.
    [[nodiscard]] static QRgb sampleTileCenterPixelForBank(
        const State& state,
        int bankIndex,
        int tileIndex,
        int roomIndex = -1);

    // Rasterizes a 1-pixel-per-sub-character (`tileWidth x tileHeight`)
    // micro-thumbnail into `microBuffer` when each 8x8 character shrinks to
    // <= 1 screen pixel. When `roomIndex >= 0`, resolves room-level color
    // overrides before map/base colors.
    static void rasterizeTileMicroThumbnail(
        const State& state,
        QImage& microBuffer,
        int tileIndex,
        int tileWidth,
        int tileHeight,
        int forcedForegroundColor,
        int forcedScreenColor,
        QRgb globalBgRgb,
        int roomIndex = -1,
        int bankIndex = -1);
};

#endif // VCHAR64_CORE_DOCUMENTIMAGERENDERER_H_
