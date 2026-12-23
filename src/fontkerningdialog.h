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

#ifndef VCHAR64_FONTKERNINGDIALOG_H_
#define VCHAR64_FONTKERNINGDIALOG_H_

// Modal Font Kerning and Proportional Spacing editor (`Tile -> Font Kerning...`)
// and its virtualized table models.

#include <cstddef>
#include <cstdint>
#include <vector>

#include <QAbstractTableModel>
#include <QDialog>
#include <QItemSelection>
#include <QModelIndex>
#include <QPointer>
#include <QString>
#include <QVariant>

#include "core/fontkerning.h"

namespace Ui {
class FontKerningDialog;
} // namespace Ui

class State;

// Virtualized table model exposing `FontKerningTable::glyphs` directly.
//
// Avoids allocating `QTableWidgetItem`s so 4,096-tile projects refresh in O(1).
// Holds a non-owning table pointer that the dialog detaches before teardown.
class GlyphMetricsTableModel : public QAbstractTableModel {
    Q_OBJECT

public:
    enum Column {
        kColTile = 0,
        kColChar = 1,
        kColLeftMargin = 2,
        kColAdvance = 3,
        kColumnCount = 4,
    };

    explicit GlyphMetricsTableModel(vchar64::FontKerningTable* table, QObject* parent = nullptr);

    [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = QModelIndex()) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    [[nodiscard]] QVariant headerData(
        int section,
        Qt::Orientation orientation,
        int role = Qt::DisplayRole) const override;
    [[nodiscard]] Qt::ItemFlags flags(const QModelIndex& index) const override;
    bool setData(const QModelIndex& index, const QVariant& value, int role = Qt::EditRole) override;

    // Resets the model in O(1) after bulk replacement or enable/disable
    // transitions.
    void reload();
    // Clears the non-owning table pointer before `_workingKerning` destruction.
    void detachTable();

signals:
    // Emitted when the user edits a tile's Unicode character label inline.
    void glyphLabelChanged(int tileIndex);
    // Emitted when any glyph metric (`Char`, `Left Margin`, or `Advance`)
    // changes.
    void metricsEdited();

private:
    vchar64::FontKerningTable* _table = nullptr;
};

// Filterable virtualized table model backed by `FontKerningTable::pairs`.
//
// Rebuilds a filtered index list in O(N + P) on filter changes or resets.
// Deletes pairs via `beginResetModel()`/`endResetModel()` when inline
// `Delta (px)` becomes `0`.
class KerningPairsTableModel : public QAbstractTableModel {
    Q_OBJECT

public:
    enum Column {
        kColLeft = 0,
        kColRight = 1,
        kColDelta = 2,
        kColumnCount = 3,
    };

    explicit KerningPairsTableModel(vchar64::FontKerningTable* table, QObject* parent = nullptr);

    [[nodiscard]] int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    [[nodiscard]] int columnCount(const QModelIndex& parent = QModelIndex()) const override;
    [[nodiscard]] QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    [[nodiscard]] QVariant headerData(
        int section,
        Qt::Orientation orientation,
        int role = Qt::DisplayRole) const override;
    [[nodiscard]] Qt::ItemFlags flags(const QModelIndex& index) const override;
    bool setData(const QModelIndex& index, const QVariant& value, int role = Qt::EditRole) override;

    // Filters visible pairs by tile index, character label, or two-character
    // digram.
    void setFilterText(const QString& filterText);
    // Rebuilds visible pair indices after structural changes to
    // `FontKerningTable::pairs`.
    void reload();
    // Emits `dataChanged` on one visible row after an in-place pair delta
    // update.
    void notifyPairDeltaUpdated(uint16_t leftTile, uint16_t rightTile);
    // Refreshes tile label text and re-applies any active filter after a `Char`
    // edit.
    void notifyLabelsChanged();
    // Clears the non-owning table pointer before `_workingKerning` destruction.
    void detachTable();

    // Writes `(leftTile, rightTile, deltaPx)` for visible `row`. Returns
    // `false` if `row` is out of range.
    [[nodiscard]] bool pairAtRow(
        int row,
        uint16_t& leftTile,
        uint16_t& rightTile,
        int16_t& deltaPx) const noexcept;
    // Finds the visible row for `(leftTile, rightTile)` in O(log P), or returns
    // `-1` if absent.
    [[nodiscard]] int findRowForPair(uint16_t leftTile, uint16_t rightTile) const noexcept;

signals:
    // Emitted after an inline delta edit succeeds (`newDeltaPx == 0` marks
    // deletion).
    void pairEdited(uint16_t leftTile, uint16_t rightTile, int newDeltaPx);

private:
    void rebuildVisibleIndices();

    vchar64::FontKerningTable* _table = nullptr;
    QString _filterText;
    std::vector<size_t> _visiblePairIndices;
};

// Modal editor for proportional glyph metrics and sparse pairwise kerning.
//
// Edits a local `_workingKerning` copy of `State::fontKerning()`.
// Auto-initializes unlabeled projects optically while leaving `State` untouched
// on Cancel. Accepting commits all edits as one undoable
// `SetFontKerningCommand`.
class FontKerningDialog : public QDialog {
    Q_OBJECT

public:
    explicit FontKerningDialog(State* state, QWidget* parent = nullptr);
    ~FontKerningDialog() override;

private slots:
    void onSampleTextChanged(const QString& text);
    void onZoomChanged(int index);
    void onShowCharGridToggled(bool checked);
    void onShowGuidesToggled(bool checked);
    void onScrollToggled(bool checked);
    void onTrackingValueChanged(int value);
    void onGridAlignmentChanged(int index);
    void onAutoCalculateClicked();
    void onClearPairsClicked();
    void onDisableKerningClicked();
    void onPairFilterChanged(const QString& text);
    void onGlyphLabelChanged(int tileIndex);
    void onGlyphMetricsEdited();
    void onPairTableEdited(uint16_t leftTile, uint16_t rightTile, int newDeltaPx);
    void onPairTableSelectionChanged(const QItemSelection& selected, const QItemSelection& deselected);
    void onPairComboChanged();
    void onPairDeltaSpinBoxChanged(int value);
    void onDeletePairClicked();
    void onPreviewPairSelected(uint16_t leftTile, uint16_t rightTile);
    void onPreviewPairDeltaNudged(uint16_t leftTile, uint16_t rightTile, int stepPx);

private:
    void accept() override;

    [[nodiscard]] int tilePixelWidth() const noexcept;
    void capturePreservedLabels();
    void populateTileCombos();
    void applyPairDelta(uint16_t leftTile, uint16_t rightTile, int deltaPx);
    void syncPairEditorFromSelection(uint16_t leftTile, uint16_t rightTile, bool selectTableRow);
    void selectPairRowInTable(uint16_t leftTile, uint16_t rightTile);
    void updateEditingControlsEnabled();
    void updateStatusLabel();
    void refreshPreview();

    Ui::FontKerningDialog* ui = nullptr;
    QPointer<State> _state;
    vchar64::FontKerningTable _workingKerning;
    std::vector<char32_t> _preservedLabels;
    bool _lastPairSearchTruncated = false;
    bool _lastPairCountTruncated = false;
    GlyphMetricsTableModel* _glyphsModel = nullptr;
    KerningPairsTableModel* _pairsModel = nullptr;
};

#endif // VCHAR64_FONTKERNINGDIALOG_H_
