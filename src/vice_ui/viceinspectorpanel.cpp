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

#include "vice_ui/viceinspectorpanel.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <QAbstractItemView>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QFont>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QLabel>
#include <QLatin1Char>
#include <QListView>
#include <QListWidget>
#include <QListWidgetItem>
#include <QModelIndex>
#include <QObject>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QRadioButton>
#include <QRect>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QString>
#include <QStringList>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>
#include <Qt>
#include <QtGlobal>

#include "colorrectwidget.h"
#include "state.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/viceripsession.h"
#include "vice/vicesnapshot.h"
#include "vice_ui/vicememorymapbar.h"
#include "vice_ui/vicethumbnails.h"
#include "vice_ui/viceuicommon.h"
#include "vice_ui/viceviewporttoolbar.h"

namespace {

using ::vchar64::vice::ui::AlignAddressDown;
using ::vchar64::vice::ui::FineAddressStep;
using ::vchar64::vice::ui::FormatHex2;
using ::vchar64::vice::ui::FormatHex4;
using ::vchar64::vice::ui::kBitmapThumbH;
using ::vchar64::vice::ui::kBitmapThumbW;
using ::vchar64::vice::ui::kCharsetThumbPx;
using ::vchar64::vice::ui::kMapThumbH;
using ::vchar64::vice::ui::kMapThumbW;
using ::vchar64::vice::ui::kTilesetThumbH;
using ::vchar64::vice::ui::kTilesetThumbW;
using ::vchar64::vice::ui::MakeHexSpinBox;
using ::vchar64::vice::ui::MakeSwatchWidget;
using ::vchar64::vice::ui::RenderBitmapThumb;
using ::vchar64::vice::ui::RenderCharsetThumb;
using ::vchar64::vice::ui::RenderSwatchStripIcon;
using ::vchar64::vice::ui::RenderTilesetThumb;

constexpr int kInspectorMinWidthPx = 300;
constexpr int kInspectorPreferredWidthPx = 344;
constexpr int kMaxCharsetOffset = 0xF800;
constexpr int kMaxBitmapOffset = 0xE000;
constexpr int kMaxScreenRamOffset = 0xFC00;
constexpr int kMaxUiTileDimension = 16;
constexpr int kMaxUiMapDimension = 1024;

// Paints only the native item selection/hover background while suppressing the
// item's built-in icon and text so `QListWidget::setItemWidget()` owns foreground
// layout without double-rendering or losing `QListWidgetItem::text()`/`icon()`.
class BackgroundOnlyItemDelegate final : public QStyledItemDelegate {
public:
    explicit BackgroundOnlyItemDelegate(QObject* parent = nullptr)
        : QStyledItemDelegate(parent)
    {
    }

    void paint(
        QPainter* painter,
        const QStyleOptionViewItem& option,
        const QModelIndex& index) const override
    {
        QStyleOptionViewItem style_option(option);
        initStyleOption(&style_option, index);
        style_option.text.clear();
        style_option.icon = QIcon();
        style_option.features &= ~QStyleOptionViewItem::HasDisplay;
        style_option.features &= ~QStyleOptionViewItem::HasDecoration;
        style_option.features &= ~QStyleOptionViewItem::HasCheckIndicator;
        const QStyle* const style = (style_option.widget != nullptr) ? style_option.widget->style() : QApplication::style();
        if (style != nullptr) {
            style->drawControl(QStyle::CE_ItemViewItem, &style_option, painter, style_option.widget);
        }
    }
};

// Combo-box indices for `_formulaicPatternCombo`.
enum class FormulaicPatternIndex : int {
    kLinear = 0,
    kInterleaved = 1,
    kSheet = 2,
};

// Inclusive `[min_stride, max_stride]` bounds for `_tileInterleavedSpin`.
struct FormulaicStrideRange {
    int min_stride = 1;
    int max_stride = 1;
};

// Maps a `_formulaicPatternCombo` index to `FormulaicPatternIndex`.
[[nodiscard]] constexpr FormulaicPatternIndex FormulaicPatternFromComboIndex(int combo_index) noexcept
{
    switch (combo_index) {
    case static_cast<int>(FormulaicPatternIndex::kInterleaved):
        return FormulaicPatternIndex::kInterleaved;
    case static_cast<int>(FormulaicPatternIndex::kSheet):
        return FormulaicPatternIndex::kSheet;
    case static_cast<int>(FormulaicPatternIndex::kLinear):
    default:
        return FormulaicPatternIndex::kLinear;
    }
}

// Maps a `FormulaicPatternIndex` to its corresponding `State::TileLayoutMode`.
[[nodiscard]] constexpr State::TileLayoutMode FormulaicLayoutModeForPattern(
    FormulaicPatternIndex pattern_index) noexcept
{
    return (pattern_index == FormulaicPatternIndex::kSheet)
        ? State::TILE_LAYOUT_FORMULA_SHEET
        : State::TILE_LAYOUT_FORMULA;
}

// Computes the valid inclusive `[min_stride, max_stride]` range for
// `_tileInterleavedSpin` given `tile_size`, `character_mode`, and `pattern_index`.
[[nodiscard]] FormulaicStrideRange ResolveFormulaicStrideRange(
    QSize tile_size,
    uint8_t character_mode,
    FormulaicPatternIndex pattern_index) noexcept
{
    const int raw_max_stride = vchar64::vice::FormulaicMaxInterleaved(
        tile_size,
        character_mode,
        FormulaicLayoutModeForPattern(pattern_index));
    int min_stride = 1;
    if (pattern_index == FormulaicPatternIndex::kSheet) {
        min_stride = std::max(1, tile_size.width());
    } else if (pattern_index == FormulaicPatternIndex::kInterleaved) {
        min_stride = std::min(2, raw_max_stride);
    }
    return FormulaicStrideRange { min_stride, std::max(min_stride, raw_max_stride) };
}

// Updates an expandable Advanced drawer button arrow/checked state and drawer visibility.
void UpdateAdvancedDrawerUi(
    QToolButton* toggle_button,
    QWidget* drawer,
    bool expanded)
{
    if (toggle_button != nullptr) {
        const QSignalBlocker blocker(toggle_button);
        toggle_button->setChecked(expanded);
        toggle_button->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    }
    if (drawer != nullptr) {
        drawer->setVisible(expanded);
    }
}

// Builds a bold uppercase-style section header label.
[[nodiscard]] QLabel* MakeSectionHeader(const QString& title, QWidget* parent)
{
    auto* const label = new QLabel(title, parent);
    QFont font = label->font();
    font.setBold(true);
    font.setPointSize(std::max(8, font.pointSize() - 1));
    label->setFont(font);
    return label;
}

// Builds a subtle horizontal separator line.
[[nodiscard]] QFrame* MakeHorizontalDivider(QWidget* parent)
{
    auto* const line = new QFrame(parent);
    line->setFrameShape(QFrame::HLine);
    line->setFrameShadow(QFrame::Sunken);
    return line;
}

// Builds a compact native push button without CSS overrides so QMacStyle
// preserves native macOS Aqua button rendering.
[[nodiscard]] QPushButton* MakeCompactPushButton(
    const QString& text,
    QWidget* parent,
    const QString& object_name = QString())
{
    auto* const button = new QPushButton(text, parent);
    if (!object_name.isEmpty()) {
        button->setObjectName(object_name);
    }
    button->setAutoDefault(false);
    button->setAttribute(Qt::WA_MacSmallSize);
    button->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    return button;
}

// Builds a compact native step button (`<` / `>`) for address spinboxes.
[[nodiscard]] QToolButton* MakeStepToolButton(
    const QString& text,
    QWidget* parent,
    const QString& object_name = QString())
{
    auto* const button = new QToolButton(parent);
    if (!object_name.isEmpty()) {
        button->setObjectName(object_name);
    }
    button->setText(text);
    button->setAutoRaise(true);
    button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    button->setAttribute(Qt::WA_MacSmallSize);
    return button;
}

// Descriptor and widget pointers for a `<` / hex-spinbox / `>` / optional slider
// RAM address scrubber row inside `ViceInspectorPanel`.
struct AddressScrubberWidgets {
    QToolButton** prev_btn = nullptr;
    QSpinBox** spin_box = nullptr;
    QToolButton** next_btn = nullptr;
    QSlider** slider = nullptr;
};

// Adds a labeled `<` / hex-spinbox / `>` row (and optional aligned horizontal
// slider) to `parent_layout`, preserving widget object names for tests.
void AddAddressScrubberRow(
    QVBoxLayout* parent_layout,
    QWidget* parent_widget,
    const QString& label_text,
    const QString& spin_name,
    const QString& slider_name,
    const QString& prev_name,
    const QString& next_name,
    int max_value,
    int step,
    int initial_value,
    const AddressScrubberWidgets& out_widgets)
{
    auto* const row = new QHBoxLayout();
    row->setSpacing(4);
    row->addWidget(new QLabel(label_text, parent_widget));
    QToolButton* const prev_btn = MakeStepToolButton(ViceInspectorPanel::tr("<"), parent_widget, prev_name);
    QSpinBox* const spin_box = MakeHexSpinBox(parent_widget, spin_name, max_value, step, initial_value);
    QToolButton* const next_btn = MakeStepToolButton(ViceInspectorPanel::tr(">"), parent_widget, next_name);
    const QString fine_step_tip = ViceInspectorPanel::tr("Hold Shift for half-step increments");
    prev_btn->setToolTip(fine_step_tip);
    spin_box->setToolTip(fine_step_tip);
    next_btn->setToolTip(fine_step_tip);
    row->addWidget(prev_btn);
    row->addWidget(spin_box, 1);
    row->addWidget(next_btn);
    parent_layout->addLayout(row);

    *out_widgets.prev_btn = prev_btn;
    *out_widgets.spin_box = spin_box;
    *out_widgets.next_btn = next_btn;

    if (out_widgets.slider != nullptr) {
        auto* const slider = new QSlider(Qt::Horizontal, parent_widget);
        slider->setObjectName(slider_name);
        slider->setRange(0, max_value);
        slider->setSingleStep(step);
        slider->setPageStep(step);
        slider->setValue(initial_value);
        parent_layout->addWidget(slider);
        *out_widgets.slider = slider;
    }
}

// Connects `<` / `>` step buttons, hex spinbox, and horizontal slider with
// step-aligned dragging and optional focus / alignment callbacks.
template <
    typename SliderStepFn,
    typename MaxFn,
    typename ButtonStepFn,
    typename OnChangedFn,
    typename OnDraggedFn,
    typename OnDragFinishedFn,
    typename OnFocusFn,
    typename OnEditAlignFn>
void WireAddressScrubber(
    QObject* owner,
    QToolButton* prev_btn,
    QSpinBox* spin_box,
    QToolButton* next_btn,
    QSlider* slider,
    SliderStepFn step_for_slider,
    MaxFn max_for_slider,
    ButtonStepFn step_for_buttons,
    OnChangedFn on_changed,
    OnDraggedFn on_dragged,
    OnDragFinishedFn on_drag_finished,
    OnFocusFn on_focus,
    OnEditAlignFn on_edit_align)
{
    QObject::connect(prev_btn, &QToolButton::clicked, owner, [spin_box, step_for_buttons, on_focus]() {
        on_focus();
        spin_box->interpretText();
        const int base_step = std::max(1, step_for_buttons());
        const bool is_fine = (QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) != 0;
        const int step = is_fine ? FineAddressStep(base_step) : base_step;
        spin_box->setValue(std::clamp(spin_box->value() - step, 0, spin_box->maximum()));
    });
    QObject::connect(next_btn, &QToolButton::clicked, owner, [spin_box, step_for_buttons, on_focus]() {
        on_focus();
        spin_box->interpretText();
        const int base_step = std::max(1, step_for_buttons());
        const bool is_fine = (QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) != 0;
        const int step = is_fine ? FineAddressStep(base_step) : base_step;
        spin_box->setValue(std::clamp(spin_box->value() + step, 0, spin_box->maximum()));
    });
    QObject::connect(spin_box, &QSpinBox::valueChanged, owner, [slider, on_focus, on_changed](int address) {
        if (slider != nullptr) {
            const QSignalBlocker blocker(slider);
            slider->setValue(address);
        }
        on_focus();
        on_changed(address);
    });
    QObject::connect(spin_box, &QSpinBox::editingFinished, owner, [spin_box, on_edit_align]() {
        on_edit_align(spin_box);
    });

    if (slider == nullptr) {
        return;
    }
    QObject::connect(slider, &QSlider::sliderMoved, owner, [spin_box, step_for_slider, max_for_slider, on_focus, on_dragged](int address) {
        const int step = std::max(1, step_for_slider());
        const int target = AlignAddressDown(address, step, max_for_slider());
        {
            const QSignalBlocker blocker(spin_box);
            spin_box->setValue(target);
        }
        on_focus();
        on_dragged(target);
    });
    QObject::connect(slider, &QSlider::sliderReleased, owner, [slider, spin_box, on_drag_finished]() {
        if (slider->value() != spin_box->value()) {
            const QSignalBlocker blocker(slider);
            slider->setValue(spin_box->value());
        }
        on_drag_finished();
    });
    QObject::connect(slider, &QSlider::valueChanged, owner, [slider, spin_box, step_for_slider, max_for_slider](int address) {
        if (slider->isSliderDown()) {
            return;
        }
        const int step = std::max(1, step_for_slider());
        const int target = AlignAddressDown(address, step, max_for_slider());
        if (slider->value() != target) {
            const QSignalBlocker blocker(slider);
            slider->setValue(target);
        }
        spin_box->setValue(target);
    });
}

// Sizes a compact QListWidget cleanly to its items up to `max_height_px` so the
// outer QScrollArea handles vertical scrolling without nested scrollbars.
void FitListHeight(QListWidget* list_widget, int row_height_px, int max_height_px)
{
    if (list_widget == nullptr) {
        return;
    }
    const int count = list_widget->count();
    if (count <= 0) {
        list_widget->setFixedHeight(0);
        return;
    }
    const int frame = list_widget->frameWidth() * 2;
    const int ideal = count * row_height_px + frame + 4;
    list_widget->setFixedHeight(std::min(ideal, max_height_px));
}

// Maps combo index to ViceTileLayout.
[[nodiscard]] constexpr vchar64::vice::ViceTileLayout TileLayoutForComboIndex(int combo_index) noexcept
{
    switch (combo_index) {
    case 1:
        return vchar64::vice::ViceTileLayout::kInterleavedRowMajorFlipY;
    case 2:
        return vchar64::vice::ViceTileLayout::kInterleavedColMajor;
    case 3:
        return vchar64::vice::ViceTileLayout::kPlanarRowMajor;
    default:
        return vchar64::vice::ViceTileLayout::kInterleavedRowMajor;
    }
}

// Maps combo index to ViceMapLayout.
[[nodiscard]] constexpr vchar64::vice::ViceMapLayout MapLayoutForComboIndex(int combo_index) noexcept
{
    switch (combo_index) {
    case 1:
        return vchar64::vice::ViceMapLayout::kRowMajorFlipY;
    case 2:
        return vchar64::vice::ViceMapLayout::kColumnMajor;
    default:
        return vchar64::vice::ViceMapLayout::kRowMajor;
    }
}

// Returns a short display label for a ViceTileLayout.
[[nodiscard]] QString TileLayoutShortName(vchar64::vice::ViceTileLayout layout)
{
    switch (layout) {
    case vchar64::vice::ViceTileLayout::kInterleavedRowMajorFlipY:
        return ViceInspectorPanel::tr("Flip-Y");
    case vchar64::vice::ViceTileLayout::kInterleavedColMajor:
        return ViceInspectorPanel::tr("Col-Major");
    case vchar64::vice::ViceTileLayout::kPlanarRowMajor:
        return ViceInspectorPanel::tr("Planar");
    case vchar64::vice::ViceTileLayout::kInterleavedRowMajor:
    default:
        return ViceInspectorPanel::tr("Row-Major");
    }
}

// Returns a short display label for a ViceMapLayout.
[[nodiscard]] QString MapLayoutShortName(vchar64::vice::ViceMapLayout layout)
{
    switch (layout) {
    case vchar64::vice::ViceMapLayout::kRowMajorFlipY:
        return ViceInspectorPanel::tr("Flip-Y");
    case vchar64::vice::ViceMapLayout::kColumnMajor:
        return ViceInspectorPanel::tr("Col-Major");
    case vchar64::vice::ViceMapLayout::kRowMajor:
    default:
        return ViceInspectorPanel::tr("Row-Major");
    }
}

// Resets a step combo, address spinbox, and slider back to VIC-II alignment.
void ResetStepToAligned(QComboBox* step_combo, QSpinBox* spin, QSlider* slider, int aligned_step)
{
    const QSignalBlocker blocker(step_combo);
    step_combo->setCurrentIndex(0);
    spin->setSingleStep(aligned_step);
    slider->setSingleStep(aligned_step);
    slider->setPageStep(aligned_step);
}

} // namespace

ViceInspectorPanel::ViceInspectorPanel(QWidget* parent)
    : QWidget(parent)
{
    setMinimumWidth(kInspectorMinWidthPx);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    buildUi();
    connectSignals();
    setStage(ViceViewportToolbar::StageKind::kCharset);
}

