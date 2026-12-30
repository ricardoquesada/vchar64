/****************************************************************************
Copyright 2015-2026 Ricardo Quesada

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

#ifndef VCHAR64_TILESETWIDGET_H_
#define VCHAR64_TILESETWIDGET_H_

#include <optional>
#include <vector>

#include <QEvent>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QObject>
#include <QPaintEvent>
#include <QPainter>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QShowEvent>
#include <QSize>
#include <QWidget>
#include <QtGlobal>

#include "core/gridselection.h"
#include "core/tileatlascache.h"
#include "core/tilestamp.h"
#include "state.h"
#include "zoomableview.h"

// Displays all addressable tiles (1..4,096) of the active document in a
// responsive zoomable grid.
//
// Reflows the column count dynamically to fill the enclosing `QScrollArea`
// viewport width at the active magnification so wide docks pack tiles
// horizontally across any tile size (1x1 through 32x32). Uses `TileAtlasCache`
// when the sheet fits within the 64 MiB cap, or falls back to a reusable
// single-tile scratch buffer (<= 256 KiB) while clipping tiles and grid lines
// to exposed rows. Pinch and `Cmd`+scroll zoom route through
// `ScrollAreaZoomController` and remain capped below `QWIDGETSIZE_MAX`.
class TilesetWidget : public QWidget, public ZoomableView {
    Q_OBJECT

public:
    explicit TilesetWidget(QWidget* parent = nullptr);

    // Populates `copyRange` (`CopyRange::TILES`) for the active tile or
    // Shift-drag selection.
    void getSelectionRange(State::CopyRange* copyRange) const;
    void enableGrid(bool enabled);
    void enableMaterialVision(bool enabled);
    void setHighlightedTiles(std::vector<int> tileIndices);
    void clearHighlightedTiles();
    [[nodiscard]] vchar64::TileStamp buildStampFromSelection() const;
    [[nodiscard]] qreal zoomFactor() const override { return _zoomLevel; }
    // Clamps to browser limits and `maxSafeZoomForZoom()`, reflowing columns
    // and anchoring scrollbars around `anchorPx`.
    void setZoomFactor(qreal zoom, std::optional<QPointF> anchorPx) override;
    // Fits all addressable tiles inside the scroll-area viewport without
    // scrolling.
    void zoomToFit() override;

public slots:
    // Rebinds the dock to `state` (or `nullptr`) and invalidates `_atlasCache`.
    void setActiveState(State* state);
    void onTileIndexUpdated(int selectedTileIndex);
    void onTilePropertiesUpdated();
    void onTileCompositionUpdated(int tileIndex);
    void onCharacterModeChanged(State::CharacterMode mode);
    void onMulticolorModeToggled(bool state);
    void onColorPropertiesUpdated(int pen);
    void onTileColorUpdated(int tileIndex);
    void onCharColorUpdated(int charIndex);
    void onCharMaterialUpdated(int charIndex);
    void onMaterialPaletteUpdated();
    void onTileUpdated(int tileIndex);
    void onBytesUpdated(int pos, int count);
    void onCharsetUpdated();

signals:
    // Emitted after the magnification changes (logical px per C64 px).
    void zoomChanged(qreal zoom);
    // Emitted when a multi-tile selection in the tileset defines a Map brush
    // stamp.
    void stampSelected(const vchar64::TileStamp& stamp);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void changeEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    [[nodiscard]] QSize sizeHint() const override;

    void paintFocus(QPainter& painter);
    void paintSelectedTile(QPainter& painter);

private:
    void attachToScrollAreaViewport();
    [[nodiscard]] int availableViewportWidthPx() const noexcept;
    [[nodiscard]] QSize activeTileCharSize() const noexcept;
    // Returns the maximum zoom factor that keeps reflowed widget dimensions
    // safely below `QWIDGETSIZE_MAX`.
    [[nodiscard]] qreal maxSafeZoomForZoom(qreal requestedZoom) const noexcept;
    void syncCursorToState(bool columnsChanged);
    void relayoutForViewport(bool preserveScroll);
    void updateGeometryMetrics();
    [[nodiscard]] QPoint mapMousePositionToCell(const QPoint& position, int tileWidth, int tileHeight) const noexcept;

    QPointer<State> _activeState;
    QPointer<QWidget> _watchedViewport;
    TileAtlasCache _atlasCache;
    // Reusable <= 256 KiB single-tile buffer used when the sheet exceeds
    // `TileAtlasCache` limits.
    QImage _tileScratchBuffer;

    QPoint _cursorPos { 0, 0 };
    vchar64::GridSelection _selection;
    int _columns = 32;
    int _tileColumns = 32;
    int _rows = 8;
    int _tileRows = 8;
    int _maxTiles = 256;
    int _relayoutDepth = 0;
    bool _suppressViewportResizeScroll = false;

    QSize _sizeHint { 0, 0 };
    qreal _zoomLevel = 2.0;
    bool _displayGrid = false;
    bool _displayMaterialVision = false;
    std::vector<int> _highlightedTiles;
};

#endif // VCHAR64_TILESETWIDGET_H_
