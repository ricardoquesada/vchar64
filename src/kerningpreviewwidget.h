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

#ifndef VCHAR64_KERNINGPREVIEWWIDGET_H_
#define VCHAR64_KERNINGPREVIEWWIDGET_H_

#include <cstdint>
#include <vector>

#include <QCache>
#include <QHideEvent>
#include <QImage>
#include <QKeyEvent>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPointer>
#include <QShowEvent>
#include <QSize>
#include <QString>
#include <QTimer>
#include <QWidget>
#include <QtGlobal>

#include "core/fontkerning.h"

class State;

// Renders a live sample string with proportional glyph metrics and pairwise
// kerning.
//
// Shared by `ImportFontDialog` (read-only auto-fit strip) and
// `FontKerningDialog` (interactive seam selection, `Left`/`Right` nudging,
// cursor/advance guides, `1x`-`4x` zoom, and 60 FPS smooth scrolling).
class KerningPreviewWidget : public QWidget {
    Q_OBJECT

public:
    static constexpr int kMaxSampleLength = 128;
    static constexpr int kMinZoom = 1;
    static constexpr int kMaxZoom = 4;

    explicit KerningPreviewWidget(QWidget* parent = nullptr);
    ~KerningPreviewWidget() override;

    // Clamps `text` to at most `maxCodePoints` Unicode scalars without
    // splitting surrogate pairs.
    [[nodiscard]] static QString clampSampleText(const QString& text, int maxCodePoints = kMaxSampleLength);

    // Binds `state` via `QPointer<State>` so destroyed documents clear safely.
    void setState(State* state);
    // Binds a non-owning kerning table override (for example, a dialog working
    // copy).
    //
    // The caller must keep `table` alive while bound and pass `nullptr` before
    // destroying `table` to revert to `State::fontKerning()`.
    void setKerningTable(const vchar64::FontKerningTable* table);

    // Sets the preview string, clamped to at most `kMaxSampleLength` code
    // points.
    void setSampleText(const QString& text);

    // Enables or disables seam hit-testing, `Qt::StrongFocus`, and arrow
    // nudging.
    void setInteractive(bool enabled);

    // Enables scale-to-fit rendering instead of fixed integer zoom.
    void setAutoFit(bool enabled);

    // Sets fixed integer zoom (`1..4`) for non-auto-fit mode.
    void setZoom(int zoom);

    // Toggles vertical guides at each glyph's `cursor_x` and
    // `cursor_x + advanceWidth`.
    void setShowGuides(bool show);

    // Toggles an 8x8 pixel character-cell grid aligned to logical `(0, 0)`.
    void setShowCharGrid(bool show);
    [[nodiscard]] bool showCharGrid() const noexcept { return _showCharGrid; }

    // Enables or disables visibility-gated 60 FPS horizontal smooth scrolling.
    void setScrolling(bool scrolling);

    // Sets the keyboard nudge step sizes (normal and Shift-modified) in pixels.
    void setNudgeStep(int normalStepPx, int shiftStepPx);

    // Highlights all seams matching `(leftTile, rightTile)` in the preview
    // strip.
    void setSelectedPair(int leftTile, int rightTile);
    // Clears the active seam selection highlight.
    void clearSelectedPair();

    [[nodiscard]] QSize minimumSizeHint() const override;
    [[nodiscard]] QSize sizeHint() const override;

signals:
    // Emitted when the user clicks a glyph seam in interactive mode.
    void pairSelected(uint16_t leftTile, uint16_t rightTile);
    // Emitted when `Left` or `Right` nudges the selected seam (`+/-1` px, or
    // `+/-4` px with `Shift`).
    void pairDeltaNudged(uint16_t leftTile, uint16_t rightTile, int stepPx);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    struct GlyphPlacement {
        uint16_t tileIndex = 0U;
        int cursorX = 0;
        int drawX = 0;
        int advanceWidth = 0;
        int pairDelta = 0;
        int seamX = 0;
    };

    struct ViewportLayout {
        int tileWidthChars = 1;
        int tileHeightChars = 1;
        int tilePixelWidth = 8;
        int tilePixelHeight = 8;
        qreal scale = 1.0;
        qreal originY = 0.0;
        int loopWidthPx = 8;
        int copyCount = 1;
        qreal firstCopyOriginX = 0.0;
    };

    [[nodiscard]] const vchar64::FontKerningTable* activeKerningTable() const noexcept;
    void rebuildLayout();
    [[nodiscard]] ViewportLayout computeViewportLayout() const noexcept;
    void onScrollTick();

    QPointer<State> _state;
    const vchar64::FontKerningTable* _kerningOverride = nullptr;
    QString _sampleText;

    bool _interactive = false;
    bool _autoFit = true;
    int _zoom = 2;
    bool _showGuides = false;
    bool _showCharGrid = false;
    bool _scrolling = false;

    bool _hasSelectedPair = false;
    int _selectedLeftTile = -1;
    int _selectedRightTile = -1;
    int _nudgeStepNormalPx = 1;
    int _nudgeStepShiftPx = 4;

    int _tileWidthChars = 1;
    int _tileHeightChars = 1;
    int _leadingInsetPx = 8;
    int _totalAdvancePx = 0;
    int _contentRightPx = 1;
    std::vector<GlyphPlacement> _placements;

    QImage _tileScratch;
    QCache<int, QImage> _tileImageCache;
    QSize _cachedTilePixelSize;
    int _cachedPalette = -1;
    QMetaObject::Connection _stateContentsConnection;
    QMetaObject::Connection _stateBankConnection;
    QTimer* _scrollTimer = nullptr;
    qreal _scrollOffsetPx = 0.0;
};

#endif // VCHAR64_KERNINGPREVIEWWIDGET_H_