ViceInspectorPanel::~ViceInspectorPanel() = default;

void ViceInspectorPanel::setStage(ViceViewportToolbar::StageKind stage)
{
    if (_stageStack != nullptr) {
        _stageStack->setCurrentIndex(static_cast<int>(stage));
    }
}

void ViceInspectorPanel::syncFromSession(
    vchar64::vice::ViceRipSession& session,
    bool allow_unaligned,
    bool valid_snapshot)
{
    _allowUnaligned = allow_unaligned;
    _validSnapshot = valid_snapshot;

    const vchar64::vice::ViceRipConfig& config = session.config();
    _cachedCharacterMode = config.characterMode;
    if (!valid_snapshot) {
        _hadNonDefaultCharsetAdvanced = false;
        _hadNonDefaultTilesAdvanced = false;
    }

    syncCharsetControls(session);
    syncTilesetControls(config);
    syncMapControls(config);
    syncBitmapControls(session);
}

void ViceInspectorPanel::setActiveVicSummary(
    const vchar64::vice::ActiveVicSummary& summary,
    bool is_c128,
    int ram_bank)
{
    _activeVic = summary;
    _isC128 = is_c128;
    _ramBank = ram_bank;

    if (_scenes.empty()) {
        vchar64::vice::ViceSceneDiscovery live_placeholder;
        live_placeholder.isLiveVic = true;
        live_placeholder.isBitmap = summary.isBitmapMode;
        live_placeholder.title = summary.isBitmapMode
            ? tr("Live VIC-II Bitmap")
            : (summary.isSeuck ? tr("Live SEUCK Screen") : tr("Live VIC-II Screen"));
        live_placeholder.subtitle = summary.isBitmapMode
            ? tr("BM %1 · SR %2").arg(FormatHex4(summary.bitmapAddress), FormatHex4(summary.screenRamAddress))
            : tr("CS %1 · SR %2").arg(FormatHex4(summary.charsetAddress), FormatHex4(summary.screenRamAddress));
        _scenes.push_back(std::move(live_placeholder));
        rebuildSceneList();
    }
}

void ViceInspectorPanel::setAnalysisResult(const vchar64::vice::ViceAnalysisResult& result)
{
    _activeVic = result.activeVic;
    _ramBank = result.ramBank;
    _scenes = result.scenes;
    _charsets = result.charsets;
    _paletteClusters = result.vicClusters;
    _tilesets = result.tilesets;
    _mapDiscoveries = result.mapDiscoveries;
    _bitmaps = result.bitmaps;
    _scanning = false;
    _scanStatusLabel->clear();
    _scanStatusLabel->setVisible(false);

    rebuildSceneList();
    rebuildCharsetList();
    rebuildPaletteList();
    rebuildTilesetList();
    rebuildMapList();
    rebuildBitmapList();
    markAllThumbnailStagesDirty();
}

void ViceInspectorPanel::setTilesetDiscoveries(
    const std::vector<vchar64::vice::TilesetDiscovery>& tilesets)
{
    _tilesets = tilesets;
    rebuildTilesetList();
    markThumbnailStageDirty(ViceViewportToolbar::StageKind::kTileset);
}

void ViceInspectorPanel::setMapDiscoveries(
    const std::vector<vchar64::vice::MapDiscovery>& discoveries)
{
    _mapDiscoveries = discoveries;
    rebuildMapList();
    markThumbnailStageDirty(ViceViewportToolbar::StageKind::kMap);
}

void ViceInspectorPanel::refreshThumbnails(
    const State* preview_state,
    const vchar64::vice::ViceSnapshot* snapshot,
    int ram_bank,
    vchar64::vice::ViceMapLayout map_layout,
    bool map_16bit_le)
{
    if (snapshot == nullptr) {
        return;
    }
    const uint8_t* const ram_64k = snapshot->ramBankData(ram_bank);
    if (ram_64k == nullptr) {
        return;
    }

    refreshCharsetThumbnails(ram_64k, preview_state);
    refreshTilesetThumbnails(ram_64k, preview_state);
    refreshMapThumbnails(ram_64k, preview_state, map_layout, map_16bit_le);
    refreshBitmapThumbnails(ram_64k, snapshot->colorRam().data());
    _dirtyThumbnailStages = 0U;
}

void ViceInspectorPanel::refreshStageThumbnails(
    ViceViewportToolbar::StageKind stage,
    const State* preview_state,
    const vchar64::vice::ViceSnapshot* snapshot,
    int ram_bank,
    vchar64::vice::ViceMapLayout map_layout,
    bool map_16bit_le)
{
    if (snapshot == nullptr) {
        return;
    }
    const uint8_t* const ram_64k = snapshot->ramBankData(ram_bank);
    if (ram_64k == nullptr) {
        return;
    }

    switch (stage) {
    case ViceViewportToolbar::StageKind::kCharset:
        refreshCharsetThumbnails(ram_64k, preview_state);
        break;
    case ViceViewportToolbar::StageKind::kTileset:
        refreshTilesetThumbnails(ram_64k, preview_state);
        break;
    case ViceViewportToolbar::StageKind::kMap:
        refreshMapThumbnails(ram_64k, preview_state, map_layout, map_16bit_le);
        break;
    case ViceViewportToolbar::StageKind::kBitmap:
        refreshBitmapThumbnails(ram_64k, snapshot->colorRam().data());
        break;
    }
    _dirtyThumbnailStages &= ~(1U << static_cast<unsigned int>(stage));
}

void ViceInspectorPanel::markAllThumbnailStagesDirty() noexcept
{
    _dirtyThumbnailStages = 0x0FU;
}

void ViceInspectorPanel::markThumbnailStageDirty(ViceViewportToolbar::StageKind stage) noexcept
{
    _dirtyThumbnailStages |= (1U << static_cast<unsigned int>(stage));
}

bool ViceInspectorPanel::isThumbnailStageDirty(ViceViewportToolbar::StageKind stage) const noexcept
{
    return (_dirtyThumbnailStages & (1U << static_cast<unsigned int>(stage))) != 0U;
}

int ViceInspectorPanel::stageThumbnailRefreshCount(ViceViewportToolbar::StageKind stage) const noexcept
{
    const size_t stage_index = static_cast<size_t>(stage);
    if (stage_index >= _stageThumbnailRefreshCounts.size()) {
        return 0;
    }
    return _stageThumbnailRefreshCounts[stage_index];
}

void ViceInspectorPanel::clearAnalysis()
{
    _isC128 = false;
    _ramBank = 0;
    _scenes.clear();
    _charsets.clear();
    _paletteClusters.clear();
    _tilesets.clear();
    _mapDiscoveries.clear();
    _bitmaps.clear();
    _extraCharsetAddresses.clear();
    _charsetRowWidgets.clear();
    _cropCandidateIndex = -1;
    _dirtyThumbnailStages = 0U;
    _hasRenderedMapThumbs = false;
    _scanning = false;
    _scanStatusLabel->clear();
    _scanStatusLabel->setVisible(false);

    rebuildSceneList();
    rebuildCharsetList();
    rebuildPaletteList();
    rebuildTilesetList();
    rebuildMapList();
    rebuildBitmapList();
}

void ViceInspectorPanel::setScanning(bool scanning, const QString& message)
{
    _scanning = scanning;
    if (scanning) {
        _scanStatusLabel->setText(message.isEmpty() ? tr("Scanning...") : message);
        _scanStatusLabel->setVisible(true);
    } else {
        _scanStatusLabel->clear();
        _scanStatusLabel->setVisible(false);
    }
}

bool ViceInspectorPanel::isScanning() const noexcept
{
    return _scanning;
}

void ViceInspectorPanel::setCanUndoAutoApply(bool enabled)
{
    if (_undoAutoApplyBtn != nullptr) {
        _undoAutoApplyBtn->setEnabled(enabled);
        _undoAutoApplyBtn->setVisible(enabled);
    }
}

int ViceInspectorPanel::rememberedCharsetStep() const noexcept
{
    return (_charsetAddrSpin != nullptr) ? std::max(1, _charsetAddrSpin->singleStep()) : 2048;
}

int ViceInspectorPanel::rememberedScreenStep() const noexcept
{
    return (_screenAddrSpin != nullptr) ? std::max(1, _screenAddrSpin->singleStep()) : 1024;
}

int ViceInspectorPanel::rememberedTileTableAddress() const noexcept
{
    return (_tileTableAddrSpin != nullptr) ? _tileTableAddrSpin->value() : 0x3000;
}

QSize ViceInspectorPanel::rememberedTileSize() const noexcept
{
    const int width = (_tileWidthSpin != nullptr) ? _tileWidthSpin->value() : 2;
    const int height = (_tileHeightSpin != nullptr) ? _tileHeightSpin->value() : 2;
    return QSize(width, height);
}

int ViceInspectorPanel::rememberedTileCount() const noexcept
{
    return (_tileCountSpin != nullptr) ? _tileCountSpin->value() : 64;
}

vchar64::vice::ViceTileLayout ViceInspectorPanel::rememberedTileLayout() const noexcept
{
    return (_tileLayoutCombo != nullptr)
        ? TileLayoutForComboIndex(_tileLayoutCombo->currentIndex())
        : vchar64::vice::ViceTileLayout::kInterleavedRowMajor;
}

State::TileLayoutMode ViceInspectorPanel::rememberedFormulaicLayoutMode() const noexcept
{
    if (_formulaicPatternCombo == nullptr) {
        return State::TILE_LAYOUT_FORMULA;
    }
    return FormulaicLayoutModeForPattern(
        FormulaicPatternFromComboIndex(_formulaicPatternCombo->currentIndex()));
}

int ViceInspectorPanel::rememberedTileInterleaved() const noexcept
{
    if (_formulaicPatternCombo != nullptr
        && FormulaicPatternFromComboIndex(_formulaicPatternCombo->currentIndex()) == FormulaicPatternIndex::kLinear) {
        return 1;
    }
    return (_tileInterleavedSpin != nullptr) ? _tileInterleavedSpin->value() : 1;
}

int ViceInspectorPanel::rememberedCustomMapAddress() const noexcept
{
    return (_mapAddrSpin != nullptr) ? _mapAddrSpin->value() : 0xE000;
}

QSize ViceInspectorPanel::rememberedCustomMapSize() const noexcept
{
    const int width = (_mapWidthSpin != nullptr) ? _mapWidthSpin->value() : 16;
    const int height = (_mapHeightSpin != nullptr) ? _mapHeightSpin->value() : 25;
    return QSize(width, height);
}

vchar64::vice::ViceMapLayout ViceInspectorPanel::rememberedMapLayout() const noexcept
{
    return (_mapLayoutCombo != nullptr)
        ? MapLayoutForComboIndex(_mapLayoutCombo->currentIndex())
        : vchar64::vice::ViceMapLayout::kRowMajor;
}

int ViceInspectorPanel::rememberedMapStep() const noexcept
{
    return (_mapAddrSpin != nullptr) ? std::max(1, _mapAddrSpin->singleStep()) : 16;
}

bool ViceInspectorPanel::isMap16BitChecked() const noexcept
{
    return (_map16BitCheck != nullptr) && _map16BitCheck->isChecked();
}

bool ViceInspectorPanel::isBitmapMulticolorChecked() const noexcept
{
    return (_bitmapMulticolorRadio != nullptr) && _bitmapMulticolorRadio->isChecked();
}

QListWidget* ViceInspectorPanel::charsetCandidateListWidget() const noexcept
{
    return _charsetListWidget;
}

QListWidget* ViceInspectorPanel::tilesetCandidateListWidget() const noexcept
{
    return _tilesetListWidget;
}

QListWidget* ViceInspectorPanel::mapCandidateListWidget() const noexcept
{
    return _mapCandidateListWidget;
}

const std::vector<vchar64::vice::MapDiscovery>& ViceInspectorPanel::mapDiscoveries() const noexcept
{
    return _mapDiscoveries;
}

QSize ViceInspectorPanel::sizeHint() const
{
    return QSize(kInspectorPreferredWidthPx, 640);
}

void ViceInspectorPanel::buildUi()
{
    auto* const root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    _scrollArea = new QScrollArea(this);
    _scrollArea->setWidgetResizable(true);
    _scrollArea->setFrameShape(QFrame::StyledPanel);
    _scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto* const content = new QWidget(_scrollArea);
    auto* const vbox = new QVBoxLayout(content);
    vbox->setContentsMargins(8, 8, 8, 8);
    vbox->setSpacing(8);

    // 1. Pinned Top Section: Detected Scenes + Undo button + Scanning status.
    auto* const scenes_header = new QHBoxLayout();
    scenes_header->setSpacing(6);
    scenes_header->addWidget(MakeSectionHeader(tr("Detected Scenes"), content));
    _scanStatusLabel = new QLabel(content);
    _scanStatusLabel->setObjectName(QStringLiteral("inspectorScanStatusLabel"));
    _scanStatusLabel->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); font-size: 11px; }"));
    _scanStatusLabel->setVisible(false);
    scenes_header->addWidget(_scanStatusLabel);
    scenes_header->addStretch(1);

    _undoAutoApplyBtn = MakeCompactPushButton(tr("Undo"), content, QStringLiteral("undoAutoApplyButton"));
    _undoAutoApplyBtn->setToolTip(tr("Revert the last 1-click Scene or Candidate auto-apply"));
    _undoAutoApplyBtn->setEnabled(false);
    _undoAutoApplyBtn->setVisible(false);
    scenes_header->addWidget(_undoAutoApplyBtn);
    vbox->addLayout(scenes_header);

    _sceneListWidget = new QListWidget(content);
    _sceneListWidget->setObjectName(QStringLiteral("sceneListWidget"));
    _sceneListWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    _sceneListWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _sceneListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _sceneListWidget->setSpacing(2);
    vbox->addWidget(_sceneListWidget);

    vbox->addWidget(MakeHorizontalDivider(content));

    // 2. Stage-Scoped Stacked Inspector.
    _stageStack = new QStackedWidget(content);
    _stageStack->setObjectName(QStringLiteral("inspectorStageStack"));
    _stageStack->addWidget(buildCharsetPage());
    _stageStack->addWidget(buildTilesetPage());
    _stageStack->addWidget(buildMapPage());
    _stageStack->addWidget(buildBitmapPage());
    vbox->addWidget(_stageStack);
    vbox->addStretch(1);

    _scrollArea->setWidget(content);
    root->addWidget(_scrollArea);
}

