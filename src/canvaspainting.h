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

#ifndef VCHAR64_CANVASPAINTING_H_
#define VCHAR64_CANVASPAINTING_H_

// Shared canvas rendering primitives for MapWidget, ViceViewportCanvas,
// TilesetWidget, and CharsetWidget (`vchar64_ui`).

#include <cstdint>
#include <vector>

#include <QImage>
#include <QPoint>
#include <QRectF>
#include <QRgb>
#include <QSize>
#include <QtGlobal>

QT_BEGIN_NAMESPACE
class QPainter;
QT_END_NAMESPACE

class State;
class TileAtlasCache;

namespace vchar64 {
struct GridSelection;
struct MaterialPalette;
} // namespace vchar64

namespace vchar64::ui {

// Parameters describing a visible tile-grid region (screen map, world map, or
// tileset sheet) to paint in content coordinates.
struct TileGridPaintParams {
    const State* state = nullptr;
    TileAtlasCache* atlasCache = nullptr;
    // Optional per-bank sourceTile -> resolvedTile lookup tables for multi-bank
    // maps (indexed by bank index; nullptr = identity).
    const std::vector<std::vector<uint16_t>>* animatedTileLutsByBank = nullptr;
    bool isTilesetGrid = false;
    QSize gridSize;
    int startCol = 0;
    int endCol = 0;
    int startRow = 0;
    int endRow = 0;
    int tileWidth = 1;
    int tileHeight = 1;
    int maxTiles = 1;
    qreal zoom = 1.0;
    int viewportWidth = 1;
    int viewportHeight = 1;
    bool useDirectViewport = false;
    bool useZoomedOutSampler = false;
    bool useMicroThumbnail = false;
    bool usePerCharColors = false;
    QRgb backgroundRgb = 0;
    QRgb backgroundRgba = 0;
    // Optional caller-owned single-tile scratch buffer reused by
    // `RenderTileGridToBuffer()` for room/bank override fallback cells
    // (falls back to a local `QImage` when null).
    QImage* roomScratchImage = nullptr;
};

// Reusable caller-owned scratch images avoiding per-frame heap allocations.
struct TileGridScratchBuffers {
    QImage* zoomedOut = nullptr;
    QImage* tile = nullptr;
    QImage* tileMicro = nullptr;
};

// Resizes `buffer` only when its dimensions or pixel format change. Returns
// true when `buffer` is valid and ready for painting.
[[nodiscard]] bool EnsureCanvasScratchBuffer(
    QImage& buffer,
    int pixelWidth,
    int pixelHeight,
    QImage::Format format = QImage::Format_ARGB32_Premultiplied);

// Paints subtle content-aligned CRT scanlines across `[firstPixelY, lastPixelY)`
// spanning `[left, left + width)`.
void PaintCrtContentScanlines(
    QPainter& painter,
    qreal left,
    qreal width,
    int firstPixelY,
    int lastPixelY);

// Renders visible tile cells of `params` into `targetBuffer` (starting at
// pixel `(0, 0)`) using either direct `DocumentImageRenderer` rendering or
// cached `TileAtlasCache` blits. Used by CRT PAL preview passes.
void RenderTileGridToBuffer(
    const TileGridPaintParams& params,
    QImage& targetBuffer);

// Paints visible tile cells of `params` directly onto `painter` using the
// appropriate non-CRT tier (zoomed-out center-pixel sampler, direct scratch
// tile buffer, or cached tile atlas).
void PaintTileGridNonCrt(
    QPainter& painter,
    const TileGridPaintParams& params,
    const TileGridScratchBuffers& buffers);

// Paints one 8x8 character cell's Material Vision translucent fill and optional
// hex material ID label inside `charRect`. Caller sets the label font once.
void PaintMaterialVisionCharCell(
    QPainter& painter,
    const QRectF& charRect,
    uint8_t materialId,
    const vchar64::MaterialPalette& palette,
    bool drawLabels);

// Paints the 3 px cosmetic focus border around a character-grid widget
// (`charColumns x charRows` 8x8 cells inset by `offset` logical pixels).
void PaintGridFocusFrame(
    QPainter& painter,
    int charColumns,
    int charRows,
    int offset);

// Paints the 2 px cosmetic selection marquee (or single-cell cursor outline)
// over a cell grid inset by `offset` logical pixels.
void PaintGridSelectionMarquee(
    QPainter& painter,
    const vchar64::GridSelection& selection,
    const QPoint& cursorPos,
    int cellPixelWidth,
    int cellPixelHeight,
    int offset);

} // namespace vchar64::ui

#endif // VCHAR64_CANVASPAINTING_H_