QWidget* ViceInspectorPanel::buildCharsetPage()
{
    auto* const page = new QWidget(this);
    auto* const layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    // Candidates: Detected Charsets.
    auto* const charset_header_row = new QHBoxLayout();
    charset_header_row->setContentsMargins(0, 0, 0, 0);
    charset_header_row->setSpacing(4);
    charset_header_row->addWidget(MakeSectionHeader(tr("Detected Charsets"), page));
    charset_header_row->addStretch(1);
    _selectAllCharsetsBtn = MakeCompactPushButton(tr("All"), page, QStringLiteral("selectAllCharsetsButton"));
    _selectAllCharsetsBtn->setToolTip(tr("Include all detected charsets as extra banks"));
    _selectAllCharsetsBtn->setVisible(false);
    charset_header_row->addWidget(_selectAllCharsetsBtn);
    _clearExtraCharsetsBtn = MakeCompactPushButton(tr("None"), page, QStringLiteral("clearExtraCharsetsButton"));
    _clearExtraCharsetsBtn->setToolTip(tr("Clear extra charsets and keep only the primary charset"));
    _clearExtraCharsetsBtn->setVisible(false);
    charset_header_row->addWidget(_clearExtraCharsetsBtn);
    layout->addLayout(charset_header_row);

    _charsetsMultiHint = new QLabel(
        tr("Click a row to preview as primary · Toggle + Bank to import extra banks"),
        page);
    _charsetsMultiHint->setObjectName(QStringLiteral("charsetsMultiHintLabel"));
    _charsetsMultiHint->setWordWrap(true);
    _charsetsMultiHint->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); font-size: 11px; }"));
    _charsetsMultiHint->setVisible(false);
    layout->addWidget(_charsetsMultiHint);

    _charsetListWidget = new QListWidget(page);
    _charsetListWidget->setObjectName(QStringLiteral("charsetCandidateListWidget"));
    _charsetListWidget->setIconSize(QSize(kCharsetThumbPx, kCharsetThumbPx));
    _charsetListWidget->setItemDelegate(new BackgroundOnlyItemDelegate(_charsetListWidget));
    _charsetListWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    _charsetListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _charsetListWidget->setSpacing(2);
    layout->addWidget(_charsetListWidget);

    // Candidates: 6502 Palettes (hidden when empty).
    _palettesSection = new QWidget(page);
    auto* const palettes_layout = new QVBoxLayout(_palettesSection);
    palettes_layout->setContentsMargins(0, 2, 0, 0);
    palettes_layout->setSpacing(4);
    palettes_layout->addWidget(MakeSectionHeader(tr("6502 Palettes"), _palettesSection));
    _paletteListWidget = new QListWidget(_palettesSection);
    _paletteListWidget->setObjectName(QStringLiteral("paletteCandidateListWidget"));
    _paletteListWidget->setIconSize(QSize(56, 14));
    _paletteListWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    _paletteListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    palettes_layout->addWidget(_paletteListWidget);
    _palettesSection->setVisible(false);
    layout->addWidget(_palettesSection);

    layout->addWidget(MakeHorizontalDivider(page));
    layout->addWidget(MakeSectionHeader(tr("Charset & Screen"), page));

    // Charset Address.
    AddAddressScrubberRow(
        layout,
        page,
        tr("Charset:"),
        QStringLiteral("charsetAddrSpin"),
        QStringLiteral("charsetSlider"),
        QString(),
        QString(),
        kMaxCharsetOffset,
        2048,
        0x1000,
        { &_charsetPrevBtn, &_charsetAddrSpin, &_charsetNextBtn, &_charsetSlider });

    // Screen RAM Address.
    AddAddressScrubberRow(
        layout,
        page,
        tr("Screen:"),
        QStringLiteral("screenAddrSpin"),
        QStringLiteral("screenSlider"),
        QString(),
        QString(),
        kMaxScreenRamOffset,
        1024,
        0x0400,
        { &_screenPrevBtn, &_screenAddrSpin, &_screenNextBtn, &_screenSlider });

    // Video Mode & FG Mode.
    auto* const mode_row = new QHBoxLayout();
    mode_row->setSpacing(6);
    mode_row->addWidget(new QLabel(tr("Mode:"), page));
    _charModeCombo = new QComboBox(page);
    _charModeCombo->setObjectName(QStringLiteral("charModeCombo"));
    _charModeCombo->addItem(tr("Hi-Res"));
    _charModeCombo->addItem(tr("Multicolor"));
    _charModeCombo->addItem(tr("Extended Color (ECM)"));
    mode_row->addWidget(_charModeCombo, 1);
    layout->addLayout(mode_row);

    auto* const fg_row = new QHBoxLayout();
    fg_row->setSpacing(6);
    fg_row->addWidget(new QLabel(tr("FG Color:"), page));
    _fgModeCombo = new QComboBox(page);
    _fgModeCombo->setObjectName(QStringLiteral("fgModeCombo"));
    _fgModeCombo->addItem(tr("One Per Char ($D800)"));
    _fgModeCombo->addItem(tr("One Per Tile (Guessed)"));
    _fgModeCombo->addItem(tr("Global"));
    _fgModeCombo->addItem(tr("Per Char (Charset RAM)"));
    fg_row->addWidget(_fgModeCombo, 1);
    layout->addLayout(fg_row);

    // Palette Swatches.
    auto* const swatch_row1 = new QHBoxLayout();
    swatch_row1->setSpacing(5);
    _labelBg = new QLabel(tr("BG:"), page);
    _swatchBg = MakeSwatchWidget(page, QStringLiteral("swatchBg"), tr("Background color ($D021). Click to override."));
    _labelMc1 = new QLabel(tr("MC1:"), page);
    _swatchMc1 = MakeSwatchWidget(page, QStringLiteral("swatchMc1"), tr("Multicolor 1 / ECM BG1 ($D022). Click to override."));
    _labelMc2 = new QLabel(tr("MC2:"), page);
    _swatchMc2 = MakeSwatchWidget(page, QStringLiteral("swatchMc2"), tr("Multicolor 2 / ECM BG2 ($D023). Click to override."));
    swatch_row1->addWidget(_labelBg);
    swatch_row1->addWidget(_swatchBg);
    swatch_row1->addWidget(_labelMc1);
    swatch_row1->addWidget(_swatchMc1);
    swatch_row1->addWidget(_labelMc2);
    swatch_row1->addWidget(_swatchMc2);
    swatch_row1->addStretch(1);
    layout->addLayout(swatch_row1);

    auto* const swatch_row2 = new QHBoxLayout();
    swatch_row2->setSpacing(5);
    _labelBg3 = new QLabel(tr("BG3:"), page);
    _swatchBg3 = MakeSwatchWidget(page, QStringLiteral("swatchBg3"), tr("ECM Background 3 ($D024). Click to override."));
    _labelFg = new QLabel(tr("FG:"), page);
    _swatchFg = MakeSwatchWidget(page, QStringLiteral("swatchFg"), tr("Global foreground pen color. Click to override."));
    _resetColorsBtn = MakeCompactPushButton(tr("Reset Colors"), page, QStringLiteral("resetColorsButton"));
    swatch_row2->addWidget(_labelBg3);
    swatch_row2->addWidget(_swatchBg3);
    swatch_row2->addWidget(_labelFg);
    swatch_row2->addWidget(_swatchFg);
    swatch_row2->addStretch(1);
    swatch_row2->addWidget(_resetColorsBtn);
    layout->addLayout(swatch_row2);

    // Collapsible Advanced RAM Options.
    _charsetAdvancedToggle = new QToolButton(page);
    _charsetAdvancedToggle->setObjectName(QStringLiteral("charsetAdvancedToggleButton"));
    _charsetAdvancedToggle->setText(tr("Advanced RAM Options"));
    _charsetAdvancedToggle->setAutoRaise(true);
    _charsetAdvancedToggle->setAttribute(Qt::WA_MacSmallSize);
    _charsetAdvancedToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    _charsetAdvancedToggle->setArrowType(Qt::RightArrow);
    _charsetAdvancedToggle->setCheckable(true);
    _charsetAdvancedToggle->setChecked(false);
    layout->addWidget(_charsetAdvancedToggle);

    _charsetAdvancedDrawer = new QFrame(page);
    _charsetAdvancedDrawer->setObjectName(QStringLiteral("charsetAdvancedDrawer"));
    static_cast<QFrame*>(_charsetAdvancedDrawer)->setFrameShape(QFrame::StyledPanel);
    auto* const advanced_layout = new QVBoxLayout(_charsetAdvancedDrawer);
    advanced_layout->setContentsMargins(6, 6, 6, 6);
    advanced_layout->setSpacing(5);

    auto* const bank_row = new QHBoxLayout();
    bank_row->setSpacing(3);
    static constexpr std::array<const char*, 4> kBankLabels { "B0", "B1", "B2", "B3" };
    for (size_t bank_index = 0U; bank_index < _vicBankBtns.size(); ++bank_index) {
        QPushButton* const button = MakeCompactPushButton(
            QString::fromLatin1(kBankLabels[bank_index]),
            _charsetAdvancedDrawer,
            QStringLiteral("vicBankButton%1").arg(bank_index));
        button->setCheckable(true);
        button->setToolTip(tr("VIC Bank %1 ($%2)").arg(bank_index).arg(static_cast<unsigned int>(bank_index) * 0x4000U, 4, 16, QLatin1Char('0')).toUpper());
        _vicBankBtns[bank_index] = button;
        bank_row->addWidget(button);
    }
    bank_row->addStretch(1);
    advanced_layout->addLayout(bank_row);

    _allowUnalignedCheck = new QCheckBox(tr("Allow unaligned addresses"), _charsetAdvancedDrawer);
    _allowUnalignedCheck->setObjectName(QStringLiteral("allowUnalignedCheck"));
    advanced_layout->addWidget(_allowUnalignedCheck);

    auto* const charset_step_row = new QHBoxLayout();
    charset_step_row->addWidget(new QLabel(tr("CS Step:"), _charsetAdvancedDrawer));
    _charsetStepCombo = new QComboBox(_charsetAdvancedDrawer);
    _charsetStepCombo->setObjectName(QStringLiteral("charsetStepCombo"));
    _charsetStepCombo->addItem(tr("2K ($800)"), 2048);
    _charsetStepCombo->addItem(tr("256 B ($100)"), 256);
    _charsetStepCombo->addItem(tr("64 B ($40)"), 64);
    _charsetStepCombo->addItem(tr("8 B ($08)"), 8);
    _charsetStepCombo->addItem(tr("1 B ($01)"), 1);
    charset_step_row->addWidget(_charsetStepCombo, 1);
    advanced_layout->addLayout(charset_step_row);

    auto* const screen_step_row = new QHBoxLayout();
    screen_step_row->addWidget(new QLabel(tr("SR Step:"), _charsetAdvancedDrawer));
    _screenStepCombo = new QComboBox(_charsetAdvancedDrawer);
    _screenStepCombo->setObjectName(QStringLiteral("screenStepCombo"));
    _screenStepCombo->addItem(tr("1K ($400)"), 1024);
    _screenStepCombo->addItem(tr("256 B ($100)"), 256);
    _screenStepCombo->addItem(tr("64 B ($40)"), 64);
    _screenStepCombo->addItem(tr("8 B ($08)"), 8);
    _screenStepCombo->addItem(tr("1 B ($01)"), 1);
    screen_step_row->addWidget(_screenStepCombo, 1);
    advanced_layout->addLayout(screen_step_row);

    auto* const color_ram_row = new QHBoxLayout();
    _customColorRamCheck = new QCheckBox(tr("Color RAM @"), _charsetAdvancedDrawer);
    _customColorRamCheck->setObjectName(QStringLiteral("customColorRamCheck"));
    _colorRamAddrSpin = MakeHexSpinBox(_charsetAdvancedDrawer, QStringLiteral("colorRamAddrSpin"), 0xFFFF, 256, 0xD800);
    color_ram_row->addWidget(_customColorRamCheck);
    color_ram_row->addWidget(_colorRamAddrSpin, 1);
    advanced_layout->addLayout(color_ram_row);

    _charsetAdvancedDrawer->setVisible(false);
    layout->addWidget(_charsetAdvancedDrawer);
    layout->addStretch(1);
    return page;
}

QWidget* ViceInspectorPanel::buildTilesetPage()
{
    auto* const page = new QWidget(this);
    auto* const layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    // Candidates: Detected Tilesets + Scan button.
    auto* const header = new QHBoxLayout();
    header->addWidget(MakeSectionHeader(tr("Detected Tilesets"), page));
    header->addStretch(1);
    _scanTilesetsBtn = MakeCompactPushButton(tr("Scan Tilesets"), page, QStringLiteral("scanTilesetsButton"));
    _scanTilesetsBtn->setToolTip(tr("Rescan 64 KiB RAM for tile tables using the active Charset"));
    header->addWidget(_scanTilesetsBtn);
    layout->addLayout(header);

    _tilesetsEmptyHint = new QLabel(
        tr("No multi-char tileset detected yet. Click Scan Tilesets or configure a Tile Table below."),
        page);
    _tilesetsEmptyHint->setWordWrap(true);
    _tilesetsEmptyHint->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); font-size: 11px; }"));
    layout->addWidget(_tilesetsEmptyHint);

    _tilesetListWidget = new QListWidget(page);
    _tilesetListWidget->setObjectName(QStringLiteral("tilesetCandidateListWidget"));
    _tilesetListWidget->setIconSize(QSize(kTilesetThumbW, kTilesetThumbH));
    _tilesetListWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    _tilesetListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _tilesetListWidget->setSpacing(2);
    layout->addWidget(_tilesetListWidget);

    layout->addWidget(MakeHorizontalDivider(page));
    layout->addWidget(MakeSectionHeader(tr("Tileset Parameters"), page));

    auto* const mode_group = new QButtonGroup(page);
    auto* const radio_row = new QHBoxLayout();
    radio_row->setSpacing(6);
    _layoutStandardRadio = new QRadioButton(tr("1x1"), page);
    _layoutStandardRadio->setObjectName(QStringLiteral("layoutStandardRadio"));
    _layoutFormulaicRadio = new QRadioButton(tr("Formulaic"), page);
    _layoutFormulaicRadio->setObjectName(QStringLiteral("layoutFormulaicRadio"));
    _layoutTileTableRadio = new QRadioButton(tr("Tile Table"), page);
    _layoutTileTableRadio->setObjectName(QStringLiteral("layoutTileTableRadio"));
    _layoutStandardRadio->setChecked(true);
    mode_group->addButton(_layoutStandardRadio, 0);
    mode_group->addButton(_layoutFormulaicRadio, 1);
    mode_group->addButton(_layoutTileTableRadio, 2);
    radio_row->addWidget(_layoutStandardRadio);
    radio_row->addWidget(_layoutFormulaicRadio);
    radio_row->addWidget(_layoutTileTableRadio);
    radio_row->addStretch(1);
    layout->addLayout(radio_row);

    // Shared multi-character geometry row (visible for Formulaic and Tile Table).
    _tileGeometryWidget = new QWidget(page);
    auto* const geometry_row = new QHBoxLayout(_tileGeometryWidget);
    geometry_row->setContentsMargins(0, 0, 0, 0);
    geometry_row->setSpacing(4);
    _tileWidthSpin = new QSpinBox(_tileGeometryWidget);
    _tileWidthSpin->setObjectName(QStringLiteral("tileWidthSpin"));
    _tileWidthSpin->setRange(1, kMaxUiTileDimension);
    _tileWidthSpin->setValue(2);
    _tileWidthSpin->setPrefix(tr("W:"));
    _tileHeightSpin = new QSpinBox(_tileGeometryWidget);
    _tileHeightSpin->setObjectName(QStringLiteral("tileHeightSpin"));
    _tileHeightSpin->setRange(1, kMaxUiTileDimension);
    _tileHeightSpin->setValue(2);
    _tileHeightSpin->setPrefix(tr("H:"));
    _tileCountSpin = new QSpinBox(_tileGeometryWidget);
    _tileCountSpin->setObjectName(QStringLiteral("tileCountSpin"));
    _tileCountSpin->setRange(1, State::kMaxArbitraryTiles);
    _tileCountSpin->setValue(64);
    _tileCountSpin->setPrefix(tr("N:"));
    geometry_row->addWidget(_tileWidthSpin, 1);
    geometry_row->addWidget(_tileHeightSpin, 1);
    geometry_row->addWidget(_tileCountSpin, 1);
    _tileGeometryWidget->setVisible(false);
    layout->addWidget(_tileGeometryWidget);

    // Formulaic-specific controls (Linear / Interleaved / 2D Sheet).
    _formulaicControlsWidget = new QWidget(page);
    _formulaicControlsWidget->setObjectName(QStringLiteral("formulaicControlsWidget"));
    auto* const formulaic_layout = new QVBoxLayout(_formulaicControlsWidget);
    formulaic_layout->setContentsMargins(0, 0, 0, 0);
    formulaic_layout->setSpacing(5);

    auto* const pattern_row = new QHBoxLayout();
    pattern_row->setSpacing(4);
    pattern_row->addWidget(new QLabel(tr("Pattern:"), _formulaicControlsWidget));
    _formulaicPatternCombo = new QComboBox(_formulaicControlsWidget);
    _formulaicPatternCombo->setObjectName(QStringLiteral("formulaicPatternCombo"));
    _formulaicPatternCombo->addItem(tr("Linear"));
    _formulaicPatternCombo->addItem(tr("Interleaved"));
    _formulaicPatternCombo->addItem(tr("2D Sheet"));
    pattern_row->addWidget(_formulaicPatternCombo, 1);
    formulaic_layout->addLayout(pattern_row);

    auto* const stride_row = new QHBoxLayout();
    stride_row->setSpacing(4);
    _tileInterleavedLabel = new QLabel(tr("Stride:"), _formulaicControlsWidget);
    _tileInterleavedSpin = new QSpinBox(_formulaicControlsWidget);
    _tileInterleavedSpin->setObjectName(QStringLiteral("tileInterleavedSpin"));
    _tileInterleavedSpin->setRange(1, State::kMaxInterleaved);
    _tileInterleavedSpin->setValue(1);
    _tileInterleavedSpin->setToolTip(
        tr("Linear = 1; Interleaved = char step between planes (2..max); 2D Sheet = sheet width in chars (e.g. 16)"));
    stride_row->addWidget(_tileInterleavedLabel);
    stride_row->addWidget(_tileInterleavedSpin, 1);
    formulaic_layout->addLayout(stride_row);

    _formulaicSummaryLabel = new QLabel(_formulaicControlsWidget);
    _formulaicSummaryLabel->setObjectName(QStringLiteral("formulaicSummaryLabel"));
    _formulaicSummaryLabel->setWordWrap(true);
    _formulaicSummaryLabel->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); font-size: 11px; }"));
    formulaic_layout->addWidget(_formulaicSummaryLabel);

    _formulaicControlsWidget->setVisible(false);
    layout->addWidget(_formulaicControlsWidget);

    _tileTableControlsWidget = new QWidget(page);
    auto* const tile_table_layout = new QVBoxLayout(_tileTableControlsWidget);
    tile_table_layout->setContentsMargins(0, 0, 0, 0);
    tile_table_layout->setSpacing(5);

    AddAddressScrubberRow(
        tile_table_layout,
        _tileTableControlsWidget,
        tr("Address:"),
        QStringLiteral("tileTableAddrSpin"),
        QStringLiteral("tileTableSlider"),
        QStringLiteral("tileTablePrevButton"),
        QStringLiteral("tileTableNextButton"),
        0xFFFF,
        64,
        0x3000,
        { &_tileTablePrevBtn, &_tileTableAddrSpin, &_tileTableNextBtn, &_tileTableSlider });

    auto* const layout_row = new QHBoxLayout();
    layout_row->addWidget(new QLabel(tr("Layout:"), _tileTableControlsWidget));
    _tileLayoutCombo = new QComboBox(_tileTableControlsWidget);
    _tileLayoutCombo->setObjectName(QStringLiteral("tileLayoutCombo"));
    _tileLayoutCombo->addItem(tr("Interleaved (Row-Major)"));
    _tileLayoutCombo->addItem(tr("Interleaved (Flip-Y)"));
    _tileLayoutCombo->addItem(tr("Interleaved (Col-Major)"));
    _tileLayoutCombo->addItem(tr("Planar (CharPad)"));
    layout_row->addWidget(_tileLayoutCombo, 1);
    tile_table_layout->addLayout(layout_row);

    _tileTableControlsWidget->setVisible(false);
    layout->addWidget(_tileTableControlsWidget);

    // Collapsible Advanced (Tile Colors & Materials).
    _tilesAdvancedToggle = new QToolButton(page);
    _tilesAdvancedToggle->setObjectName(QStringLiteral("tilesAdvancedToggleButton"));
    _tilesAdvancedToggle->setText(tr("Colors && Materials RAM"));
    _tilesAdvancedToggle->setAutoRaise(true);
    _tilesAdvancedToggle->setAttribute(Qt::WA_MacSmallSize);
    _tilesAdvancedToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    _tilesAdvancedToggle->setArrowType(Qt::RightArrow);
    _tilesAdvancedToggle->setCheckable(true);
    _tilesAdvancedToggle->setChecked(false);
    layout->addWidget(_tilesAdvancedToggle);

    _tilesAdvancedDrawer = new QFrame(page);
    _tilesAdvancedDrawer->setObjectName(QStringLiteral("tilesAdvancedDrawer"));
    static_cast<QFrame*>(_tilesAdvancedDrawer)->setFrameShape(QFrame::StyledPanel);
    auto* const advanced_layout = new QVBoxLayout(_tilesAdvancedDrawer);
    advanced_layout->setContentsMargins(6, 6, 6, 6);
    advanced_layout->setSpacing(5);

    auto* const tile_color_row = new QHBoxLayout();
    _tileColorRamCheck = new QCheckBox(tr("Tile Colors @"), _tilesAdvancedDrawer);
    _tileColorRamCheck->setObjectName(QStringLiteral("tileColorRamCheck"));
    _tileColorRamAddrSpin = MakeHexSpinBox(_tilesAdvancedDrawer, QStringLiteral("tileColorRamAddrSpin"), 0xFFFF, 256, 0x3800);
    tile_color_row->addWidget(_tileColorRamCheck);
    tile_color_row->addWidget(_tileColorRamAddrSpin, 1);
    advanced_layout->addLayout(tile_color_row);

    auto* const materials_row = new QHBoxLayout();
    _materialsRamCheck = new QCheckBox(tr("Materials @"), _tilesAdvancedDrawer);
    _materialsRamCheck->setObjectName(QStringLiteral("materialsRamCheck"));
    _materialsRamAddrSpin = MakeHexSpinBox(_tilesAdvancedDrawer, QStringLiteral("materialsRamAddrSpin"), 0xFFFF, 256, 0x3800);
    materials_row->addWidget(_materialsRamCheck);
    materials_row->addWidget(_materialsRamAddrSpin, 1);
    advanced_layout->addLayout(materials_row);

    _materialsHighNibbleCheck = new QCheckBox(tr("High Nibble (bits 4-7)"), _tilesAdvancedDrawer);
    _materialsHighNibbleCheck->setObjectName(QStringLiteral("materialsHighNibbleCheck"));
    advanced_layout->addWidget(_materialsHighNibbleCheck);

    _tilesAdvancedDrawer->setVisible(false);
    layout->addWidget(_tilesAdvancedDrawer);
    layout->addStretch(1);
    return page;
}

QWidget* ViceInspectorPanel::buildMapPage()
{
    auto* const page = new QWidget(this);
    auto* const layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    // Candidates: Detected Maps + Scan button.
    auto* const header = new QHBoxLayout();
    header->addWidget(MakeSectionHeader(tr("Detected Maps"), page));
    header->addStretch(1);
    _scanMapsBtn = MakeCompactPushButton(tr("Scan Maps"), page, QStringLiteral("scanMapsButton"));
    _scanMapsBtn->setToolTip(tr("Scan 64 KiB RAM for level maps matching the active tile count"));
    header->addWidget(_scanMapsBtn);
    layout->addLayout(header);

    _mapsEmptyHint = new QLabel(tr("No candidate maps detected yet. Click Scan Maps to search RAM."), page);
    _mapsEmptyHint->setWordWrap(true);
    _mapsEmptyHint->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); font-size: 11px; }"));
    layout->addWidget(_mapsEmptyHint);

    _mapCandidateListWidget = new QListWidget(page);
    _mapCandidateListWidget->setObjectName(QStringLiteral("mapCandidateListWidget"));
    _mapCandidateListWidget->setViewMode(QListView::ListMode);
    _mapCandidateListWidget->setIconSize(QSize(48, 48));
    _mapCandidateListWidget->setSpacing(2);
    _mapCandidateListWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    _mapCandidateListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    layout->addWidget(_mapCandidateListWidget);

    _duplicateHalfCropBtn = new QPushButton(page);
    _duplicateHalfCropBtn->setObjectName(QStringLiteral("duplicateHalfCropButton"));
    _duplicateHalfCropBtn->setAutoDefault(false);
    _duplicateHalfCropBtn->setAttribute(Qt::WA_MacSmallSize);
    _duplicateHalfCropBtn->setVisible(false);
    layout->addWidget(_duplicateHalfCropBtn);

    layout->addWidget(MakeHorizontalDivider(page));
    layout->addWidget(MakeSectionHeader(tr("Map Parameters"), page));

    auto* const source_group = new QButtonGroup(page);
    auto* const source_row = new QHBoxLayout();
    _mapSourceScreenRadio = new QRadioButton(tr("Live Screen"), page);
    _mapSourceScreenRadio->setObjectName(QStringLiteral("mapSourceScreenRadio"));
    _mapSourceCustomRadio = new QRadioButton(tr("Custom RAM Map"), page);
    _mapSourceCustomRadio->setObjectName(QStringLiteral("mapSourceCustomRadio"));
    _mapSourceScreenRadio->setChecked(true);
    source_group->addButton(_mapSourceScreenRadio, 0);
    source_group->addButton(_mapSourceCustomRadio, 1);
    source_row->addWidget(_mapSourceScreenRadio);
    source_row->addWidget(_mapSourceCustomRadio);
    source_row->addStretch(1);
    layout->addLayout(source_row);

    _customMapControlsWidget = new QWidget(page);
    _customMapControlsWidget->setObjectName(QStringLiteral("customMapControlsWidget"));
    auto* const custom_map_layout = new QVBoxLayout(_customMapControlsWidget);
    custom_map_layout->setContentsMargins(0, 0, 0, 0);
    custom_map_layout->setSpacing(5);

    AddAddressScrubberRow(
        custom_map_layout,
        _customMapControlsWidget,
        tr("Address:"),
        QStringLiteral("mapAddrSpin"),
        QStringLiteral("mapSlider"),
        QStringLiteral("mapPrevButton"),
        QStringLiteral("mapNextButton"),
        0xFFFF,
        16,
        0xE000,
        { &_mapPrevBtn, &_mapAddrSpin, &_mapNextBtn, &_mapSlider });

    auto* const step_row = new QHBoxLayout();
    step_row->addWidget(new QLabel(tr("Step:"), _customMapControlsWidget));
    _mapStepCombo = new QComboBox(_customMapControlsWidget);
    _mapStepCombo->setObjectName(QStringLiteral("mapStepCombo"));
    _mapStepCombo->addItem(tr("16 B ($10)"), 16);
    _mapStepCombo->addItem(tr("1 B ($01)"), 1);
    _mapStepCombo->addItem(tr("64 B ($40)"), 64);
    _mapStepCombo->addItem(tr("256 B ($100)"), 256);
    _mapStepCombo->addItem(tr("1 KiB ($400)"), 1024);
    step_row->addWidget(_mapStepCombo, 1);
    custom_map_layout->addLayout(step_row);

    auto* const width_row = new QHBoxLayout();
    width_row->setSpacing(4);
    _mapWidthSpin = new QSpinBox(_customMapControlsWidget);
    _mapWidthSpin->setObjectName(QStringLiteral("mapWidthSpin"));
    _mapWidthSpin->setRange(1, kMaxUiMapDimension);
    _mapWidthSpin->setValue(16);
    _mapWidthSpin->setPrefix(tr("W:"));
    _mapWidthHalfBtn = MakeCompactPushButton(tr("1/2 W"), _customMapControlsWidget, QStringLiteral("mapWidthHalfButton"));
    _mapWidthDoubleBtn = MakeCompactPushButton(tr("2x W"), _customMapControlsWidget, QStringLiteral("mapWidthDoubleButton"));
    width_row->addWidget(_mapWidthSpin, 1);
    width_row->addWidget(_mapWidthHalfBtn);
    width_row->addWidget(_mapWidthDoubleBtn);
    custom_map_layout->addLayout(width_row);

    auto* const height_row = new QHBoxLayout();
    height_row->setSpacing(4);
    _mapHeightSpin = new QSpinBox(_customMapControlsWidget);
    _mapHeightSpin->setObjectName(QStringLiteral("mapHeightSpin"));
    _mapHeightSpin->setRange(1, kMaxUiMapDimension);
    _mapHeightSpin->setValue(25);
    _mapHeightSpin->setPrefix(tr("H:"));
    _mapAutoHeightBtn = MakeCompactPushButton(tr("Auto H"), _customMapControlsWidget, QStringLiteral("mapAutoHeightButton"));
    height_row->addWidget(_mapHeightSpin, 1);
    height_row->addWidget(_mapAutoHeightBtn);
    custom_map_layout->addLayout(height_row);

    auto* const layout_row = new QHBoxLayout();
    layout_row->addWidget(new QLabel(tr("Layout:"), _customMapControlsWidget));
    _mapLayoutCombo = new QComboBox(_customMapControlsWidget);
    _mapLayoutCombo->setObjectName(QStringLiteral("mapLayoutCombo"));
    _mapLayoutCombo->addItem(tr("Row-Major"));
    _mapLayoutCombo->addItem(tr("Row-Major (Flip-Y)"));
    _mapLayoutCombo->addItem(tr("Column-Major"));
    layout_row->addWidget(_mapLayoutCombo, 1);
    custom_map_layout->addLayout(layout_row);

    _map16BitCheck = new QCheckBox(tr("16-bit LE indices"), _customMapControlsWidget);
    _map16BitCheck->setObjectName(QStringLiteral("map16BitCheck"));
    custom_map_layout->addWidget(_map16BitCheck);

    _customMapControlsWidget->setVisible(false);
    layout->addWidget(_customMapControlsWidget);
    layout->addStretch(1);
    return page;
}

QWidget* ViceInspectorPanel::buildBitmapPage()
{
    auto* const page = new QWidget(this);
    auto* const layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    layout->addWidget(MakeSectionHeader(tr("Detected Bitmaps"), page));
    _bitmapsEmptyHint = new QLabel(tr("No 8 KiB bitmap detected automatically. Set Bitmap and Screen RAM addresses below."), page);
    _bitmapsEmptyHint->setWordWrap(true);
    _bitmapsEmptyHint->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); font-size: 11px; }"));
    layout->addWidget(_bitmapsEmptyHint);

    _bitmapListWidget = new QListWidget(page);
    _bitmapListWidget->setObjectName(QStringLiteral("bitmapCandidateListWidget"));
    _bitmapListWidget->setIconSize(QSize(kBitmapThumbW, kBitmapThumbH));
    _bitmapListWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    _bitmapListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _bitmapListWidget->setSpacing(2);
    layout->addWidget(_bitmapListWidget);

    layout->addWidget(MakeHorizontalDivider(page));
    layout->addWidget(MakeSectionHeader(tr("Bitmap Parameters"), page));

    AddAddressScrubberRow(
        layout,
        page,
        tr("Bitmap:"),
        QStringLiteral("bitmapAddrSpin"),
        QStringLiteral("bitmapSlider"),
        QString(),
        QString(),
        kMaxBitmapOffset,
        0x2000,
        0x2000,
        { &_bitmapPrevBtn, &_bitmapAddrSpin, &_bitmapNextBtn, &_bitmapSlider });

    AddAddressScrubberRow(
        layout,
        page,
        tr("Screen:"),
        QStringLiteral("bitmapScreenAddrSpin"),
        QString(),
        QString(),
        QString(),
        kMaxScreenRamOffset,
        0x0400,
        0x0400,
        { &_bitmapScreenPrevBtn, &_bitmapScreenAddrSpin, &_bitmapScreenNextBtn, nullptr });

    auto* const mode_group = new QButtonGroup(page);
    auto* const mode_row = new QHBoxLayout();
    _bitmapHiResRadio = new QRadioButton(tr("Hi-Res (320x200)"), page);
    _bitmapHiResRadio->setObjectName(QStringLiteral("bitmapHiResRadio"));
    _bitmapMulticolorRadio = new QRadioButton(tr("Multicolor (160x200)"), page);
    _bitmapMulticolorRadio->setObjectName(QStringLiteral("bitmapMulticolorRadio"));
    _bitmapHiResRadio->setChecked(true);
    mode_group->addButton(_bitmapHiResRadio, 0);
    mode_group->addButton(_bitmapMulticolorRadio, 1);
    mode_row->addWidget(_bitmapHiResRadio);
    mode_row->addWidget(_bitmapMulticolorRadio);
    layout->addLayout(mode_row);

    _bitmapBgRowWidget = new QWidget(page);
    auto* const bg_row = new QHBoxLayout(_bitmapBgRowWidget);
    bg_row->setContentsMargins(0, 0, 0, 0);
    bg_row->addWidget(new QLabel(tr("Background ($D021):"), _bitmapBgRowWidget));
    _bitmapSwatchBg = MakeSwatchWidget(_bitmapBgRowWidget, QStringLiteral("bitmapSwatchBg"), tr("Background color ($D021). Click to override."));
    bg_row->addWidget(_bitmapSwatchBg);
    bg_row->addStretch(1);
    _bitmapBgRowWidget->setVisible(false);
    layout->addWidget(_bitmapBgRowWidget);

    _bitmapAdvancedToggle = new QToolButton(page);
    _bitmapAdvancedToggle->setObjectName(QStringLiteral("bitmapAdvancedToggleButton"));
    _bitmapAdvancedToggle->setText(tr("Advanced RAM Options"));
    _bitmapAdvancedToggle->setAutoRaise(true);
    _bitmapAdvancedToggle->setAttribute(Qt::WA_MacSmallSize);
    _bitmapAdvancedToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    _bitmapAdvancedToggle->setArrowType(Qt::RightArrow);
    _bitmapAdvancedToggle->setCheckable(true);
    _bitmapAdvancedToggle->setChecked(false);
    layout->addWidget(_bitmapAdvancedToggle);

    _bitmapAdvancedDrawer = new QFrame(page);
    _bitmapAdvancedDrawer->setObjectName(QStringLiteral("bitmapAdvancedDrawer"));
    static_cast<QFrame*>(_bitmapAdvancedDrawer)->setFrameShape(QFrame::StyledPanel);
    auto* const advanced_layout = new QVBoxLayout(_bitmapAdvancedDrawer);
    advanced_layout->setContentsMargins(6, 6, 6, 6);
    advanced_layout->setSpacing(5);

    _bitmapAllowUnalignedCheck = new QCheckBox(tr("Allow unaligned addresses"), _bitmapAdvancedDrawer);
    _bitmapAllowUnalignedCheck->setObjectName(QStringLiteral("bitmapAllowUnalignedCheck"));
    advanced_layout->addWidget(_bitmapAllowUnalignedCheck);

    auto* const color_ram_row = new QHBoxLayout();
    _bitmapCustomColorRamCheck = new QCheckBox(tr("Color RAM @"), _bitmapAdvancedDrawer);
    _bitmapCustomColorRamCheck->setObjectName(QStringLiteral("bitmapCustomColorRamCheck"));
    _bitmapColorRamAddrSpin = MakeHexSpinBox(_bitmapAdvancedDrawer, QStringLiteral("bitmapColorRamAddrSpin"), 0xFFFF, 256, 0xD800);
    color_ram_row->addWidget(_bitmapCustomColorRamCheck);
    color_ram_row->addWidget(_bitmapColorRamAddrSpin, 1);
    advanced_layout->addLayout(color_ram_row);

    _bitmapAdvancedDrawer->setVisible(false);
    layout->addWidget(_bitmapAdvancedDrawer);
    layout->addStretch(1);
    return page;
}

void ViceInspectorPanel::connectSignals()
{
    // Detected Scenes & Undo.
    connect(_undoAutoApplyBtn, &QPushButton::clicked, this, &ViceInspectorPanel::undoAutoApplyRequested);
    connect(_sceneListWidget, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (item == nullptr) {
            return;
        }
        const int scene_index = item->data(Qt::UserRole).toInt();
        if (scene_index >= 0 && static_cast<size_t>(scene_index) < _scenes.size()) {
            emit sceneActivated(_scenes[static_cast<size_t>(scene_index)]);
        }
    });

    connectCharsetSignals();
    connectTilesetSignals();
    connectMapSignals();
    connectBitmapSignals();
}

void ViceInspectorPanel::connectCharsetSignals()
{
    // Stage 0: Charset & Palette candidates.
    connect(_selectAllCharsetsBtn, &QPushButton::clicked, this, [this]() {
        if (!_multiCharsetEnabled || _charsets.size() <= 1U) {
            return;
        }
        std::vector<uint16_t> all_extras;
        all_extras.reserve(_charsets.size());
        for (const vchar64::vice::CharsetDiscovery& charset : _charsets) {
            if (charset.address != _primaryCharsetAddress) {
                all_extras.push_back(charset.address);
            }
        }
        std::sort(all_extras.begin(), all_extras.end());
        all_extras.erase(std::unique(all_extras.begin(), all_extras.end()), all_extras.end());
        if (all_extras != _extraCharsetAddresses) {
            _extraCharsetAddresses = std::move(all_extras);
            syncCharsetListRowStates();
            emit extraCharsetAddressesChanged(_extraCharsetAddresses);
        }
    });
    connect(_clearExtraCharsetsBtn, &QPushButton::clicked, this, [this]() {
        if (_extraCharsetAddresses.empty()) {
            return;
        }
        _extraCharsetAddresses.clear();
        syncCharsetListRowStates();
        emit extraCharsetAddressesChanged(_extraCharsetAddresses);
    });
    connect(_charsetListWidget, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (item == nullptr) {
            return;
        }
        const int charset_index = item->data(Qt::UserRole).toInt();
        if (charset_index < 0 || static_cast<size_t>(charset_index) >= _charsets.size()) {
            return;
        }
        const vchar64::vice::CharsetDiscovery& discovery = _charsets[static_cast<size_t>(charset_index)];
        // Symmetrical promotion: if this row was toggled on as an extra bank,
        // remove it from `_extraCharsetAddresses` when promoting it to Primary
        // so switching away later behaves identically for every row.
        const auto pos = std::lower_bound(
            _extraCharsetAddresses.begin(),
            _extraCharsetAddresses.end(),
            discovery.address);
        if (pos != _extraCharsetAddresses.end() && *pos == discovery.address) {
            _extraCharsetAddresses.erase(pos);
            emit extraCharsetAddressesChanged(_extraCharsetAddresses);
        }
        emit charsetDiscoveryActivated(discovery);
    });
    connect(_paletteListWidget, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (item == nullptr) {
            return;
        }
        const int palette_index = item->data(Qt::UserRole).toInt();
        if (palette_index >= 0 && static_cast<size_t>(palette_index) < _paletteClusters.size()) {
            emit paletteClusterActivated(_paletteClusters[static_cast<size_t>(palette_index)]);
        }
    });

    // Stage 0: Charset & Screen address controls.
    WireAddressScrubber(
        this,
        _charsetPrevBtn,
        _charsetAddrSpin,
        _charsetNextBtn,
        _charsetSlider,
        [this]() { return _allowUnaligned ? _charsetAddrSpin->singleStep() : 2048; },
        [this]() { return _allowUnaligned ? 0xFFFF : kMaxCharsetOffset; },
        [this]() { return _charsetAddrSpin->singleStep(); },
        [this](int address) { emit charsetAddressChanged(address); },
        [this](int address) { emit charsetAddressDragged(address); },
        [this]() { emit addressDragFinished(); },
        [this]() { emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kCharset); },
        [this](QSpinBox* spin) {
            if (!_allowUnaligned) {
                const int aligned = AlignAddressDown(spin->value(), 2048, kMaxCharsetOffset);
                if (aligned != spin->value()) {
                    spin->setValue(aligned);
                }
            }
        });

    WireAddressScrubber(
        this,
        _screenPrevBtn,
        _screenAddrSpin,
        _screenNextBtn,
        _screenSlider,
        [this]() { return _allowUnaligned ? _screenAddrSpin->singleStep() : 1024; },
        [this]() { return _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset; },
        [this]() { return _screenAddrSpin->singleStep(); },
        [this](int address) { emit screenAddressChanged(address); },
        [this](int address) { emit screenAddressDragged(address); },
        [this]() { emit addressDragFinished(); },
        [this]() { emit focusedPointerChanged(ViceMemoryMapBar::PinKind::kScreenRam); },
        [this](QSpinBox* spin) {
            if (!_allowUnaligned) {
                const int aligned = AlignAddressDown(spin->value(), 1024, kMaxScreenRamOffset);
                if (aligned != spin->value()) {
                    spin->setValue(aligned);
                }
            }
        });

    connect(_charModeCombo, &QComboBox::currentIndexChanged, this, &ViceInspectorPanel::charModeChanged);
    connect(_fgModeCombo, &QComboBox::currentIndexChanged, this, &ViceInspectorPanel::fgModeChanged);

    connect(_swatchBg, &ColorRectWidget::clicked, this, [this]() { emit swatchClicked(static_cast<int>(SwatchSlot::kBg)); });
    connect(_swatchMc1, &ColorRectWidget::clicked, this, [this]() { emit swatchClicked(static_cast<int>(SwatchSlot::kMc1)); });
    connect(_swatchMc2, &ColorRectWidget::clicked, this, [this]() { emit swatchClicked(static_cast<int>(SwatchSlot::kMc2)); });
    connect(_swatchBg3, &ColorRectWidget::clicked, this, [this]() { emit swatchClicked(static_cast<int>(SwatchSlot::kBg3)); });
    connect(_swatchFg, &ColorRectWidget::clicked, this, [this]() { emit swatchClicked(static_cast<int>(SwatchSlot::kFg)); });
    connect(_resetColorsBtn, &QPushButton::clicked, this, &ViceInspectorPanel::resetColorsRequested);

    for (size_t bank_index = 0U; bank_index < _vicBankBtns.size(); ++bank_index) {
        connect(_vicBankBtns[bank_index], &QPushButton::clicked, this, [this, bank_index]() {
            emit vicBankSelected(static_cast<int>(bank_index));
        });
    }
    connect(_charsetAdvancedToggle, &QToolButton::toggled, this, [this](bool expanded) {
        UpdateAdvancedDrawerUi(_charsetAdvancedToggle, _charsetAdvancedDrawer, expanded);
    });
    connect(_allowUnalignedCheck, &QCheckBox::toggled, this, &ViceInspectorPanel::allowUnalignedToggled);
    connect(_charsetStepCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index < 0) {
            return;
        }
        const int step = _charsetStepCombo->itemData(index).toInt();
        if (step <= 0) {
            return;
        }
        _charsetAddrSpin->setSingleStep(step);
        _charsetSlider->setSingleStep(step);
        _charsetSlider->setPageStep(step);
        if (step < 2048 && !_allowUnaligned) {
            emit allowUnalignedToggled(true);
        }
    });
    connect(_screenStepCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (index < 0) {
            return;
        }
        const int step = _screenStepCombo->itemData(index).toInt();
        if (step <= 0) {
            return;
        }
        _screenAddrSpin->setSingleStep(step);
        _screenSlider->setSingleStep(step);
        _screenSlider->setPageStep(step);
        if (step < 1024 && !_allowUnaligned) {
            emit allowUnalignedToggled(true);
        }
    });
    connect(_customColorRamCheck, &QCheckBox::toggled, this, [this](bool checked) {
        _colorRamAddrSpin->setEnabled(_validSnapshot && checked);
        emit customColorRamChanged(checked, _colorRamAddrSpin->value());
    });
    connect(_colorRamAddrSpin, &QSpinBox::valueChanged, this, [this](int value) {
        if (_customColorRamCheck->isChecked()) {
            emit customColorRamChanged(true, value);
        }
    });
}

void ViceInspectorPanel::connectTilesetSignals()
{
    connect(_scanTilesetsBtn, &QPushButton::clicked, this, &ViceInspectorPanel::scanTilesetsRequested);
    connect(_tilesetListWidget, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (item == nullptr) {
            return;
        }
        const int tileset_index = item->data(Qt::UserRole).toInt();
        if (tileset_index >= 0 && static_cast<size_t>(tileset_index) < _tilesets.size()) {
            emit tilesetDiscoveryActivated(_tilesets[static_cast<size_t>(tileset_index)]);
        }
    });
    connect(_layoutStandardRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            emit tilesetModeChanged(vchar64::vice::ViceTilesetMode::kStandard1x1);
        }
    });
    connect(_layoutFormulaicRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            emit tilesetModeChanged(vchar64::vice::ViceTilesetMode::kFormulaic);
        }
    });
    connect(_layoutTileTableRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            emit tilesetModeChanged(vchar64::vice::ViceTilesetMode::kTileTable);
        }
    });
    WireAddressScrubber(
        this,
        _tileTablePrevBtn,
        _tileTableAddrSpin,
        _tileTableNextBtn,
        _tileTableSlider,
        [this]() { return _tileTableAddrSpin->singleStep(); },
        [this]() { return _tileTableAddrSpin->maximum(); },
        [this]() { return _tileTableAddrSpin->singleStep(); },
        [this](int address) { emit tileTableAddressChanged(address); },
        [this](int address) { emit tileTableAddressDragged(address); },
        [this]() { emit addressDragFinished(); },
        []() { },
        [](QSpinBox*) { });

    const auto emit_formulaic_geometry = [this]() {
        const QSize tile_size(_tileWidthSpin->value(), _tileHeightSpin->value());
        const FormulaicPatternIndex pattern_index = FormulaicPatternFromComboIndex(
            _formulaicPatternCombo->currentIndex());
        const State::TileLayoutMode layout_mode = FormulaicLayoutModeForPattern(pattern_index);
        const int stride = (pattern_index == FormulaicPatternIndex::kLinear)
            ? 1
            : _tileInterleavedSpin->value();
        updateFormulaicControlsUi(_cachedCharacterMode);
        emit formulaicGeometryChanged(tile_size, layout_mode, stride);
    };
    const auto emit_tile_table_geometry = [this]() {
        emit tileGeometryChanged(
            QSize(_tileWidthSpin->value(), _tileHeightSpin->value()),
            _tileCountSpin->value(),
            TileLayoutForComboIndex(_tileLayoutCombo->currentIndex()));
    };
    const auto on_tile_dimension_changed = [this, emit_formulaic_geometry, emit_tile_table_geometry](int) {
        if (_layoutFormulaicRadio->isChecked()) {
            const FormulaicPatternIndex pattern_index = FormulaicPatternFromComboIndex(
                _formulaicPatternCombo->currentIndex());
            const FormulaicStrideRange stride_range = ResolveFormulaicStrideRange(
                QSize(_tileWidthSpin->value(), _tileHeightSpin->value()),
                _cachedCharacterMode,
                pattern_index);
            {
                const QSignalBlocker blocker(_tileInterleavedSpin);
                _tileInterleavedSpin->setRange(stride_range.min_stride, stride_range.max_stride);
                const int clamped_stride = std::clamp(
                    _tileInterleavedSpin->value(),
                    stride_range.min_stride,
                    stride_range.max_stride);
                if (_tileInterleavedSpin->value() != clamped_stride) {
                    _tileInterleavedSpin->setValue(clamped_stride);
                }
            }
            emit_formulaic_geometry();
        } else {
            emit_tile_table_geometry();
        }
    };
    connect(_tileWidthSpin, &QSpinBox::valueChanged, this, on_tile_dimension_changed);
    connect(_tileHeightSpin, &QSpinBox::valueChanged, this, on_tile_dimension_changed);
    connect(_formulaicPatternCombo, &QComboBox::currentIndexChanged, this, [this, emit_formulaic_geometry](int index) {
        const FormulaicPatternIndex pattern_index = FormulaicPatternFromComboIndex(index);
        const QSize tile_size(_tileWidthSpin->value(), _tileHeightSpin->value());
        const FormulaicStrideRange stride_range = ResolveFormulaicStrideRange(
            tile_size,
            _cachedCharacterMode,
            pattern_index);
        {
            const QSignalBlocker blocker(_tileInterleavedSpin);
            _tileInterleavedSpin->setRange(stride_range.min_stride, stride_range.max_stride);
            if (pattern_index == FormulaicPatternIndex::kLinear) {
                _tileInterleavedSpin->setValue(1);
            } else if (pattern_index == FormulaicPatternIndex::kInterleaved) {
                _tileInterleavedSpin->setValue(stride_range.max_stride);
            } else {
                const int default_sheet = std::clamp(16, stride_range.min_stride, stride_range.max_stride);
                _tileInterleavedSpin->setValue(default_sheet);
            }
        }
        _tileInterleavedSpin->setEnabled(
            _validSnapshot
            && _layoutFormulaicRadio->isChecked()
            && pattern_index != FormulaicPatternIndex::kLinear);
        emit_formulaic_geometry();
    });
    connect(_tileInterleavedSpin, &QSpinBox::valueChanged, this, [this, emit_formulaic_geometry](int) {
        if (_layoutFormulaicRadio->isChecked()) {
            emit_formulaic_geometry();
        }
    });
    connect(_tileCountSpin, &QSpinBox::valueChanged, this, [emit_tile_table_geometry](int) { emit_tile_table_geometry(); });
    connect(_tileLayoutCombo, &QComboBox::currentIndexChanged, this, [emit_tile_table_geometry](int) { emit_tile_table_geometry(); });

    connect(_tilesAdvancedToggle, &QToolButton::toggled, this, [this](bool expanded) {
        UpdateAdvancedDrawerUi(_tilesAdvancedToggle, _tilesAdvancedDrawer, expanded);
    });
    connect(_tileColorRamCheck, &QCheckBox::toggled, this, [this](bool checked) {
        _tileColorRamAddrSpin->setEnabled(_validSnapshot && checked);
        emit tileColorRamChanged(checked, _tileColorRamAddrSpin->value());
    });
    connect(_tileColorRamAddrSpin, &QSpinBox::valueChanged, this, [this](int address) {
        if (_tileColorRamCheck->isChecked()) {
            emit tileColorRamChanged(true, address);
        }
    });
    connect(_materialsRamCheck, &QCheckBox::toggled, this, [this](bool checked) {
        _materialsRamAddrSpin->setEnabled(_validSnapshot && checked);
        _materialsHighNibbleCheck->setEnabled(_validSnapshot && checked);
        emit materialsRamChanged(checked, _materialsRamAddrSpin->value(), _materialsHighNibbleCheck->isChecked());
    });
    connect(_materialsRamAddrSpin, &QSpinBox::valueChanged, this, [this](int address) {
        if (_materialsRamCheck->isChecked()) {
            emit materialsRamChanged(true, address, _materialsHighNibbleCheck->isChecked());
        }
    });
    connect(_materialsHighNibbleCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (_materialsRamCheck->isChecked()) {
            emit materialsRamChanged(true, _materialsRamAddrSpin->value(), checked);
        }
    });
}

void ViceInspectorPanel::connectMapSignals()
{
    connect(_scanMapsBtn, &QPushButton::clicked, this, &ViceInspectorPanel::scanMapsRequested);
    connect(_mapCandidateListWidget, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (item == nullptr) {
            return;
        }
        const int map_index = item->data(Qt::UserRole).toInt();
        if (map_index >= 0 && static_cast<size_t>(map_index) < _mapDiscoveries.size()) {
            _cropCandidateIndex = map_index;
            updateDuplicateHalfCropChip();
            emit mapDiscoveryActivated(_mapDiscoveries[static_cast<size_t>(map_index)]);
        }
    });
    connect(_duplicateHalfCropBtn, &QPushButton::clicked, this, [this]() {
        if (_cropCandidateIndex >= 0 && static_cast<size_t>(_cropCandidateIndex) < _mapDiscoveries.size()) {
            const vchar64::vice::MapDiscovery& discovery = _mapDiscoveries[static_cast<size_t>(_cropCandidateIndex)];
            if (discovery.isDuplicateHalf && discovery.suggestedUniqueCrop.has_value()) {
                emit mapDuplicateHalfCropActivated(discovery, *discovery.suggestedUniqueCrop);
            }
        }
    });
    connect(_mapSourceScreenRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            emit mapSourceChanged(false);
        }
    });
    connect(_mapSourceCustomRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            emit mapSourceChanged(true);
        }
    });
    WireAddressScrubber(
        this,
        _mapPrevBtn,
        _mapAddrSpin,
        _mapNextBtn,
        _mapSlider,
        [this]() { return _mapAddrSpin->singleStep(); },
        [this]() { return _mapAddrSpin->maximum(); },
        [this]() { return _mapAddrSpin->singleStep(); },
        [this](int address) {
            if (_mapSourceCustomRadio->isChecked()) {
                emit mapAddressChanged(address);
            }
        },
        [this](int address) {
            if (_mapSourceCustomRadio->isChecked()) {
                emit mapAddressDragged(address);
            }
        },
        [this]() { emit addressDragFinished(); },
        []() { },
        [](QSpinBox*) { });
    connect(_mapStepCombo, &QComboBox::currentIndexChanged, this, [this](int step_index) {
        if (step_index < 0) {
            return;
        }
        const int step = _mapStepCombo->itemData(step_index).toInt();
        if (step > 0) {
            _mapAddrSpin->setSingleStep(step);
            _mapSlider->setSingleStep(step);
            _mapSlider->setPageStep(step);
        }
    });

    const auto emit_map_geometry = [this]() {
        if (_mapSourceCustomRadio->isChecked()) {
            emit mapGeometryChanged(
                QSize(_mapWidthSpin->value(), _mapHeightSpin->value()),
                MapLayoutForComboIndex(_mapLayoutCombo->currentIndex()),
                _map16BitCheck->isChecked());
        }
    };
    connect(_mapWidthSpin, &QSpinBox::valueChanged, this, [emit_map_geometry](int) { emit_map_geometry(); });
    connect(_mapWidthHalfBtn, &QPushButton::clicked, this, [this]() {
        _mapWidthSpin->setValue(std::max(1, _mapWidthSpin->value() / 2));
    });
    connect(_mapWidthDoubleBtn, &QPushButton::clicked, this, [this]() {
        _mapWidthSpin->setValue(std::min(kMaxUiMapDimension, _mapWidthSpin->value() * 2));
    });
    connect(_mapHeightSpin, &QSpinBox::valueChanged, this, [emit_map_geometry](int) { emit_map_geometry(); });
    connect(_mapAutoHeightBtn, &QPushButton::clicked, this, &ViceInspectorPanel::autoHeightRequested);
    connect(_mapLayoutCombo, &QComboBox::currentIndexChanged, this, [emit_map_geometry](int) { emit_map_geometry(); });
    connect(_map16BitCheck, &QCheckBox::toggled, this, [emit_map_geometry](bool) { emit_map_geometry(); });
}

void ViceInspectorPanel::connectBitmapSignals()
{
    connect(_bitmapListWidget, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (item == nullptr) {
            return;
        }
        const int bitmap_index = item->data(Qt::UserRole).toInt();
        if (bitmap_index >= 0 && static_cast<size_t>(bitmap_index) < _bitmaps.size()) {
            emit bitmapDiscoveryActivated(_bitmaps[static_cast<size_t>(bitmap_index)]);
        }
    });
    WireAddressScrubber(
        this,
        _bitmapPrevBtn,
        _bitmapAddrSpin,
        _bitmapNextBtn,
        _bitmapSlider,
        [this]() { return _allowUnaligned ? 256 : 0x2000; },
        [this]() { return _allowUnaligned ? 0xFFFF : kMaxBitmapOffset; },
        [this]() { return _allowUnaligned ? 256 : 0x2000; },
        [this](int address) { emit bitmapAddressChanged(address); },
        [this](int address) { emit bitmapAddressDragged(address); },
        [this]() { emit addressDragFinished(); },
        []() { },
        [this](QSpinBox* spin) {
            if (!_allowUnaligned) {
                const int aligned = AlignAddressDown(spin->value(), 0x2000, kMaxBitmapOffset);
                if (aligned != spin->value()) {
                    spin->setValue(aligned);
                }
            }
        });
    WireAddressScrubber(
        this,
        _bitmapScreenPrevBtn,
        _bitmapScreenAddrSpin,
        _bitmapScreenNextBtn,
        nullptr,
        []() { return 1; },
        []() { return 0; },
        [this]() { return _allowUnaligned ? 256 : 1024; },
        [this](int address) { emit bitmapScreenAddressChanged(address); },
        [](int) { },
        []() { },
        []() { },
        [this](QSpinBox* spin) {
            if (!_allowUnaligned) {
                const int aligned = AlignAddressDown(spin->value(), 1024, kMaxScreenRamOffset);
                if (aligned != spin->value()) {
                    spin->setValue(aligned);
                }
            }
        });
    connect(_bitmapHiResRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            emit bitmapModeChanged(false);
        }
    });
    connect(_bitmapMulticolorRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            emit bitmapModeChanged(true);
        }
    });
    connect(_bitmapSwatchBg, &ColorRectWidget::clicked, this, [this]() { emit swatchClicked(static_cast<int>(SwatchSlot::kBg)); });
    connect(_bitmapAdvancedToggle, &QToolButton::toggled, this, [this](bool expanded) {
        UpdateAdvancedDrawerUi(_bitmapAdvancedToggle, _bitmapAdvancedDrawer, expanded);
    });
    connect(_bitmapAllowUnalignedCheck, &QCheckBox::toggled, this, &ViceInspectorPanel::allowUnalignedToggled);
    connect(_bitmapCustomColorRamCheck, &QCheckBox::toggled, this, [this](bool checked) {
        _bitmapColorRamAddrSpin->setEnabled(_validSnapshot && checked);
        emit customColorRamChanged(checked, _bitmapColorRamAddrSpin->value());
    });
    connect(_bitmapColorRamAddrSpin, &QSpinBox::valueChanged, this, [this](int value) {
        if (_bitmapCustomColorRamCheck->isChecked()) {
            emit customColorRamChanged(true, value);
        }
    });
}

void ViceInspectorPanel::syncCharsetControls(vchar64::vice::ViceRipSession& session)
{
    const vchar64::vice::ViceRipConfig& config = session.config();
    const bool is_bitmap = config.pictureRipMode;
    _primaryCharsetAddress = config.charsetOrBitmapAddress;
    _multiCharsetEnabled = !is_bitmap;
    _extraCharsetAddresses = session.extraCharsetAddresses();
    syncCharsetListRowStates();
    const int max_charset = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
    const int max_screen = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
    const int clamped_charset = std::clamp(static_cast<int>(config.charsetOrBitmapAddress), 0, max_charset);
    const int clamped_screen = std::clamp(static_cast<int>(config.screenRamAddress), 0, max_screen);

    {
        const QSignalBlocker charset_spin_blocker(_charsetAddrSpin);
        const QSignalBlocker charset_slider_blocker(_charsetSlider);
        const QSignalBlocker screen_spin_blocker(_screenAddrSpin);
        const QSignalBlocker screen_slider_blocker(_screenSlider);
        const QSignalBlocker char_mode_blocker(_charModeCombo);
        const QSignalBlocker fg_mode_blocker(_fgModeCombo);
        const QSignalBlocker allow_unaligned_blocker(_allowUnalignedCheck);
        const QSignalBlocker custom_color_ram_blocker(_customColorRamCheck);
        const QSignalBlocker color_ram_spin_blocker(_colorRamAddrSpin);

        _allowUnalignedCheck->setChecked(_allowUnaligned);
        _charsetAddrSpin->setMaximum(max_charset);
        _charsetSlider->setMaximum(max_charset);
        _screenAddrSpin->setMaximum(max_screen);
        _screenSlider->setMaximum(max_screen);

        if (!_allowUnaligned) {
            ResetStepToAligned(_charsetStepCombo, _charsetAddrSpin, _charsetSlider, 2048);
            ResetStepToAligned(_screenStepCombo, _screenAddrSpin, _screenSlider, 1024);
        }

        _charsetAddrSpin->setValue(clamped_charset);
        _charsetSlider->setValue(clamped_charset);
        _screenAddrSpin->setValue(clamped_screen);
        _screenSlider->setValue(clamped_screen);

        if (is_bitmap) {
            const bool is_bitmap_multicolor = (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR))
                || (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
            _charModeCombo->setCurrentIndex(is_bitmap_multicolor ? 1 : 0);
        } else {
            _charModeCombo->setCurrentIndex(std::clamp(static_cast<int>(config.characterMode), 0, 2));
        }

        const State::ForegroundColorMode fg_mode = (config.foregroundColorMode <= static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR_DEF))
            ? static_cast<State::ForegroundColorMode>(config.foregroundColorMode)
            : State::FOREGROUND_COLOR_PER_CHAR;
        _fgModeCombo->setCurrentIndex(vchar64::vice::LegacyComboIndexForForegroundMode(fg_mode));

        const bool has_custom_color_ram = (config.colorRamAddress >= 0);
        _customColorRamCheck->setChecked(has_custom_color_ram);
        if (has_custom_color_ram) {
            _colorRamAddrSpin->setValue(std::clamp(config.colorRamAddress, 0, 0xFFFF));
        }
    }

    // Auto-expand Advanced drawer only on rising edge of non-default options.
    if (_validSnapshot) {
        const bool has_charset_advanced = _allowUnaligned || (config.colorRamAddress >= 0);
        if (has_charset_advanced && !_hadNonDefaultCharsetAdvanced && !_charsetAdvancedToggle->isChecked()) {
            UpdateAdvancedDrawerUi(_charsetAdvancedToggle, _charsetAdvancedDrawer, true);
        }
        _hadNonDefaultCharsetAdvanced = has_charset_advanced;
    }

    // VIC Bank pills.
    const int current_bank = (clamped_screen >> 14) & 0x03;
    for (size_t bank_index = 0U; bank_index < _vicBankBtns.size(); ++bank_index) {
        const QSignalBlocker blocker(_vicBankBtns[bank_index]);
        _vicBankBtns[bank_index]->setChecked(static_cast<int>(bank_index) == current_bank);
        _vicBankBtns[bank_index]->setEnabled(_validSnapshot);
    }

    // Palette swatches.
    const std::array<uint8_t, 64> vic = session.effectiveVicRegisters();
    const uint8_t fg_color = vchar64::vice::EffectiveGlobalForeground(session.paletteOverrides());
    _swatchBg->setColorIndex(static_cast<int>(vic[0x21U] & 0x0FU));
    _swatchMc1->setColorIndex(static_cast<int>(vic[0x22U] & 0x0FU));
    _swatchMc2->setColorIndex(static_cast<int>(vic[0x23U] & 0x0FU));
    _swatchBg3->setColorIndex(static_cast<int>(vic[0x24U] & 0x0FU));
    _swatchFg->setColorIndex(static_cast<int>(fg_color & 0x0FU));

    const bool is_multicolor = !is_bitmap && (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
    const bool is_ecm = !is_bitmap && (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));
    _labelBg->setText(is_ecm ? tr("BG0:") : tr("BG:"));
    _labelMc1->setText(is_ecm ? tr("BG1:") : tr("MC1:"));
    _labelMc2->setText(is_ecm ? tr("BG2:") : tr("MC2:"));
    _labelMc1->setVisible(is_multicolor || is_ecm);
    _swatchMc1->setVisible(is_multicolor || is_ecm);
    _labelMc2->setVisible(is_multicolor || is_ecm);
    _swatchMc2->setVisible(is_multicolor || is_ecm);
    _labelBg3->setVisible(is_ecm);
    _swatchBg3->setVisible(is_ecm);
    _labelFg->setVisible(!is_bitmap);
    _swatchFg->setVisible(!is_bitmap);

    _charsetPrevBtn->setEnabled(_validSnapshot);
    _charsetAddrSpin->setEnabled(_validSnapshot);
    _charsetNextBtn->setEnabled(_validSnapshot);
    _charsetSlider->setEnabled(_validSnapshot);
    _screenPrevBtn->setEnabled(_validSnapshot);
    _screenAddrSpin->setEnabled(_validSnapshot);
    _screenNextBtn->setEnabled(_validSnapshot);
    _screenSlider->setEnabled(_validSnapshot);
    _charModeCombo->setEnabled(_validSnapshot && !is_bitmap);
    _fgModeCombo->setEnabled(_validSnapshot && !is_bitmap);
    _swatchBg->setEnabled(_validSnapshot);
    _swatchMc1->setEnabled(_validSnapshot);
    _swatchMc2->setEnabled(_validSnapshot);
    _swatchBg3->setEnabled(_validSnapshot);
    _swatchFg->setEnabled(_validSnapshot);
    _resetColorsBtn->setEnabled(_validSnapshot);
    _allowUnalignedCheck->setEnabled(_validSnapshot);
    _charsetStepCombo->setEnabled(_validSnapshot);
    _screenStepCombo->setEnabled(_validSnapshot);
    _customColorRamCheck->setEnabled(_validSnapshot);
    _colorRamAddrSpin->setEnabled(_validSnapshot && _customColorRamCheck->isChecked());
}

void ViceInspectorPanel::syncTilesetControls(const vchar64::vice::ViceRipConfig& config)
{
    const bool is_bitmap = config.pictureRipMode;
    const bool is_formulaic = !is_bitmap && (config.tilesetMode == vchar64::vice::ViceTilesetMode::kFormulaic);
    const bool is_tile_table = !is_bitmap && (config.tilesetMode == vchar64::vice::ViceTilesetMode::kTileTable);
    const bool is_multi_char = is_formulaic || is_tile_table;

    {
        const QSignalBlocker standard_layout_blocker(_layoutStandardRadio);
        const QSignalBlocker formulaic_layout_blocker(_layoutFormulaicRadio);
        const QSignalBlocker tile_table_layout_blocker(_layoutTileTableRadio);
        const QSignalBlocker formulaic_pattern_blocker(_formulaicPatternCombo);
        const QSignalBlocker tile_interleaved_blocker(_tileInterleavedSpin);
        const QSignalBlocker tile_table_spin_blocker(_tileTableAddrSpin);
        const QSignalBlocker tile_table_slider_blocker(_tileTableSlider);
        const QSignalBlocker tile_width_blocker(_tileWidthSpin);
        const QSignalBlocker tile_height_blocker(_tileHeightSpin);
        const QSignalBlocker tile_count_blocker(_tileCountSpin);
        const QSignalBlocker tile_layout_blocker(_tileLayoutCombo);
        const QSignalBlocker tile_color_check_blocker(_tileColorRamCheck);
        const QSignalBlocker tile_color_spin_blocker(_tileColorRamAddrSpin);
        const QSignalBlocker materials_check_blocker(_materialsRamCheck);
        const QSignalBlocker materials_spin_blocker(_materialsRamAddrSpin);
        const QSignalBlocker materials_nibble_blocker(_materialsHighNibbleCheck);

        _layoutStandardRadio->setChecked(!is_multi_char);
        _layoutFormulaicRadio->setChecked(is_formulaic);
        _layoutTileTableRadio->setChecked(is_tile_table);
        _tileTableAddrSpin->setValue(std::clamp(static_cast<int>(config.tileTableAddress), 0, 0xFFFF));
        _tileTableSlider->setValue(std::clamp(static_cast<int>(config.tileTableAddress), 0, 0xFFFF));
        if (_validSnapshot) {
            _tileWidthSpin->setValue(std::clamp(config.tileSize.width(), 1, kMaxUiTileDimension));
            _tileHeightSpin->setValue(std::clamp(config.tileSize.height(), 1, kMaxUiTileDimension));
        }
        _tileCountSpin->setValue(std::clamp(config.tileCount, 1, State::kMaxArbitraryTiles));
        _tileLayoutCombo->setCurrentIndex(std::clamp(static_cast<int>(config.tileLayout), 0, 3));

        const FormulaicPatternIndex pattern_index = (config.formulaicLayoutMode == State::TILE_LAYOUT_FORMULA_SHEET)
            ? FormulaicPatternIndex::kSheet
            : ((config.tileInterleaved > 1) ? FormulaicPatternIndex::kInterleaved : FormulaicPatternIndex::kLinear);
        _formulaicPatternCombo->setCurrentIndex(static_cast<int>(pattern_index));
        const FormulaicStrideRange stride_range = ResolveFormulaicStrideRange(
            QSize(_tileWidthSpin->value(), _tileHeightSpin->value()),
            config.characterMode,
            pattern_index);
        _tileInterleavedSpin->setRange(stride_range.min_stride, stride_range.max_stride);
        _tileInterleavedSpin->setValue(
            std::clamp(config.tileInterleaved, stride_range.min_stride, stride_range.max_stride));
        updateFormulaicControlsUi(config.characterMode);

        const bool has_tile_colors = (config.tileOrCharColorRamAddress >= 0);
        _tileColorRamCheck->setChecked(has_tile_colors);
        if (has_tile_colors) {
            _tileColorRamAddrSpin->setValue(std::clamp(config.tileOrCharColorRamAddress, 0, 0xFFFF));
        }
        const bool has_materials = (config.charMaterialsRamAddress >= 0);
        _materialsRamCheck->setChecked(has_materials);
        if (has_materials) {
            _materialsRamAddrSpin->setValue(std::clamp(config.charMaterialsRamAddress, 0, 0xFFFF));
        }
        _materialsHighNibbleCheck->setChecked(config.charMaterialsHighNibble);
    }

    if (_validSnapshot) {
        const bool has_tiles_advanced = (config.tileOrCharColorRamAddress >= 0)
            || (config.charMaterialsRamAddress >= 0);
        if (has_tiles_advanced && !_hadNonDefaultTilesAdvanced && !_tilesAdvancedToggle->isChecked()) {
            UpdateAdvancedDrawerUi(_tilesAdvancedToggle, _tilesAdvancedDrawer, true);
        }
        _hadNonDefaultTilesAdvanced = has_tiles_advanced;
    }

    _tileGeometryWidget->setVisible(is_multi_char);
    _tileCountSpin->setVisible(is_tile_table);
    _formulaicControlsWidget->setVisible(is_formulaic);
    _tileTableControlsWidget->setVisible(is_tile_table);

    const FormulaicPatternIndex current_pattern = FormulaicPatternFromComboIndex(
        _formulaicPatternCombo->currentIndex());
    _scanTilesetsBtn->setEnabled(_validSnapshot && !is_bitmap);
    _layoutStandardRadio->setEnabled(_validSnapshot);
    _layoutFormulaicRadio->setEnabled(_validSnapshot);
    _layoutTileTableRadio->setEnabled(_validSnapshot);
    _tileWidthSpin->setEnabled(_validSnapshot && is_multi_char);
    _tileHeightSpin->setEnabled(_validSnapshot && is_multi_char);
    _formulaicPatternCombo->setEnabled(_validSnapshot && is_formulaic);
    _tileInterleavedSpin->setEnabled(
        _validSnapshot
        && is_formulaic
        && (current_pattern != FormulaicPatternIndex::kLinear));
    _tileTablePrevBtn->setEnabled(_validSnapshot && is_tile_table);
    _tileTableAddrSpin->setEnabled(_validSnapshot && is_tile_table);
    _tileTableNextBtn->setEnabled(_validSnapshot && is_tile_table);
    _tileTableSlider->setEnabled(_validSnapshot && is_tile_table);
    _tileCountSpin->setEnabled(_validSnapshot && is_tile_table);
    _tileLayoutCombo->setEnabled(_validSnapshot && is_tile_table);
    _tileColorRamCheck->setEnabled(_validSnapshot && !is_bitmap);
    _tileColorRamAddrSpin->setEnabled(_validSnapshot && !is_bitmap && _tileColorRamCheck->isChecked());
    _materialsRamCheck->setEnabled(_validSnapshot && !is_bitmap);
    _materialsRamAddrSpin->setEnabled(_validSnapshot && !is_bitmap && _materialsRamCheck->isChecked());
    _materialsHighNibbleCheck->setEnabled(_validSnapshot && !is_bitmap && _materialsRamCheck->isChecked());
}

void ViceInspectorPanel::syncMapControls(const vchar64::vice::ViceRipConfig& config)
{
    const bool is_bitmap = config.pictureRipMode;
    const bool is_custom_map = !is_bitmap && (config.mapRamAddress >= 0);

    {
        const QSignalBlocker screen_source_blocker(_mapSourceScreenRadio);
        const QSignalBlocker custom_source_blocker(_mapSourceCustomRadio);
        const QSignalBlocker map_addr_blocker(_mapAddrSpin);
        const QSignalBlocker map_slider_blocker(_mapSlider);
        const QSignalBlocker map_width_blocker(_mapWidthSpin);
        const QSignalBlocker map_height_blocker(_mapHeightSpin);
        const QSignalBlocker map_layout_blocker(_mapLayoutCombo);
        const QSignalBlocker map_16bit_blocker(_map16BitCheck);

        _mapSourceCustomRadio->setChecked(is_custom_map);
        _mapSourceScreenRadio->setChecked(!is_custom_map);
        if (is_custom_map) {
            const int map_address = std::clamp(config.mapRamAddress, 0, 0xFFFF);
            _mapAddrSpin->setValue(map_address);
            _mapSlider->setValue(map_address);
            _mapWidthSpin->setValue(std::clamp(config.mapSize.width(), 1, kMaxUiMapDimension));
            _mapHeightSpin->setValue(std::clamp(config.mapSize.height(), 1, kMaxUiMapDimension));
        }
        _mapLayoutCombo->setCurrentIndex(std::clamp(static_cast<int>(config.mapLayout), 0, 2));
        _map16BitCheck->setChecked(config.map16BitLE);
    }

    if (_hasRenderedMapThumbs
        && (_lastMapThumbLayout != config.mapLayout || _lastMapThumb16BitLE != config.map16BitLE)) {
        markThumbnailStageDirty(ViceViewportToolbar::StageKind::kMap);
    }

    _customMapControlsWidget->setVisible(is_custom_map);

    _scanMapsBtn->setEnabled(_validSnapshot && !is_bitmap);
    _mapSourceScreenRadio->setEnabled(_validSnapshot && !is_bitmap);
    _mapSourceCustomRadio->setEnabled(_validSnapshot && !is_bitmap);
    const bool custom_map_enabled = _validSnapshot && !is_bitmap && is_custom_map;
    _mapPrevBtn->setEnabled(custom_map_enabled);
    _mapAddrSpin->setEnabled(custom_map_enabled);
    _mapNextBtn->setEnabled(custom_map_enabled);
    _mapSlider->setEnabled(custom_map_enabled);
    _mapStepCombo->setEnabled(custom_map_enabled);
    _mapWidthSpin->setEnabled(custom_map_enabled);
    _mapWidthHalfBtn->setEnabled(custom_map_enabled);
    _mapWidthDoubleBtn->setEnabled(custom_map_enabled);
    _mapHeightSpin->setEnabled(custom_map_enabled);
    _mapAutoHeightBtn->setEnabled(custom_map_enabled);
    _mapLayoutCombo->setEnabled(custom_map_enabled);
    _map16BitCheck->setEnabled(custom_map_enabled);
}

void ViceInspectorPanel::syncBitmapControls(vchar64::vice::ViceRipSession& session)
{
    const vchar64::vice::ViceRipConfig& config = session.config();
    const bool is_bitmap = config.pictureRipMode;
    const int max_bitmap = _allowUnaligned ? 0xFFFF : kMaxBitmapOffset;
    const int max_screen = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
    const int clamped_bitmap = std::clamp(static_cast<int>(config.charsetOrBitmapAddress), 0, max_bitmap);
    const int clamped_screen = std::clamp(static_cast<int>(config.screenRamAddress), 0, max_screen);

    {
        const QSignalBlocker bitmap_spin_blocker(_bitmapAddrSpin);
        const QSignalBlocker bitmap_slider_blocker(_bitmapSlider);
        const QSignalBlocker bitmap_screen_blocker(_bitmapScreenAddrSpin);
        const QSignalBlocker bitmap_hires_blocker(_bitmapHiResRadio);
        const QSignalBlocker bitmap_multicolor_blocker(_bitmapMulticolorRadio);
        const QSignalBlocker bitmap_unaligned_blocker(_bitmapAllowUnalignedCheck);
        const QSignalBlocker bitmap_color_check_blocker(_bitmapCustomColorRamCheck);
        const QSignalBlocker bitmap_color_spin_blocker(_bitmapColorRamAddrSpin);

        const int bitmap_step = _allowUnaligned ? 256 : 0x2000;
        const int screen_step = _allowUnaligned ? 256 : 1024;
        _bitmapAllowUnalignedCheck->setChecked(_allowUnaligned);
        _bitmapAddrSpin->setMaximum(max_bitmap);
        _bitmapAddrSpin->setSingleStep(bitmap_step);
        _bitmapSlider->setMaximum(max_bitmap);
        _bitmapSlider->setSingleStep(bitmap_step);
        _bitmapSlider->setPageStep(bitmap_step);
        _bitmapScreenAddrSpin->setMaximum(max_screen);
        _bitmapScreenAddrSpin->setSingleStep(screen_step);

        _bitmapAddrSpin->setValue(clamped_bitmap);
        _bitmapSlider->setValue(clamped_bitmap);
        _bitmapScreenAddrSpin->setValue(clamped_screen);

        const bool is_bitmap_multicolor = is_bitmap
            ? ((config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR))
                  || (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR)))
            : (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
        _bitmapMulticolorRadio->setChecked(is_bitmap_multicolor);
        _bitmapHiResRadio->setChecked(!is_bitmap_multicolor);

        const bool has_custom_color_ram = (config.colorRamAddress >= 0);
        _bitmapCustomColorRamCheck->setChecked(has_custom_color_ram);
        if (has_custom_color_ram) {
            _bitmapColorRamAddrSpin->setValue(std::clamp(config.colorRamAddress, 0, 0xFFFF));
        }
    }

    const std::array<uint8_t, 64> vic = session.effectiveVicRegisters();
    _bitmapSwatchBg->setColorIndex(static_cast<int>(vic[0x21U] & 0x0FU));
    _bitmapBgRowWidget->setVisible(_bitmapMulticolorRadio->isChecked());

    _bitmapPrevBtn->setEnabled(_validSnapshot);
    _bitmapAddrSpin->setEnabled(_validSnapshot);
    _bitmapNextBtn->setEnabled(_validSnapshot);
    _bitmapSlider->setEnabled(_validSnapshot);
    _bitmapScreenPrevBtn->setEnabled(_validSnapshot);
    _bitmapScreenAddrSpin->setEnabled(_validSnapshot);
    _bitmapScreenNextBtn->setEnabled(_validSnapshot);
    _bitmapHiResRadio->setEnabled(_validSnapshot);
    _bitmapMulticolorRadio->setEnabled(_validSnapshot);
    _bitmapSwatchBg->setEnabled(_validSnapshot);
    _bitmapAllowUnalignedCheck->setEnabled(_validSnapshot);
    _bitmapCustomColorRamCheck->setEnabled(_validSnapshot);
    _bitmapColorRamAddrSpin->setEnabled(_validSnapshot && _bitmapCustomColorRamCheck->isChecked());
}

void ViceInspectorPanel::rebuildSceneList()
{
    const QSignalBlocker blocker(_sceneListWidget);
    _sceneListWidget->clear();
    for (size_t scene_index = 0U; scene_index < _scenes.size(); ++scene_index) {
        const vchar64::vice::ViceSceneDiscovery& scene = _scenes[scene_index];
        QString subtitle = scene.subtitle;
        if (scene.isLiveVic && _isC128 && !subtitle.contains(QStringLiteral("C128"))) {
            const QString prefix = tr("C128 B%1").arg(_ramBank);
            subtitle = subtitle.isEmpty() ? prefix : QStringLiteral("%1 · %2").arg(prefix, subtitle);
        }
        const QString text = subtitle.isEmpty()
            ? scene.title
            : QStringLiteral("%1\n%2").arg(scene.title, subtitle);
        auto* const item = new QListWidgetItem(text, _sceneListWidget);
        item->setData(Qt::UserRole, static_cast<int>(scene_index));
        item->setToolTip(tr("Click to apply scene: %1").arg(subtitle));
    }
    FitListHeight(_sceneListWidget, 40, 170);
}

void ViceInspectorPanel::rebuildCharsetList()
{
    constexpr int kRowHeightPx = kCharsetThumbPx + 8;
    constexpr int kBankActionWidthPx = 64;

    const QSignalBlocker blocker(_charsetListWidget);
    _charsetListWidget->clear();
    _charsetRowWidgets.clear();
    _charsetRowWidgets.reserve(_charsets.size());

    for (size_t charset_index = 0U; charset_index < _charsets.size(); ++charset_index) {
        const uint16_t address = _charsets[charset_index].address;

        auto* const item = new QListWidgetItem(_charsetListWidget);
        item->setData(Qt::UserRole, static_cast<int>(charset_index));
        item->setSizeHint(QSize(0, kRowHeightPx));

        auto* const row_widget = new QWidget(_charsetListWidget);
        row_widget->setAutoFillBackground(false);
        auto* const row_layout = new QHBoxLayout(row_widget);
        row_layout->setContentsMargins(4, 3, 6, 3);
        row_layout->setSpacing(8);

        auto* const thumb_label = new QLabel(row_widget);
        thumb_label->setFixedSize(kCharsetThumbPx, kCharsetThumbPx);
        thumb_label->setAlignment(Qt::AlignCenter);
        thumb_label->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        row_layout->addWidget(thumb_label);

        auto* const text_col = new QWidget(row_widget);
        text_col->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        auto* const text_vbox = new QVBoxLayout(text_col);
        text_vbox->setContentsMargins(0, 0, 0, 0);
        text_vbox->setSpacing(1);

        auto* const address_label = new QLabel(FormatHex4(address), text_col);
        address_label->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        address_label->setStyleSheet(QStringLiteral("QLabel { font-weight: 600; }"));
        text_vbox->addWidget(address_label);

        auto* const tags_label = new QLabel(text_col);
        tags_label->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        tags_label->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); font-size: 11px; }"));
        text_vbox->addWidget(tags_label);

        row_layout->addWidget(text_col, 1);

        auto* const primary_badge = new QLabel(tr("Primary"), row_widget);
        primary_badge->setObjectName(QStringLiteral("charsetPrimaryBadge"));
        primary_badge->setAlignment(Qt::AlignCenter);
        primary_badge->setFixedSize(kBankActionWidthPx, 24);
        primary_badge->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        primary_badge->setStyleSheet(QStringLiteral(
            "QLabel {"
            " background-color: palette(alternateBase);"
            " color: palette(text);"
            " border: 1px solid palette(mid);"
            " border-radius: 3px;"
            " font-size: 11px;"
            " font-weight: 600;"
            "}"));
        row_layout->addWidget(primary_badge);

        auto* const bank_btn = new QPushButton(tr("+ Bank"), row_widget);
        bank_btn->setObjectName(QStringLiteral("charsetBankToggleButton"));
        bank_btn->setCheckable(true);
        bank_btn->setFocusPolicy(Qt::NoFocus);
        bank_btn->setFixedSize(kBankActionWidthPx, 24);
        bank_btn->setStyleSheet(QStringLiteral(
            "QPushButton {"
            " font-size: 11px;"
            " padding: 1px 4px;"
            " border-radius: 3px;"
            "}"
            "QPushButton:checked {"
            " background-color: palette(highlight);"
            " color: palette(highlightedText);"
            " font-weight: 600;"
            "}"));
        connect(bank_btn, &QPushButton::toggled, this, [this, address](bool checked) {
            toggleExtraCharsetAddress(address, checked);
        });
        row_layout->addWidget(bank_btn);

        _charsetListWidget->setItemWidget(item, row_widget);
        _charsetRowWidgets.push_back(CharsetRowWidgets {
            thumb_label,
            address_label,
            tags_label,
            primary_badge,
            bank_btn,
        });
    }

    syncCharsetListRowStates();
    FitListHeight(_charsetListWidget, kRowHeightPx, 208);
}

void ViceInspectorPanel::syncCharsetListRowStates()
{
    const QSignalBlocker blocker(_charsetListWidget);
    const int count = std::min(_charsetListWidget->count(), static_cast<int>(_charsets.size()));
    int primary_row = -1;
    bool has_unchecked_non_primary = false;

    for (int charset_index = 0; charset_index < count; ++charset_index) {
        QListWidgetItem* const item = _charsetListWidget->item(charset_index);
        if (item == nullptr) {
            continue;
        }
        const vchar64::vice::CharsetDiscovery& charset = _charsets[static_cast<size_t>(charset_index)];
        const bool is_primary = _multiCharsetEnabled && (charset.address == _primaryCharsetAddress);
        if (is_primary && primary_row < 0) {
            primary_row = charset_index;
        }

        QStringList tags;
        if (charset.isActiveVic) {
            tags.append(tr("Active"));
        }
        if (charset.referencedBy6502) {
            tags.append(tr("6502"));
        }
        tags.append(charset.multicolorHint ? tr("MC") : tr("HR"));
        if (charset.isHalfCharset) {
            tags.append(tr("128c"));
        }
        const QString tags_text = tags.join(QStringLiteral(" · "));
        item->setText(QStringLiteral("%1  [%2]").arg(FormatHex4(charset.address), tags_text));

        const bool is_extra = !is_primary
            && std::binary_search(_extraCharsetAddresses.cbegin(), _extraCharsetAddresses.cend(), charset.address);
        if (!is_primary && !is_extra) {
            has_unchecked_non_primary = true;
        }

        if (static_cast<size_t>(charset_index) < _charsetRowWidgets.size()) {
            const CharsetRowWidgets& row = _charsetRowWidgets[static_cast<size_t>(charset_index)];
            if (row.addressLabel != nullptr) {
                row.addressLabel->setText(FormatHex4(charset.address));
            }
            if (row.tagsLabel != nullptr) {
                row.tagsLabel->setText(tags_text);
            }
            if (row.primaryBadge != nullptr) {
                row.primaryBadge->setVisible(_multiCharsetEnabled && is_primary);
            }
            if (row.bankToggleBtn != nullptr) {
                const QSignalBlocker btn_blocker(row.bankToggleBtn);
                row.bankToggleBtn->setVisible(_multiCharsetEnabled && !is_primary);
                row.bankToggleBtn->setChecked(is_extra);
                row.bankToggleBtn->setText(is_extra ? tr("✓ Bank") : tr("+ Bank"));
                row.bankToggleBtn->setToolTip(is_extra
                        ? tr("Included as an extra bank (click to remove)")
                        : tr("Click to also import %1 as an extra bank").arg(FormatHex4(charset.address)));
            }
        }

        if (!_multiCharsetEnabled) {
            item->setToolTip(tr("Charset @ %1 · Gap %2 · Entropy %3")
                    .arg(FormatHex4(charset.address))
                    .arg(charset.periodicityGap, 0, 'f', 3)
                    .arg(charset.entropy, 0, 'f', 2));
        } else if (is_primary) {
            item->setToolTip(tr("Primary charset @ %1 (imported as primary bank) · Gap %2 · Entropy %3")
                    .arg(FormatHex4(charset.address))
                    .arg(charset.periodicityGap, 0, 'f', 3)
                    .arg(charset.entropy, 0, 'f', 2));
        } else {
            item->setToolTip(tr("Charset @ %1 · Click row to preview as primary; click + Bank to also import as an extra bank · Gap %2 · Entropy %3")
                    .arg(FormatHex4(charset.address))
                    .arg(charset.periodicityGap, 0, 'f', 3)
                    .arg(charset.entropy, 0, 'f', 2));
        }
    }

    if (primary_row >= 0) {
        _charsetListWidget->setCurrentRow(primary_row);
    } else {
        _charsetListWidget->clearSelection();
    }

    const bool show_multi_controls = _multiCharsetEnabled && _charsets.size() > 1U;
    if (_charsetsMultiHint != nullptr) {
        _charsetsMultiHint->setVisible(show_multi_controls);
    }
    if (_selectAllCharsetsBtn != nullptr) {
        _selectAllCharsetsBtn->setVisible(show_multi_controls);
        _selectAllCharsetsBtn->setEnabled(has_unchecked_non_primary);
    }
    if (_clearExtraCharsetsBtn != nullptr) {
        _clearExtraCharsetsBtn->setVisible(show_multi_controls);
        _clearExtraCharsetsBtn->setEnabled(!_extraCharsetAddresses.empty());
    }
}

void ViceInspectorPanel::toggleExtraCharsetAddress(uint16_t address, bool include)
{
    if (!_multiCharsetEnabled || address == _primaryCharsetAddress) {
        syncCharsetListRowStates();
        return;
    }

    const auto pos = std::lower_bound(_extraCharsetAddresses.begin(), _extraCharsetAddresses.end(), address);
    const bool already_present = (pos != _extraCharsetAddresses.end() && *pos == address);
    bool changed = false;
    if (include && !already_present) {
        _extraCharsetAddresses.insert(pos, address);
        changed = true;
    } else if (!include && already_present) {
        _extraCharsetAddresses.erase(pos);
        changed = true;
    }

    syncCharsetListRowStates();
    if (changed) {
        emit extraCharsetAddressesChanged(_extraCharsetAddresses);
    }
}

void ViceInspectorPanel::rebuildPaletteList()
{
    const QSignalBlocker blocker(_paletteListWidget);
    _paletteListWidget->clear();
    for (size_t palette_index = 0U; palette_index < _paletteClusters.size(); ++palette_index) {
        const vchar64::vice::VicRegisterCluster& cluster = _paletteClusters[palette_index];
        std::vector<uint8_t> colors;
        if (cluster.d021.has_value()) {
            colors.push_back(*cluster.d021);
        }
        if (cluster.d022.has_value()) {
            colors.push_back(*cluster.d022);
        }
        if (cluster.d023.has_value()) {
            colors.push_back(*cluster.d023);
        }
        if (cluster.d024.has_value()) {
            colors.push_back(*cluster.d024);
        }
        QString label = FormatHex4(cluster.codeAddress);
        if (!colors.empty()) {
            QStringList values;
            for (const uint8_t color : colors) {
                values.append(QString::number(color));
            }
            label.append(tr(" · BG %1").arg(values.join(QStringLiteral(","))));
        } else if (cluster.d018.has_value()) {
            label.append(QStringLiteral(" · $D018=%1").arg(FormatHex2(*cluster.d018)));
        }
        auto* const item = new QListWidgetItem(RenderSwatchStripIcon(colors), label, _paletteListWidget);
        item->setData(Qt::UserRole, static_cast<int>(palette_index));
    }
    _palettesSection->setVisible(!_paletteClusters.empty());
    FitListHeight(_paletteListWidget, 28, 120);
}

void ViceInspectorPanel::rebuildTilesetList()
{
    const QSignalBlocker blocker(_tilesetListWidget);
    _tilesetListWidget->clear();
    for (size_t tileset_index = 0U; tileset_index < _tilesets.size(); ++tileset_index) {
        const vchar64::vice::TilesetDiscovery& tileset = _tilesets[tileset_index];
        QString label;
        if (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
            const QString pattern = (tileset.formulaicLayoutMode == State::TILE_LAYOUT_FORMULA_SHEET)
                ? tr("%1-col Sheet").arg(tileset.tileInterleaved)
                : ((tileset.tileInterleaved <= 1)
                          ? tr("Linear")
                          : tr("Interleaved +%1").arg(tileset.tileInterleaved));
            label = tr("Formulaic %1x%2 · %3\nCS %4 · %5 tiles")
                        .arg(tileset.tileSize.width())
                        .arg(tileset.tileSize.height())
                        .arg(pattern, FormatHex4(tileset.charsetAddress))
                        .arg(tileset.tileCount);
        } else if (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kSeuckBlocks) {
            label = tr("SEUCK %1 · %2x %3x%4\nCS %5 · Colors %6")
                        .arg(FormatHex4(tileset.address))
                        .arg(tileset.tileCount)
                        .arg(tileset.tileSize.width())
                        .arg(tileset.tileSize.height())
                        .arg(
                            FormatHex4(tileset.charsetAddress),
                            (tileset.tileColorRamAddress >= 0) ? FormatHex4(static_cast<unsigned int>(tileset.tileColorRamAddress)) : tr("auto"));
        } else if (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kLiveScreenBlocks) {
            label = tr("Screen %1x%2 (%3 tiles)\nCS %4%5")
                        .arg(tileset.tileSize.width())
                        .arg(tileset.tileSize.height())
                        .arg(tileset.tileCount)
                        .arg(FormatHex4(tileset.charsetAddress))
                        .arg(tileset.isFormulaic ? tr(" · Formulaic") : QString());
        } else {
            label = tr("%1 · %2x %3x%4\nCS %5 · %6")
                        .arg(FormatHex4(tileset.address))
                        .arg(tileset.tileCount)
                        .arg(tileset.tileSize.width())
                        .arg(tileset.tileSize.height())
                        .arg(FormatHex4(tileset.charsetAddress), TileLayoutShortName(tileset.layout));
        }
        auto* const item = new QListWidgetItem(label, _tilesetListWidget);
        item->setData(Qt::UserRole, static_cast<int>(tileset_index));
    }
    _tilesetsEmptyHint->setVisible(_tilesets.empty());
    _tilesetListWidget->setVisible(!_tilesets.empty());
    FitListHeight(_tilesetListWidget, 44, 184);
}

void ViceInspectorPanel::rebuildMapList()
{
    const QSignalBlocker blocker(_mapCandidateListWidget);
    _mapCandidateListWidget->clear();
    _cropCandidateIndex = -1;
    for (size_t map_index = 0U; map_index < _mapDiscoveries.size(); ++map_index) {
        const vchar64::vice::MapDiscovery& map_discovery = _mapDiscoveries[map_index];
        QString label = QStringLiteral("%1 (%2x%3)")
                            .arg(FormatHex4(map_discovery.address))
                            .arg(map_discovery.width)
                            .arg(map_discovery.height);
        QStringList details;
        if (map_discovery.matchedLiveScreen) {
            // Structural SEUCK matches set matchedLiveScreen with a zero match ratio.
            if (map_discovery.screenMatchRatio > 0.0) {
                details.append(tr("Live Match %1%").arg(static_cast<int>(map_discovery.screenMatchRatio * 100.0 + 0.5)));
            } else {
                details.append(tr("Live Match"));
            }
            details.append(MapLayoutShortName(map_discovery.suggestedLayout));
        } else if (map_discovery.layoutInferred && map_discovery.suggestedLayout != vchar64::vice::ViceMapLayout::kRowMajor) {
            details.append(MapLayoutShortName(map_discovery.suggestedLayout));
        }
        if (map_discovery.is16BitLE) {
            details.append(tr("16-bit"));
        }
        if (map_discovery.isDuplicateHalf) {
            details.append(tr("Dup %1%").arg(static_cast<int>(map_discovery.nonDominantMatch * 100.0 + 0.5)));
            if (_cropCandidateIndex < 0) {
                _cropCandidateIndex = static_cast<int>(map_index);
            }
        }
        if (!details.isEmpty()) {
            label.append(QStringLiteral("\n%1").arg(details.join(QStringLiteral(" · "))));
        }
        auto* const item = new QListWidgetItem(label, _mapCandidateListWidget);
        item->setData(Qt::UserRole, static_cast<int>(map_index));
    }
    _mapsEmptyHint->setVisible(_mapDiscoveries.empty());
    _mapCandidateListWidget->setVisible(!_mapDiscoveries.empty());
    FitListHeight(_mapCandidateListWidget, 54, 210);
    updateDuplicateHalfCropChip();
}

void ViceInspectorPanel::rebuildBitmapList()
{
    const QSignalBlocker blocker(_bitmapListWidget);
    _bitmapListWidget->clear();
    for (size_t bitmap_index = 0U; bitmap_index < _bitmaps.size(); ++bitmap_index) {
        const vchar64::vice::BitmapDiscovery& bitmap = _bitmaps[bitmap_index];
        const QString label = QStringLiteral("%1 (%2)\nSR %3%4")
                                  .arg(
                                      FormatHex4(bitmap.address),
                                      bitmap.suggestedMulticolor ? tr("MC") : tr("HR"),
                                      FormatHex4(bitmap.screenRamAddress),
                                      bitmap.isActiveVic ? tr(" · Active") : QString());
        auto* const item = new QListWidgetItem(label, _bitmapListWidget);
        item->setData(Qt::UserRole, static_cast<int>(bitmap_index));
    }
    _bitmapsEmptyHint->setVisible(_bitmaps.empty());
    _bitmapListWidget->setVisible(!_bitmaps.empty());
    FitListHeight(_bitmapListWidget, kBitmapThumbH + 10, 180);
}

void ViceInspectorPanel::refreshCharsetThumbnails(const uint8_t* ram_64k, const State* preview_state)
{
    ++_stageThumbnailRefreshCounts[static_cast<size_t>(ViceViewportToolbar::StageKind::kCharset)];
    const int charset_count = std::min(_charsetListWidget->count(), static_cast<int>(_charsets.size()));
    for (int charset_index = 0; charset_index < charset_count; ++charset_index) {
        if (QListWidgetItem* const item = _charsetListWidget->item(charset_index)) {
            const vchar64::vice::CharsetDiscovery& charset = _charsets[static_cast<size_t>(charset_index)];
            const bool is_multicolor = charset.isActiveVic
                ? (_activeVic.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR))
                : charset.multicolorHint;
            const QIcon thumb = RenderCharsetThumb(ram_64k, charset.address, is_multicolor, preview_state, _activeVic);
            item->setIcon(thumb);
            if (static_cast<size_t>(charset_index) < _charsetRowWidgets.size()
                && _charsetRowWidgets[static_cast<size_t>(charset_index)].thumbLabel != nullptr) {
                _charsetRowWidgets[static_cast<size_t>(charset_index)].thumbLabel->setPixmap(
                    thumb.pixmap(kCharsetThumbPx, kCharsetThumbPx));
            }
        }
    }
}

void ViceInspectorPanel::refreshTilesetThumbnails(const uint8_t* ram_64k, const State* preview_state)
{
    ++_stageThumbnailRefreshCounts[static_cast<size_t>(ViceViewportToolbar::StageKind::kTileset)];
    const uint8_t tileset_character_mode = (preview_state != nullptr)
        ? static_cast<uint8_t>(preview_state->characterMode())
        : _activeVic.characterMode;
    const int tileset_count = std::min(_tilesetListWidget->count(), static_cast<int>(_tilesets.size()));
    for (int tileset_index = 0; tileset_index < tileset_count; ++tileset_index) {
        if (QListWidgetItem* const item = _tilesetListWidget->item(tileset_index)) {
            item->setIcon(RenderTilesetThumb(
                ram_64k,
                _tilesets[static_cast<size_t>(tileset_index)],
                preview_state,
                _activeVic,
                tileset_character_mode));
        }
    }
}

void ViceInspectorPanel::refreshMapThumbnails(
    const uint8_t* ram_64k,
    const State* preview_state,
    vchar64::vice::ViceMapLayout map_layout,
    bool map_16bit_le)
{
    if (preview_state == nullptr || preview_state->isBitmapMode() || _mapDiscoveries.empty()) {
        return;
    }
    _lastMapThumbLayout = map_layout;
    _lastMapThumb16BitLE = map_16bit_le;
    _hasRenderedMapThumbs = true;
    ++_stageThumbnailRefreshCounts[static_cast<size_t>(ViceViewportToolbar::StageKind::kMap)];
    const vchar64::ViceTileMicroAtlas atlas = vchar64::BuildViceTileMicroAtlas(*preview_state);
    const int map_count = std::min(_mapCandidateListWidget->count(), static_cast<int>(_mapDiscoveries.size()));
    for (int map_index = 0; map_index < map_count; ++map_index) {
        if (QListWidgetItem* const item = _mapCandidateListWidget->item(map_index)) {
            const vchar64::vice::MapDiscovery& discovery = _mapDiscoveries[static_cast<size_t>(map_index)];
            const vchar64::vice::ViceMapLayout effective_layout = discovery.layoutInferred ? discovery.suggestedLayout : map_layout;
            // Honor a live match's verified cell width so an 8-bit hit renders
            // cleanly even when the UI 16-bit checkbox is enabled.
            const bool effective_16bit = discovery.matchedLiveScreen ? discovery.is16BitLE : map_16bit_le;
            const QImage thumb = vchar64::RenderViceMapCandidateThumbnail(
                atlas,
                ram_64k,
                discovery.address,
                discovery.width,
                discovery.height,
                effective_layout,
                effective_16bit,
                kMapThumbW,
                kMapThumbH);
            if (!thumb.isNull()) {
                item->setIcon(QIcon(QPixmap::fromImage(thumb)));
            }
        }
    }
}

void ViceInspectorPanel::refreshBitmapThumbnails(const uint8_t* ram_64k, const uint8_t* color_ram)
{
    ++_stageThumbnailRefreshCounts[static_cast<size_t>(ViceViewportToolbar::StageKind::kBitmap)];
    const int bitmap_count = std::min(_bitmapListWidget->count(), static_cast<int>(_bitmaps.size()));
    for (int bitmap_index = 0; bitmap_index < bitmap_count; ++bitmap_index) {
        if (QListWidgetItem* const item = _bitmapListWidget->item(bitmap_index)) {
            item->setIcon(RenderBitmapThumb(ram_64k, color_ram, _bitmaps[static_cast<size_t>(bitmap_index)], _activeVic));
        }
    }
}

void ViceInspectorPanel::updateDuplicateHalfCropChip()
{
    if (_duplicateHalfCropBtn == nullptr) {
        return;
    }
    if (_cropCandidateIndex < 0 || static_cast<size_t>(_cropCandidateIndex) >= _mapDiscoveries.size()) {
        _duplicateHalfCropBtn->setVisible(false);
        return;
    }
    const vchar64::vice::MapDiscovery& map_discovery = _mapDiscoveries[static_cast<size_t>(_cropCandidateIndex)];
    if (!map_discovery.isDuplicateHalf || !map_discovery.suggestedUniqueCrop.has_value()) {
        _duplicateHalfCropBtn->setVisible(false);
        return;
    }
    const QRect crop = *map_discovery.suggestedUniqueCrop;
    _duplicateHalfCropBtn->setText(
        tr("Crop Unique %1x%2 (%3 @ %4)")
            .arg(crop.width())
            .arg(crop.height())
            .arg(QString::number(static_cast<int>(map_discovery.nonDominantMatch * 100.0 + 0.5)) + QLatin1Char('%'), FormatHex4(map_discovery.address)));
    _duplicateHalfCropBtn->setVisible(true);
}

void ViceInspectorPanel::updateFormulaicControlsUi(uint8_t character_mode)
{
    if (_formulaicPatternCombo == nullptr || _tileInterleavedLabel == nullptr || _formulaicSummaryLabel == nullptr) {
        return;
    }
    const FormulaicPatternIndex pattern_index = FormulaicPatternFromComboIndex(
        _formulaicPatternCombo->currentIndex());
    const int tile_width = std::max(1, _tileWidthSpin->value());
    const int tile_height = std::max(1, _tileHeightSpin->value());
    const State::TileLayoutMode layout_mode = FormulaicLayoutModeForPattern(pattern_index);
    const int stride = (pattern_index == FormulaicPatternIndex::kLinear)
        ? 1
        : _tileInterleavedSpin->value();
    const int char_budget = vchar64::vice::FormulaicCharBudget(character_mode);
    const State::TileProperties tile_properties { QSize(tile_width, tile_height), stride, layout_mode, 0 };
    const int max_tiles = State::formulaMaxTiles(tile_properties, char_budget);

    if (pattern_index == FormulaicPatternIndex::kSheet) {
        _tileInterleavedLabel->setText(tr("Cols:"));
        _formulaicSummaryLabel->setText(
            tr("%1 tiles · %2-col sheet (+0, +1, +%2, ...)")
                .arg(max_tiles)
                .arg(stride));
    } else if (pattern_index == FormulaicPatternIndex::kInterleaved) {
        _tileInterleavedLabel->setText(tr("Stride:"));
        _formulaicSummaryLabel->setText(
            tr("%1 tiles · interleaved +%2 per cell")
                .arg(max_tiles)
                .arg(stride));
    } else {
        _tileInterleavedLabel->setText(tr("Stride:"));
        const int area = tile_width * tile_height;
        _formulaicSummaryLabel->setText(
            tr("%1 tiles · linear (%2t..%2t+%3)")
                .arg(max_tiles)
                .arg(area)
                .arg(std::max(0, area - 1)));
    }
}
