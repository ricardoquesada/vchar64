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

#include "importvicedialog.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <QAction>
#include <QButtonGroup>
#include <QByteArray>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLatin1Char>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QRect>
#include <QScreen>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QSplitter>
#include <QStackedWidget>
#include <QString>
#include <QStringList>
#include <QTabBar>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <QtGlobal>

#include "core/result.h"
#include "preferences.h"
#include "selectcolordialog.h"
#include "state.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/viceripsession.h"
#include "vice/vicesnapshot.h"
#include "vice_ui/viceinspectorpanel.h"
#include "vice_ui/vicememorymapbar.h"
#include "vice_ui/vicerecipeio.h"
#include "vice_ui/viceuicommon.h"
#include "vice_ui/viceviewportcanvas.h"
#include "vice_ui/viceviewporttoolbar.h"

namespace {

using ::vchar64::vice::ui::AlignAddressDown;
using ::vchar64::vice::ui::FormatHex2;
using ::vchar64::vice::ui::FormatHex4;

constexpr int kDefaultWorkbenchWidthPx = 1280;
constexpr int kDefaultWorkbenchHeightPx = 840;
constexpr int kInspectorDefaultWidthPx = 344;
constexpr int kDragCoalesceIntervalMs = 16;

constexpr int kMaxCharsetOffset = 0xF800;
constexpr int kMaxBitmapOffset = 0xE000;
constexpr int kMaxScreenRamOffset = 0xFC00;
constexpr int kMaxUiMapDim = 1024;

// Returns a localized concise display name for a decoded State::CharacterMode.
[[nodiscard]] QString VideoModeShortLabel(uint8_t mode)
{
    switch (static_cast<State::CharacterMode>(mode)) {
    case State::CHARACTER_MODE_MULTICOLOR:
        return ImportVICEDialog::tr("Text Multicolor");
    case State::CHARACTER_MODE_EXTENDED_COLOR:
        return ImportVICEDialog::tr("Extended Color");
    case State::CHARACTER_MODE_BITMAP_HIRES:
        return ImportVICEDialog::tr("Bitmap Hi-Res");
    case State::CHARACTER_MODE_BITMAP_MULTICOLOR:
        return ImportVICEDialog::tr("Bitmap Multicolor");
    case State::CHARACTER_MODE_HIRES:
    default:
        return ImportVICEDialog::tr("Text Hi-Res");
    }
}

// Computes effective Live Screen RAM map dimensions for non-custom maps.
[[nodiscard]] QSize LiveScreenMapDimensions(const vchar64::vice::ViceRipConfig& config) noexcept
{
    if (config.pictureRipMode || config.tilesetMode == vchar64::vice::ViceTilesetMode::kStandard1x1) {
        return QSize(40, 25);
    }
    const int tile_width = std::max(1, config.tileSize.width());
    const int tile_height = std::max(1, config.tileSize.height());
    return QSize(std::max(1, 40 / tile_width), std::max(1, 25 / tile_height));
}

// Normalizes Bitmap character modes back to Text modes when leaving Bitmap mode,
// and restores Live Screen RAM dimensions whenever Live Screen mode is active.
void ExitBitmapModeToText(vchar64::vice::ViceRipConfig& config) noexcept
{
    if (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR)) {
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
    } else if (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES)) {
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
    }
    config.pictureRipMode = false;
    if (config.mapRamAddress < 0) {
        config.mapSize = LiveScreenMapDimensions(config);
    }
}

// Builds default Workbench config matching snapshot hardware state on `ram_bank`.
[[nodiscard]] vchar64::vice::ViceRipConfig BuildWorkbenchDefaultConfig(
    const vchar64::vice::ViceSnapshot& snapshot,
    int ram_bank) noexcept
{
    vchar64::vice::ViceRipConfig config = vchar64::vice::ViceRipSession::makeDefaultConfig(snapshot);
    const int max_bank = std::max(0, snapshot.ramBankCount() - 1);
    config.ramBank = std::clamp(ram_bank, 0, max_bank);
    config.tileTableAddress = 0x3000U;
    config.tileSize = QSize(2, 2);
    config.tileCount = 64;
    return config;
}

// Clears screen-extracted override buffers whenever the user edits RAM tile or
// map parameters manually.
void ClearExtractedTileOverrides(vchar64::vice::ViceRipConfig& config) noexcept
{
    config.customTileTableOverride.clear();
    config.customMapCellsOverride.clear();
    config.customMapColorsOverride.clear();
}

// Resolves a clicked 256-byte page address to the highest-ranked MapDiscovery
// covering it by exact [start, end) containment first, falling back to page overlap.
[[nodiscard]] const vchar64::vice::MapDiscovery* FindMatchingMapDiscovery(
    const std::vector<vchar64::vice::MapDiscovery>& discoveries,
    uint16_t address) noexcept
{
    const uint32_t target = static_cast<uint32_t>(address);
    const uint32_t page_start = target & 0xFF00U;
    const uint32_t page_end = std::min<uint32_t>(65536U, page_start + 256U);
    const vchar64::vice::MapDiscovery* page_match = nullptr;

    for (const vchar64::vice::MapDiscovery& discovery : discoveries) {
        const uint32_t start = static_cast<uint32_t>(discovery.address);
        const int raw_len = (discovery.byteLength > 0) ? discovery.byteLength : (discovery.width * discovery.height);
        const uint32_t end = std::min<uint32_t>(65536U, start + static_cast<uint32_t>(std::max(1, raw_len)));
        if (target >= start && target < end) {
            return &discovery;
        }
        if (page_match == nullptr && start < page_end && end > page_start) {
            page_match = &discovery;
        }
    }
    return page_match;
}

// Resolves a clicked 256-byte page address to a matching RAM TilesetDiscovery.
[[nodiscard]] const vchar64::vice::TilesetDiscovery* FindMatchingTilesetDiscovery(
    const std::vector<vchar64::vice::TilesetDiscovery>& discoveries,
    uint16_t address) noexcept
{
    const uint32_t target = static_cast<uint32_t>(address);
    for (const vchar64::vice::TilesetDiscovery& discovery : discoveries) {
        if (discovery.sourceKind != vchar64::vice::TilesetSourceKind::kRamTileTable
            && discovery.sourceKind != vchar64::vice::TilesetSourceKind::kSeuckBlocks) {
            continue;
        }
        const uint32_t start = static_cast<uint32_t>(discovery.address);
        const uint32_t byte_length = static_cast<uint32_t>(
            std::max(1, discovery.tileCount)
            * std::max(1, discovery.tileSize.width())
            * std::max(1, discovery.tileSize.height()));
        const uint32_t end = std::min<uint32_t>(65536U, start + byte_length);
        if (target >= start && target < end) {
            return &discovery;
        }
    }
    return nullptr;
}

// Formats a hover coordinate/tile/RAM readout for a screen or map cell, or
// returns an empty string when `cell` lies outside `preview_state`'s map bounds.
[[nodiscard]] QString FormatMapCellHoverText(
    const State& preview_state,
    const vchar64::vice::ViceRipConfig& config,
    const QPoint& cell,
    bool force_screen_ram,
    bool force_map_label)
{
    const QSize map_size = preview_state.getMapSize();
    if (cell.x() < 0 || cell.y() < 0
        || cell.x() >= map_size.width() || cell.y() >= map_size.height()) {
        return QString();
    }
    const size_t offset = static_cast<size_t>(cell.y()) * static_cast<size_t>(map_size.width())
        + static_cast<size_t>(cell.x());
    if (offset >= preview_state.map().size()) {
        return QString();
    }

    const unsigned int tile = preview_state.map()[offset];
    const bool is_custom = !force_screen_ram && !config.pictureRipMode && (config.mapRamAddress >= 0);
    const unsigned int base = is_custom
        ? static_cast<unsigned int>(config.mapRamAddress)
        : static_cast<unsigned int>(config.screenRamAddress);
    const unsigned int stride = (is_custom && config.map16BitLE) ? 2U : 1U;
    size_t source_index = 0U;
    if (is_custom) {
        source_index = vchar64::vice::MapSourceCellIndex(
            cell.x(),
            cell.y(),
            map_size.width(),
            map_size.height(),
            config.mapLayout);
    } else if (!config.pictureRipMode && config.tilesetMode == vchar64::vice::ViceTilesetMode::kFormulaic) {
        const QSize tile_size = preview_state.getTileProperties().size;
        const int tile_width = std::max(1, tile_size.width());
        const int tile_height = std::max(1, tile_size.height());
        source_index = static_cast<size_t>(cell.y() * tile_height) * 40U
            + static_cast<size_t>(cell.x() * tile_width);
    } else {
        source_index = vchar64::vice::MapSourceCellIndex(
            cell.x(),
            cell.y(),
            map_size.width(),
            map_size.height(),
            vchar64::vice::ViceMapLayout::kRowMajor);
    }
    const unsigned int ram_address = (base + static_cast<unsigned int>(source_index) * stride) & 0xFFFFU;
    const QString tile_hex = (!force_screen_ram && tile > 0xFFU) ? FormatHex4(tile) : FormatHex2(tile);
    if (force_map_label || is_custom) {
        return ImportVICEDialog::tr("Map (%1,%2) -> Tile #%3 @ %4")
            .arg(cell.x())
            .arg(cell.y())
            .arg(tile_hex, FormatHex4(ram_address));
    }
    return ImportVICEDialog::tr("Screen (%1,%2) -> #%3 @ %4")
        .arg(cell.x())
        .arg(cell.y())
        .arg(tile_hex, FormatHex4(ram_address));
}

// Builds a compact colored swatch chip + label pair for the RAM Map legend.
[[nodiscard]] QWidget* MakeLegendChip(
    const QColor& swatch_color,
    const QString& label_text,
    QWidget* parent_widget)
{
    auto* const chip = new QWidget(parent_widget);
    auto* const chip_layout = new QHBoxLayout(chip);
    chip_layout->setContentsMargins(0, 0, 0, 0);
    chip_layout->setSpacing(4);

    auto* const swatch = new QLabel(chip);
    swatch->setFixedSize(9, 9);
    swatch->setStyleSheet(
        QStringLiteral("background-color: %1; border: 1px solid rgba(255, 255, 255, 70); border-radius: 2px;")
            .arg(swatch_color.name()));

    auto* const text_label = new QLabel(label_text, chip);
    QFont label_font = text_label->font();
    label_font.setPointSize(std::max(8, label_font.pointSize() - 1));
    text_label->setFont(label_font);

    chip_layout->addWidget(swatch);
    chip_layout->addWidget(text_label);
    return chip;
}

// Formats the viewport status readout for a hovered or inspected tile index,
// including its interleaved or planar plane-0 RAM address when using a RAM table.
[[nodiscard]] QString FormatTilesetTileHoverText(
    const vchar64::vice::ViceRipConfig& config,
    int tile_index)
{
    const QString tile_hex = tile_index > 0xFF
        ? FormatHex4(static_cast<unsigned int>(tile_index))
        : FormatHex2(static_cast<unsigned int>(tile_index));
    if (config.tilesetMode == vchar64::vice::ViceTilesetMode::kFormulaic && !config.pictureRipMode) {
        const State::TileProperties tile_properties = vchar64::vice::BuildFormulaicTileProperties(config);
        const int char_budget = vchar64::vice::FormulaicCharBudget(config.characterMode);
        const int first_char = State::formulaTileCharIndex(tile_properties, tile_index, 0, 0, char_budget);
        const int last_char = State::formulaTileCharIndex(
            tile_properties,
            tile_index,
            std::max(0, tile_properties.size.width() - 1),
            std::max(0, tile_properties.size.height() - 1),
            char_budget);
        if (first_char >= 0 && last_char >= 0) {
            if (tile_properties.layoutMode == State::TILE_LAYOUT_FORMULA_SHEET) {
                return ImportVICEDialog::tr("Tile #%1 · chars %2..%3 (%4-col sheet)")
                    .arg(tile_hex, FormatHex2(static_cast<unsigned int>(first_char)), FormatHex2(static_cast<unsigned int>(last_char)))
                    .arg(tile_properties.interleaved);
            }
            if (tile_properties.interleaved > 1) {
                return ImportVICEDialog::tr("Tile #%1 · char %2 +%3")
                    .arg(tile_hex, FormatHex2(static_cast<unsigned int>(first_char)))
                    .arg(tile_properties.interleaved);
            }
            return ImportVICEDialog::tr("Tile #%1 · chars %2..%3 (linear)")
                .arg(tile_hex, FormatHex2(static_cast<unsigned int>(first_char)), FormatHex2(static_cast<unsigned int>(last_char)));
        }
    }
    if (config.tilesetMode == vchar64::vice::ViceTilesetMode::kTileTable && !config.pictureRipMode && config.customTileTableOverride.empty()) {
        const bool is_planar = (config.tileLayout == vchar64::vice::ViceTileLayout::kPlanarRowMajor);
        if (is_planar) {
            const unsigned int ram_address = (static_cast<unsigned int>(config.tileTableAddress) + static_cast<unsigned int>(tile_index)) & 0xFFFFU;
            return ImportVICEDialog::tr("Tile #%1 @ %2 (plane 0)").arg(tile_hex, FormatHex4(ram_address));
        }
        const unsigned int bytes_per_tile = static_cast<unsigned int>(std::max(1, config.tileSize.width()) * std::max(1, config.tileSize.height()));
        const unsigned int ram_address = (static_cast<unsigned int>(config.tileTableAddress) + static_cast<unsigned int>(tile_index) * bytes_per_tile) & 0xFFFFU;
        return ImportVICEDialog::tr("Tile #%1 @ %2").arg(tile_hex, FormatHex4(ram_address));
    }
    return ImportVICEDialog::tr("Tile #%1").arg(tile_hex);
}

// Removes a saved VICE rip preset by name from user preferences.
void DeleteNamedPreset(const QString& preset_name)
{
    if (preset_name.isEmpty()) {
        return;
    }
    Preferences::getInstance().deleteViceRipPreset(preset_name);
}

} // namespace

ImportVICEDialog::ImportVICEDialog(
    QWidget* parent,
    const State* active_state,
    const QString& active_document_title,
    const QString& preselected_path)
    : QDialog(parent)
    , _activeState(active_state)
    , _activeDocumentTitle(active_document_title)
{
    _dragCoalesceTimer.setSingleShot(true);
    _dragCoalesceTimer.setInterval(kDragCoalesceIntervalMs);

    setWindowTitle(tr("Import VICE Snapshot (.vsf)"));

    buildUi();
    connectSignals();
    syncAllUiFromSession(0U);
    applyInitialGeometry();

    if (!preselected_path.isEmpty()) {
        setFilepath(preselected_path);
    }
}

ImportVICEDialog::~ImportVICEDialog()
{
    _dragCoalesceTimer.stop();
    cancelAllAnalysis();
    _scanCoordinator.waitForDone();
    // Detach all preview canvases before member `_session` destruction frees
    // the preview State so child widgets never observe a dangling pointer.
    clearAllCanvases();

    for (QObject* const child : findChildren<QObject*>()) {
        child->disconnect(this);
    }
}

const QString& ImportVICEDialog::getFilepath() const noexcept
{
    return _filepath;
}

void ImportVICEDialog::setFilepath(const QString& filepath)
{
    if (filepath.isEmpty() || (filepath == _filepath && _validVICEFile)) {
        return;
    }

    _filepath = filepath;
    if (_filepathEdit != nullptr) {
        const QSignalBlocker blocker(_filepathEdit);
        _filepathEdit->setText(filepath);
    }

    _validVICEFile = loadSnapshotFile(filepath);
    updateFooterSummaryAndButtons();
}

const State* ImportVICEDialog::previewState()
{
    if (_dragCoalesceTimer.isActive() || _session.hasPendingDirtyStages() || _pendingUiRefresh) {
        flushPendingSync();
    }
    return _session.previewState();
}

ViceImportTarget ImportVICEDialog::selectedTarget() const noexcept
{
    if (_targetCurrentProjectRadio != nullptr
        && _targetCurrentProjectRadio->isEnabled()
        && _targetCurrentProjectRadio->isChecked()) {
        return ViceImportTarget::kCurrentProject;
    }
    return ViceImportTarget::kNewProject;
}

std::unique_ptr<State> ImportVICEDialog::takeImportedState() noexcept
{
    return std::move(_finalizedImportedState);
}

vchar64::ViceMergePayload ImportVICEDialog::takeMergePayload() noexcept
{
    vchar64::ViceMergePayload out = std::move(_finalizedMergePayload);
    _finalizedMergePayload = vchar64::ViceMergePayload { };
    return out;
}

vchar64::ViceMergeSelection ImportVICEDialog::mergeSelection() const noexcept
{
    return _finalizedMergeSelection;
}

bool ImportVICEDialog::exportRecipeToFile(const QString& filepath) const
{
    return vchar64::vice::ui::WriteViceRipRecipeFile(filepath, captureCurrentRecipe());
}

bool ImportVICEDialog::importRecipeFromFile(const QString& filepath, QString* error_message)
{
    const std::optional<vchar64::vice::ViceRipRecipe> parsed = vchar64::vice::ui::ReadViceRipRecipeFile(
        filepath,
        error_message);
    if (!parsed.has_value()) {
        return false;
    }
    const bool record_undo = false;
    applyRecipe(*parsed, record_undo);
    return true;
}

void ImportVICEDialog::accept()
{
    flushPendingSync();
    if (!_validVICEFile || _session.previewState() == nullptr
        || (_importBtn != nullptr && !_importBtn->isEnabled())) {
        return;
    }

    const vchar64::Result<void> result = finalizeAcceptedResult();
    if (!result.isOk()) {
        QMessageBox::warning(this, tr("Import Error"), result.error().detail);
        return;
    }

    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot = _session.snapshot();
    if (!_filepath.isEmpty() && (!snapshot || !snapshot->isLiveCapture())) {
        const QFileInfo file_info(_filepath);
        Preferences::getInstance().setLastDirectory(
            Preferences::FileDialogKind::Snapshot,
            file_info.absolutePath());
    }

    QDialog::accept();
}

void ImportVICEDialog::done(int result_code)
{
    Preferences::getInstance().setViceDialogGeometry(saveGeometry());
    QDialog::done(result_code);
}

void ImportVICEDialog::buildUi()
{
    auto* const root_layout = new QVBoxLayout(this);
    root_layout->setContentsMargins(10, 8, 10, 8);
    root_layout->setSpacing(6);

    // 1. Single-Row Top Header Bar (native platform controls, no button stylesheets
    // so QMacStyle renders native Aqua push buttons, segmented QTabBar, and menu button).
    auto* const header_row = new QHBoxLayout();
    header_row->setSpacing(6);

    _browseBtn = new QPushButton(tr("Open .vsf..."), this);
    _browseBtn->setObjectName(QStringLiteral("browseButton"));
    _browseBtn->setAutoDefault(false);
    header_row->addWidget(_browseBtn);

    _filepathEdit = new QLineEdit(this);
    _filepathEdit->setObjectName(QStringLiteral("filepathEdit"));
    _filepathEdit->setPlaceholderText(tr("Select a VICE emulator snapshot (.vsf)..."));
    _filepathEdit->setMinimumWidth(140);
    _filepathEdit->setMaximumWidth(280);
    header_row->addWidget(_filepathEdit);

    _hardwarePillLabel = new QLabel(tr("No snapshot"), this);
    _hardwarePillLabel->setObjectName(QStringLiteral("hardwarePillLabel"));
    _hardwarePillLabel->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); font-size: 11px; }"));
    _hardwarePillLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    header_row->addWidget(_hardwarePillLabel, 1);

    _ramBankCombo = new QComboBox(this);
    _ramBankCombo->setObjectName(QStringLiteral("ramBankCombo"));
    _ramBankCombo->setVisible(false);
    header_row->addWidget(_ramBankCombo);

    // Native segmented stage switcher (renders as NSSegmentedControl on macOS).
    _stageTabBar = new QTabBar(this);
    _stageTabBar->setObjectName(QStringLiteral("stageTabBar"));
    _stageTabBar->setExpanding(false);
    _stageTabBar->setDrawBase(false);
    _stageTabBar->setUsesScrollButtons(false);
    _stageTabBar->addTab(tr("Charset"));
    _stageTabBar->addTab(tr("Tileset"));
    _stageTabBar->addTab(tr("Map"));
    _stageTabBar->addTab(tr("Bitmap"));
    _stageTabBar->setCurrentIndex(static_cast<int>(ViceViewportToolbar::StageKind::kCharset));
    header_row->addWidget(_stageTabBar);
    header_row->addSpacing(8);

    _toggleMemoryMapBtn = new QPushButton(tr("RAM Map"), this);
    _toggleMemoryMapBtn->setObjectName(QStringLiteral("toggleMemoryMapButton"));
    _toggleMemoryMapBtn->setAutoDefault(false);
    _toggleMemoryMapBtn->setCheckable(true);
    _toggleMemoryMapBtn->setChecked(false);
    _toggleMemoryMapBtn->setToolTip(tr("Show or hide the interactive 64 KiB visual memory map"));
    header_row->addWidget(_toggleMemoryMapBtn);

    _recipesMenuBtn = new QPushButton(tr("Recipes"), this);
    _recipesMenuBtn->setObjectName(QStringLiteral("recipesMenuButton"));
    _recipesMenuBtn->setAutoDefault(false);
    _recipesMenuBtn->setToolTip(tr("Presets, .vchar64vice.json recipes, and Reset to Live VIC-II"));
    _recipesMenu = new QMenu(_recipesMenuBtn);
    _recipesMenu->setObjectName(QStringLiteral("recipesMenu"));
    _recipesMenuBtn->setMenu(_recipesMenu);
    header_row->addWidget(_recipesMenuBtn);

    root_layout->addLayout(header_row);

    _labelError = new QLabel(this);
    _labelError->setObjectName(QStringLiteral("errorLabel"));
    _labelError->setStyleSheet(QStringLiteral("QLabel { color: #ff5555; font-weight: bold; }"));
    _labelError->setWordWrap(true);
    _labelError->setVisible(false);
    root_layout->addWidget(_labelError);

    // 2. Collapsible 64 KiB Visual Memory Map Strip (hidden by default).
    _memoryMapPanel = new QFrame(this);
    _memoryMapPanel->setObjectName(QStringLiteral("memoryMapPanel"));
    static_cast<QFrame*>(_memoryMapPanel)->setFrameShape(QFrame::StyledPanel);
    auto* const memory_map_layout = new QVBoxLayout(_memoryMapPanel);
    memory_map_layout->setContentsMargins(6, 4, 6, 4);
    memory_map_layout->setSpacing(3);

    _memoryMapBar = new ViceMemoryMapBar(_memoryMapPanel);
    _memoryMapBar->setObjectName(QStringLiteral("viceMemoryMapBar"));
    memory_map_layout->addWidget(_memoryMapBar);

    auto* const legend_row = new QHBoxLayout();
    legend_row->setContentsMargins(6, 0, 6, 0);
    legend_row->setSpacing(10);
    using vchar64::vice::MemoryRegionKind;
    legend_row->addWidget(MakeLegendChip(ViceMemoryMapBar::regionKindColor(MemoryRegionKind::kCharset), tr("Charset"), _memoryMapPanel));
    legend_row->addWidget(MakeLegendChip(ViceMemoryMapBar::regionKindColor(MemoryRegionKind::kScreenRam), tr("Screen RAM"), _memoryMapPanel));
    legend_row->addWidget(MakeLegendChip(ViceMemoryMapBar::regionKindColor(MemoryRegionKind::kTileTable), tr("Tile Table"), _memoryMapPanel));
    legend_row->addWidget(MakeLegendChip(ViceMemoryMapBar::regionKindColor(MemoryRegionKind::kMapData), tr("Map Data"), _memoryMapPanel));
    legend_row->addWidget(MakeLegendChip(ViceMemoryMapBar::regionKindColor(MemoryRegionKind::kBitmap), tr("Bitmap"), _memoryMapPanel));
    legend_row->addWidget(MakeLegendChip(ViceMemoryMapBar::regionKindColor(MemoryRegionKind::kSpriteData), tr("Sprites"), _memoryMapPanel));
    legend_row->addWidget(MakeLegendChip(ViceMemoryMapBar::regionKindColor(MemoryRegionKind::kCode6502), tr("6502 Code"), _memoryMapPanel));
    legend_row->addStretch(1);
    memory_map_layout->addLayout(legend_row);
    _memoryMapPanel->setVisible(false);
    root_layout->addWidget(_memoryMapPanel);

    // 3. 2-Pane Workbench Splitter (Left/Center Stage + Right Context Inspector).
    _workbenchSplitter = new QSplitter(Qt::Horizontal, this);
    _workbenchSplitter->setObjectName(QStringLiteral("workbenchSplitter"));
    _workbenchSplitter->setChildrenCollapsible(false);

    _workbenchSplitter->addWidget(buildStageArea());

    _inspectorPanel = new ViceInspectorPanel(_workbenchSplitter);
    _inspectorPanel->setObjectName(QStringLiteral("viceInspectorPanel"));
    _workbenchSplitter->addWidget(_inspectorPanel);

    _workbenchSplitter->setStretchFactor(0, 1);
    _workbenchSplitter->setStretchFactor(1, 0);
    _workbenchSplitter->setSizes({ kDefaultWorkbenchWidthPx - kInspectorDefaultWidthPx, kInspectorDefaultWidthPx });
    root_layout->addWidget(_workbenchSplitter, 1);

    // 4. Slim Destination & Asset Checklist Footer.
    root_layout->addWidget(buildDestinationFooter());
}

QWidget* ImportVICEDialog::buildStageArea()
{
    auto* const container = new QWidget(this);
    auto* const vbox = new QVBoxLayout(container);
    vbox->setContentsMargins(0, 0, 0, 0);
    vbox->setSpacing(4);

    _viewportToolbar = new ViceViewportToolbar(container);
    _viewportToolbar->setObjectName(QStringLiteral("viceViewportToolbar"));
    vbox->addWidget(_viewportToolbar);

    _stageCanvasStack = new QStackedWidget(container);
    _stageCanvasStack->setObjectName(QStringLiteral("stageCanvasStack"));

    // Page 0: Charset (16x16) | Live Screen/Map split.
    auto* const charset_splitter = new QSplitter(Qt::Horizontal, _stageCanvasStack);
    charset_splitter->setChildrenCollapsible(false);
    _charsetCanvas = new ViceViewportCanvas(charset_splitter);
    _charsetCanvas->setObjectName(QStringLiteral("charsetPreview"));
    _charsetCanvas->setViewMode(ViceViewportCanvas::ViewMode::Charset16x16);
    _charsetCanvas->setAddressScrubEnabled(true);
    _charsetCanvas->setMinimumSize(140, 140);

    _screenCanvas = new ViceViewportCanvas(charset_splitter);
    _screenCanvas->setObjectName(QStringLiteral("screenPreview"));
    _screenCanvas->setViewMode(ViceViewportCanvas::ViewMode::ScreenMap);
    _screenCanvas->setAddressScrubEnabled(true);
    _screenCanvas->setMinimumSize(180, 140);

    charset_splitter->addWidget(_charsetCanvas);
    charset_splitter->addWidget(_screenCanvas);
    charset_splitter->setStretchFactor(0, 2);
    charset_splitter->setStretchFactor(1, 3);
    _stageCanvasStack->addWidget(charset_splitter);

    // Page 1: Tileset | optional Split Map preview.
    auto* const tileset_splitter = new QSplitter(Qt::Horizontal, _stageCanvasStack);
    tileset_splitter->setChildrenCollapsible(false);
    _tilesetCanvas = new ViceViewportCanvas(tileset_splitter);
    _tilesetCanvas->setObjectName(QStringLiteral("tilesetPreview"));
    _tilesetCanvas->setViewMode(ViceViewportCanvas::ViewMode::ScreenMap);
    _tilesetCanvas->setAddressScrubEnabled(true);
    _tilesetCanvas->setMinimumSize(180, 140);

    _tilesetSplitMapCanvas = new ViceViewportCanvas(tileset_splitter);
    _tilesetSplitMapCanvas->setObjectName(QStringLiteral("tilesetSplitMapPreview"));
    _tilesetSplitMapCanvas->setViewMode(ViceViewportCanvas::ViewMode::WorldMap);
    _tilesetSplitMapCanvas->setMinimumSize(160, 140);
    _tilesetSplitMapCanvas->setVisible(false);

    tileset_splitter->addWidget(_tilesetCanvas);
    tileset_splitter->addWidget(_tilesetSplitMapCanvas);
    tileset_splitter->setStretchFactor(0, 1);
    tileset_splitter->setStretchFactor(1, 1);
    _stageCanvasStack->addWidget(tileset_splitter);

    // Page 2: World Map + optional duplicate-half crop banner.
    auto* const map_page = new QWidget(_stageCanvasStack);
    auto* const map_vbox = new QVBoxLayout(map_page);
    map_vbox->setContentsMargins(0, 0, 0, 0);
    map_vbox->setSpacing(4);

    _duplicateHalfBanner = new QFrame(map_page);
    _duplicateHalfBanner->setObjectName(QStringLiteral("duplicateHalfBannerWidget"));
    _duplicateHalfBanner->setFrameShape(QFrame::StyledPanel);
    auto* const banner_row = new QHBoxLayout(_duplicateHalfBanner);
    banner_row->setContentsMargins(8, 4, 8, 4);
    banner_row->setSpacing(8);
    _duplicateHalfBannerLabel = new QLabel(_duplicateHalfBanner);
    _duplicateHalfBannerLabel->setObjectName(QStringLiteral("duplicateHalfBannerLabel"));
    _duplicateHalfBannerLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _applyDuplicateHalfCropBtn = new QPushButton(_duplicateHalfBanner);
    _applyDuplicateHalfCropBtn->setObjectName(QStringLiteral("applyDuplicateHalfCropButton"));
    _applyDuplicateHalfCropBtn->setAutoDefault(false);
    _applyDuplicateHalfCropBtn->setAttribute(Qt::WA_MacSmallSize);
    banner_row->addWidget(_duplicateHalfBannerLabel, 1);
    banner_row->addWidget(_applyDuplicateHalfCropBtn);
    _duplicateHalfBanner->setVisible(false);
    map_vbox->addWidget(_duplicateHalfBanner);

    _mapCanvas = new ViceViewportCanvas(map_page);
    _mapCanvas->setObjectName(QStringLiteral("mapPreview"));
    _mapCanvas->setViewMode(ViceViewportCanvas::ViewMode::WorldMap);
    _mapCanvas->setAddressScrubEnabled(true);
    _mapCanvas->setMinimumSize(200, 160);
    map_vbox->addWidget(_mapCanvas, 1);
    _stageCanvasStack->addWidget(map_page);

    // Page 3: Full-bleed 40x25 Bitmap.
    _bitmapCanvas = new ViceViewportCanvas(_stageCanvasStack);
    _bitmapCanvas->setObjectName(QStringLiteral("bitmapPreview"));
    _bitmapCanvas->setViewMode(ViceViewportCanvas::ViewMode::Bitmap40x25);
    _bitmapCanvas->setAddressScrubEnabled(true);
    _bitmapCanvas->setMinimumSize(200, 160);
    _stageCanvasStack->addWidget(_bitmapCanvas);

    vbox->addWidget(_stageCanvasStack, 1);
    return container;
}

QWidget* ImportVICEDialog::buildDestinationFooter()
{
    auto* const footer_box = new QFrame(this);
    footer_box->setObjectName(QStringLiteral("destinationFooterBox"));
    footer_box->setFrameShape(QFrame::StyledPanel);
    auto* const footer_layout = new QVBoxLayout(footer_box);
    footer_layout->setContentsMargins(10, 6, 10, 6);
    footer_layout->setSpacing(5);

    // Row 1: Destination (if active doc) + compact Include checklist.
    auto* const options_row = new QHBoxLayout();
    options_row->setSpacing(10);

    _targetRowWidget = new QWidget(footer_box);
    auto* const target_row = new QHBoxLayout(_targetRowWidget);
    target_row->setContentsMargins(0, 0, 0, 0);
    target_row->setSpacing(8);
    auto* const target_group = new QButtonGroup(_targetRowWidget);
    _targetNewProjectRadio = new QRadioButton(tr("New Project"), _targetRowWidget);
    _targetNewProjectRadio->setObjectName(QStringLiteral("targetNewProjectRadio"));
    const QString active_label = (_activeState != nullptr)
        ? tr("Merge into \"%1\"").arg(_activeDocumentTitle.isEmpty() ? tr("(untitled)") : _activeDocumentTitle)
        : tr("Merge into Current Project");
    _targetCurrentProjectRadio = new QRadioButton(active_label, _targetRowWidget);
    _targetCurrentProjectRadio->setObjectName(QStringLiteral("targetCurrentProjectRadio"));
    _targetCurrentProjectRadio->setEnabled(_activeState != nullptr);
    target_group->addButton(_targetNewProjectRadio, 0);
    target_group->addButton(_targetCurrentProjectRadio, 1);
    _targetNewProjectRadio->setChecked(true);
    target_row->addWidget(_targetNewProjectRadio);
    target_row->addWidget(_targetCurrentProjectRadio);
    auto* const target_div = new QFrame(_targetRowWidget);
    target_div->setFrameShape(QFrame::VLine);
    target_div->setFrameShadow(QFrame::Sunken);
    target_row->addWidget(target_div);
    _targetRowWidget->setVisible(_activeState != nullptr);
    options_row->addWidget(_targetRowWidget);

    options_row->addWidget(new QLabel(tr("Include:"), footer_box));

    _footerCharsetCheck = new QCheckBox(tr("Charset"), footer_box);
    _footerCharsetCheck->setObjectName(QStringLiteral("footerCharsetCheck"));
    _footerCharsetCheck->setChecked(true);

    _charsetMergeModeCombo = new QComboBox(footer_box);
    _charsetMergeModeCombo->setObjectName(QStringLiteral("charsetMergeModeCombo"));
    _charsetMergeModeCombo->addItem(
        tr("Replace Active Bank"),
        static_cast<int>(vchar64::ViceCharsetMergeMode::kReplaceActiveBank));
    _charsetMergeModeCombo->addItem(
        tr("Add as New Bank"),
        static_cast<int>(vchar64::ViceCharsetMergeMode::kAddNewBank));
    _charsetMergeModeCombo->setVisible(false);

    _footerTilesetCheck = new QCheckBox(tr("Tileset"), footer_box);
    _footerTilesetCheck->setObjectName(QStringLiteral("footerTilesetCheck"));
    _footerTilesetCheck->setChecked(false);

    _footerMaterialsCheck = new QCheckBox(tr("Materials"), footer_box);
    _footerMaterialsCheck->setObjectName(QStringLiteral("footerMaterialsCheck"));
    _footerMaterialsCheck->setChecked(false);

    _footerMapCheck = new QCheckBox(tr("Map (40x25)"), footer_box);
    _footerMapCheck->setObjectName(QStringLiteral("footerMapCheck"));
    _footerMapCheck->setChecked(true);

    _mapMergeModeCombo = new QComboBox(footer_box);
    _mapMergeModeCombo->setObjectName(QStringLiteral("mapMergeModeCombo"));
    _mapMergeModeCombo->addItem(tr("New Map Tab"), static_cast<int>(vchar64::ViceMapMergeMode::kAddNewMapTab));
    _mapMergeModeCombo->addItem(tr("Replace Active Map"), static_cast<int>(vchar64::ViceMapMergeMode::kReplaceActiveMap));
    _mapMergeModeCombo->setVisible(false);

    _footerVicColorsCheck = new QCheckBox(tr("Colors"), footer_box);
    _footerVicColorsCheck->setObjectName(QStringLiteral("footerVicColorsCheck"));
    _footerVicColorsCheck->setChecked(true);

    options_row->addWidget(_footerCharsetCheck);
    options_row->addWidget(_charsetMergeModeCombo);
    options_row->addWidget(_footerTilesetCheck);
    options_row->addWidget(_footerMaterialsCheck);
    options_row->addWidget(_footerMapCheck);
    options_row->addWidget(_mapMergeModeCombo);
    options_row->addWidget(_footerVicColorsCheck);
    options_row->addStretch(1);
    footer_layout->addLayout(options_row);

    _incompatibilityLabel = new QLabel(footer_box);
    _incompatibilityLabel->setObjectName(QStringLiteral("incompatibilityLabel"));
    _incompatibilityLabel->setStyleSheet(QStringLiteral("QLabel { color: #e5a54b; }"));
    _incompatibilityLabel->setWordWrap(true);
    _incompatibilityLabel->setVisible(false);
    footer_layout->addWidget(_incompatibilityLabel);

    // Row 2: Plan summary + Cancel / Import.
    auto* const action_row = new QHBoxLayout();
    action_row->setSpacing(8);
    _actionPlanLabel = new QLabel(tr("Open a VICE snapshot (.vsf) to import."), footer_box);
    _actionPlanLabel->setObjectName(QStringLiteral("actionPlanLabel"));
    _actionPlanLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _actionPlanLabel->setWordWrap(true);
    _cancelBtn = new QPushButton(tr("Cancel"), footer_box);
    _cancelBtn->setObjectName(QStringLiteral("cancelButton"));
    _cancelBtn->setAutoDefault(false);
    _importBtn = new QPushButton(tr("Import as New Project"), footer_box);
    _importBtn->setObjectName(QStringLiteral("importButton"));
    _importBtn->setDefault(true);

    action_row->addWidget(_actionPlanLabel, 1);
    action_row->addWidget(_cancelBtn);
    action_row->addWidget(_importBtn);
    footer_layout->addLayout(action_row);

    return footer_box;
}

void ImportVICEDialog::connectSignals()
{
    connect(&_dragCoalesceTimer, &QTimer::timeout, this, &ImportVICEDialog::onDragCoalesceTimeout);
    connect(&_scanCoordinator, &ViceScanCoordinator::passAFinished, this, &ImportVICEDialog::onPassAAnalysisFinished);
    connect(&_scanCoordinator, &ViceScanCoordinator::passBTilesetFinished, this, &ImportVICEDialog::onPassBTilesetScanFinished);
    connect(&_scanCoordinator, &ViceScanCoordinator::passBMapFinished, this, &ImportVICEDialog::onPassBMapScanFinished);

    // Top Header Bar.
    connect(_browseBtn, &QPushButton::clicked, this, &ImportVICEDialog::onBrowseClicked);
    connect(_filepathEdit, &QLineEdit::editingFinished, this, &ImportVICEDialog::onFilepathEditingFinished);
    connect(_ramBankCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &ImportVICEDialog::onRamBankChanged);
    connect(_stageTabBar, &QTabBar::currentChanged, this, [this](int index) {
        if (index >= 0 && index <= static_cast<int>(ViceViewportToolbar::StageKind::kBitmap)) {
            setActiveStage(static_cast<ViceViewportToolbar::StageKind>(index), true);
        }
    });
    connect(_toggleMemoryMapBtn, &QPushButton::toggled, this, [this](bool checked) {
        if (_memoryMapPanel != nullptr) {
            _memoryMapPanel->setVisible(checked);
        }
    });
    connect(_recipesMenu, &QMenu::aboutToShow, this, &ImportVICEDialog::rebuildRecipesMenu);

    // 64 KiB Memory Map Bar.
    connect(_memoryMapBar, &ViceMemoryMapBar::regionActivated, this, &ImportVICEDialog::onMemoryMapRegionActivated);
    connect(_memoryMapBar, &ViceMemoryMapBar::pinClicked, this, &ImportVICEDialog::onMemoryMapPinClicked);
    connect(_memoryMapBar, &ViceMemoryMapBar::pinDragged, this, &ImportVICEDialog::onMemoryMapPinDragged);
    connect(_memoryMapBar, &ViceMemoryMapBar::pinDragFinished, this, &ImportVICEDialog::onMemoryMapPinDragFinished);

    // Shared Viewport Toolbar.
    connect(_viewportToolbar, &ViceViewportToolbar::zoomFitRequested, this, [this]() {
        if (_activeStage == ViceViewportToolbar::StageKind::kCharset) {
            _charsetCanvas->zoomToFit();
            _screenCanvas->zoomToFit();
        } else if (ViceViewportCanvas* const canvas = primaryCanvasForCurrentStage()) {
            canvas->zoomToFit();
            if (_activeStage == ViceViewportToolbar::StageKind::kTileset && _splitMapVisible) {
                _tilesetSplitMapCanvas->zoomToFit();
            }
        }
    });
    connect(_viewportToolbar, &ViceViewportToolbar::zoom100Requested, this, [this]() {
        if (ViceViewportCanvas* const canvas = primaryCanvasForCurrentStage()) {
            canvas->setZoomFactor(1.0, std::nullopt);
        }
    });
    connect(_viewportToolbar, &ViceViewportToolbar::zoom200Requested, this, [this]() {
        if (ViceViewportCanvas* const canvas = primaryCanvasForCurrentStage()) {
            canvas->setZoomFactor(2.0, std::nullopt);
        }
    });
    connect(_viewportToolbar, &ViceViewportToolbar::gridToggled, this, &ImportVICEDialog::onGridToggled);
    connect(_viewportToolbar, &ViceViewportToolbar::crtPreviewToggled, this, &ImportVICEDialog::onCrtPreviewToggled);
    connect(_viewportToolbar, &ViceViewportToolbar::splitMapToggled, this, [this](bool checked) {
        _splitMapVisible = checked;
        _tilesetSplitMapCanvas->setVisible(checked);
        if (checked && _validVICEFile && _session.previewState() != nullptr) {
            _tilesetSplitMapCanvas->setSource(_session.previewState(), &_session.tileAtlasCache());
            _tilesetSplitMapCanvas->zoomToFit();
        }
    });
    connect(_viewportToolbar, &ViceViewportToolbar::cropModeToggled, this, [this](bool checked) {
        _mapCanvas->setCropModeEnabled(checked);
    });
    connect(_viewportToolbar, &ViceViewportToolbar::clearCropRequested, this, [this]() {
        _mapCanvas->clearCropRect();
    });
    connect(_viewportToolbar, &ViceViewportToolbar::inspectTileRequested, this, [this](int tile_index) {
        if (!_validVICEFile) {
            return;
        }
        const std::optional<QPoint> map_cell = _mapCanvas->highlightedCell();
        setActiveStage(ViceViewportToolbar::StageKind::kTileset, false);
        if (_tilesetCanvas->viewMode() == ViceViewportCanvas::ViewMode::ScreenMap && map_cell.has_value()) {
            _tilesetCanvas->setHighlightedCell(map_cell, false);
        }
        _tilesetCanvas->setHighlightedTileIndex(tile_index, true);
        _viewportToolbar->setHoverText(FormatTilesetTileHoverText(_session.config(), tile_index));
    });

    // Right Context Inspector: Scenes & Discoveries.
    connect(_inspectorPanel, &ViceInspectorPanel::sceneActivated, this, &ImportVICEDialog::onSceneActivated);
    connect(_inspectorPanel, &ViceInspectorPanel::undoAutoApplyRequested, this, &ImportVICEDialog::onUndoAutoApplyRequested);
    connect(_inspectorPanel, &ViceInspectorPanel::charsetDiscoveryActivated, this, &ImportVICEDialog::onCharsetDiscoveryActivated);
    connect(_inspectorPanel, &ViceInspectorPanel::paletteClusterActivated, this, &ImportVICEDialog::onPaletteClusterActivated);
    connect(_inspectorPanel, &ViceInspectorPanel::tilesetDiscoveryActivated, this, &ImportVICEDialog::onTilesetDiscoveryActivated);
    connect(_inspectorPanel, &ViceInspectorPanel::mapDiscoveryActivated, this, &ImportVICEDialog::onMapDiscoveryActivated);
    connect(_inspectorPanel, &ViceInspectorPanel::mapDuplicateHalfCropActivated, this, &ImportVICEDialog::onMapDuplicateHalfCropActivated);
    connect(_inspectorPanel, &ViceInspectorPanel::bitmapDiscoveryActivated, this, &ImportVICEDialog::onBitmapDiscoveryActivated);

    connectCharsetSignals();
    connectTilesetSignals();
    connectMapSignals();
    connectBitmapAndFooterSignals();
}

void ImportVICEDialog::connectCharsetSignals()
{
    connect(_charsetCanvas, &ViceViewportCanvas::hoveredCellChanged, this, &ImportVICEDialog::onCharsetCanvasHovered);
    connect(_charsetCanvas, &ViceViewportCanvas::addressScrubStepped, this, [this](int delta) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        const int step = _inspectorPanel->rememberedCharsetStep();
        const int max_offset = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
        config.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(static_cast<int>(config.charsetOrBitmapAddress) + delta * step, 0, max_offset));
        _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kCharset;
        applyConfigChange(config);
    });
    connect(_screenCanvas, &ViceViewportCanvas::hoveredCellChanged, this, &ImportVICEDialog::onScreenCanvasHovered);
    connect(_screenCanvas, &ViceViewportCanvas::cellActivated, this, &ImportVICEDialog::onScreenCanvasCellActivated);
    connect(_screenCanvas, &ViceViewportCanvas::addressScrubStepped, this, [this](int delta) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        const int step = _inspectorPanel->rememberedScreenStep();
        const int max_offset = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        config.screenRamAddress = static_cast<uint16_t>(std::clamp(static_cast<int>(config.screenRamAddress) + delta * step, 0, max_offset));
        _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kScreenRam;
        applyConfigChange(config);
    });

    connect(_inspectorPanel, &ViceInspectorPanel::extraCharsetAddressesChanged, this, [this](const std::vector<uint16_t>& addresses) {
        if (!_validVICEFile) {
            return;
        }
        _session.setExtraCharsetAddresses(addresses);
        updateFooterSummaryAndButtons();
    });

    connect(_inspectorPanel, &ViceInspectorPanel::charsetAddressChanged, this, [this](int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        config.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kCharset;
        applyConfigChange(config);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::charsetAddressDragged, this, [this](int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        config.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kCharset;
        applyConfigChange(config, ConfigSyncMode::kCoalesceDrag);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::screenAddressChanged, this, [this](int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        config.screenRamAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kScreenRam;
        applyConfigChange(config);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::screenAddressDragged, this, [this](int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        config.screenRamAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kScreenRam;
        applyConfigChange(config, ConfigSyncMode::kCoalesceDrag);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::addressDragFinished, this, [this]() {
        flushPendingSync();
    });
    connect(_inspectorPanel, &ViceInspectorPanel::allowUnalignedToggled, this, &ImportVICEDialog::onAllowUnalignedToggled);
    connect(_inspectorPanel, &ViceInspectorPanel::vicBankSelected, this, [this](int bank_index) {
        if (!_validVICEFile) {
            return;
        }
        const uint16_t bank_base = static_cast<uint16_t>(static_cast<uint32_t>(std::clamp(bank_index, 0, 3)) * 0x4000U);
        vchar64::vice::ViceRipConfig config = _session.config();
        config.charsetOrBitmapAddress = static_cast<uint16_t>(bank_base + (config.charsetOrBitmapAddress & 0x3FFFU));
        config.screenRamAddress = static_cast<uint16_t>(bank_base + (config.screenRamAddress & 0x3FFFU));
        applyConfigChange(config);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::charModeChanged, this, [this](int mode_index) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        ExitBitmapModeToText(config);
        config.characterMode = static_cast<uint8_t>(std::clamp(mode_index, 0, 2));
        applyConfigChange(config);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::fgModeChanged, this, [this](int mode_index) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        config.foregroundColorMode = static_cast<uint8_t>(vchar64::vice::ForegroundModeForLegacyComboIndex(mode_index));
        applyConfigChange(config);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::customColorRamChanged, this, [this](bool enabled, int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        config.colorRamAddress = enabled ? std::clamp(address, 0, 0xFFFF) : -1;
        applyConfigChange(config);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::swatchClicked, this, &ImportVICEDialog::onColorSwatchClicked);
    connect(_inspectorPanel, &ViceInspectorPanel::resetColorsRequested, this, &ImportVICEDialog::onResetColorsClicked);
    connect(_inspectorPanel, &ViceInspectorPanel::focusedPointerChanged, this, [this](ViceMemoryMapBar::PinKind kind) {
        _focusedCharsetStagePin = kind;
        refreshMemoryMapBarPins();
    });
}

void ImportVICEDialog::connectTilesetSignals()
{
    connect(_tilesetCanvas, &ViceViewportCanvas::hoveredCellChanged, this, &ImportVICEDialog::onTilesetCanvasHovered);
    connect(_tilesetCanvas, &ViceViewportCanvas::addressScrubStepped, this, [this](int delta) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        if (config.tilesetMode == vchar64::vice::ViceTilesetMode::kTileTable && !config.pictureRipMode) {
            ClearExtractedTileOverrides(config);
            config.tileTableAddress = static_cast<uint16_t>(std::clamp(static_cast<int>(config.tileTableAddress) + delta * 64, 0, 0xFFFF));
            applyConfigChange(config);
        }
    });

    connect(_inspectorPanel, &ViceInspectorPanel::scanTilesetsRequested, this, &ImportVICEDialog::startPassBTilesetScan);
    connect(_inspectorPanel, &ViceInspectorPanel::tilesetModeChanged, this, [this](vchar64::vice::ViceTilesetMode mode) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        ExitBitmapModeToText(config);
        ClearExtractedTileOverrides(config);
        config.tilesetMode = mode;
        if (mode == vchar64::vice::ViceTilesetMode::kFormulaic) {
            config.tileSize = _inspectorPanel->rememberedTileSize();
            config.formulaicLayoutMode = _inspectorPanel->rememberedFormulaicLayoutMode();
            config.tileInterleaved = _inspectorPanel->rememberedTileInterleaved();
        } else if (mode == vchar64::vice::ViceTilesetMode::kTileTable) {
            config.tileTableAddress = static_cast<uint16_t>(std::clamp(_inspectorPanel->rememberedTileTableAddress(), 0, 0xFFFF));
            config.tileSize = _inspectorPanel->rememberedTileSize();
            config.tileCount = _inspectorPanel->rememberedTileCount();
            config.tileLayout = _inspectorPanel->rememberedTileLayout();
        }
        {
            const QSignalBlocker blocker(_footerTilesetCheck);
            _footerTilesetCheck->setChecked(mode != vchar64::vice::ViceTilesetMode::kStandard1x1);
        }
        if (config.mapRamAddress < 0) {
            config.mapSize = LiveScreenMapDimensions(config);
        }
        applyConfigChange(config);
        if (mode != vchar64::vice::ViceTilesetMode::kStandard1x1) {
            startPassBMapScan();
        } else {
            restorePassAMapDiscoveries();
        }
    });
    connect(_inspectorPanel, &ViceInspectorPanel::formulaicGeometryChanged, this, [this](QSize tile_size, State::TileLayoutMode layout_mode, int interleaved) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        ExitBitmapModeToText(config);
        ClearExtractedTileOverrides(config);
        config.tilesetMode = vchar64::vice::ViceTilesetMode::kFormulaic;
        config.tileSize = tile_size;
        config.formulaicLayoutMode = layout_mode;
        config.tileInterleaved = interleaved;
        if (config.mapRamAddress < 0) {
            config.mapSize = LiveScreenMapDimensions(config);
        }
        applyConfigChange(config);
        startPassBMapScan();
    });
    connect(_inspectorPanel, &ViceInspectorPanel::tileTableAddressChanged, this, [this](int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        ExitBitmapModeToText(config);
        ClearExtractedTileOverrides(config);
        config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
        config.tileTableAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        applyConfigChange(config);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::tileTableAddressDragged, this, [this](int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        ExitBitmapModeToText(config);
        ClearExtractedTileOverrides(config);
        config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
        config.tileTableAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        applyConfigChange(config, ConfigSyncMode::kCoalesceDrag);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::tileGeometryChanged, this, [this](QSize tile_size, int tile_count, vchar64::vice::ViceTileLayout layout) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        ExitBitmapModeToText(config);
        ClearExtractedTileOverrides(config);
        config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
        config.tileSize = tile_size;
        config.tileCount = tile_count;
        config.tileLayout = layout;
        if (config.mapRamAddress < 0) {
            config.mapSize = LiveScreenMapDimensions(config);
        }
        applyConfigChange(config);
        startPassBMapScan();
    });
    connect(_inspectorPanel, &ViceInspectorPanel::tileColorRamChanged, this, [this](bool enabled, int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        config.tileOrCharColorRamAddress = enabled ? std::clamp(address, 0, 0xFFFF) : -1;
        applyConfigChange(config);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::materialsRamChanged, this, [this](bool enabled, int address, bool high_nibble) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        config.charMaterialsRamAddress = enabled ? std::clamp(address, 0, 0xFFFF) : -1;
        config.charMaterialsHighNibble = high_nibble;
        {
            const QSignalBlocker blocker(_footerMaterialsCheck);
            _footerMaterialsCheck->setChecked(enabled);
        }
        applyConfigChange(config);
    });
}

void ImportVICEDialog::connectMapSignals()
{
    connect(_mapCanvas, &ViceViewportCanvas::hoveredCellChanged, this, &ImportVICEDialog::onMapCanvasHovered);
    connect(_mapCanvas, &ViceViewportCanvas::cellActivated, this, &ImportVICEDialog::onMapCanvasCellActivated);
    connect(_mapCanvas, &ViceViewportCanvas::addressScrubStepped, this, [this](int delta) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        if (config.mapRamAddress >= 0) {
            ClearExtractedTileOverrides(config);
            const int step = _inspectorPanel->rememberedMapStep();
            config.mapRamAddress = std::clamp(config.mapRamAddress + delta * step, 0, 0xFFFF);
            applyConfigChange(config);
        } else {
            const int step = _inspectorPanel->rememberedScreenStep();
            const int max_offset = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
            config.screenRamAddress = static_cast<uint16_t>(std::clamp(static_cast<int>(config.screenRamAddress) + delta * step, 0, max_offset));
            applyConfigChange(config);
        }
    });
    connect(_mapCanvas, &ViceViewportCanvas::cropRectChanged, this, [this](std::optional<QRect> crop) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        config.mapCropRect = crop;
        applyConfigChange(config);
    });
    connect(_applyDuplicateHalfCropBtn, &QPushButton::clicked, this, [this]() {
        if (_activeDuplicateHalfBanner.has_value() && _activeDuplicateHalfBanner->suggestedUniqueCrop.has_value()) {
            onMapDuplicateHalfCropActivated(*_activeDuplicateHalfBanner, *_activeDuplicateHalfBanner->suggestedUniqueCrop);
        }
    });

    connect(_inspectorPanel, &ViceInspectorPanel::scanMapsRequested, this, &ImportVICEDialog::startPassBMapScan);
    connect(_inspectorPanel, &ViceInspectorPanel::mapSourceChanged, this, [this](bool custom_map) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        ExitBitmapModeToText(config);
        ClearExtractedTileOverrides(config);
        if (custom_map) {
            config.mapRamAddress = std::clamp(_inspectorPanel->rememberedCustomMapAddress(), 0, 0xFFFF);
            config.mapSize = _inspectorPanel->rememberedCustomMapSize();
            config.mapLayout = _inspectorPanel->rememberedMapLayout();
            config.map16BitLE = _inspectorPanel->isMap16BitChecked();
        } else {
            config.mapRamAddress = -1;
            config.mapSize = LiveScreenMapDimensions(config);
        }
        applyConfigChange(config);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::mapAddressChanged, this, [this](int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        ClearExtractedTileOverrides(config);
        config.mapRamAddress = std::clamp(address, 0, 0xFFFF);
        applyConfigChange(config);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::mapAddressDragged, this, [this](int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        ClearExtractedTileOverrides(config);
        config.mapRamAddress = std::clamp(address, 0, 0xFFFF);
        applyConfigChange(config, ConfigSyncMode::kCoalesceDrag);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::mapGeometryChanged, this, [this](QSize map_size, vchar64::vice::ViceMapLayout layout, bool is_16bit) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        const bool layout_changed = (config.mapLayout != layout);
        ClearExtractedTileOverrides(config);
        config.mapSize = map_size;
        config.mapLayout = layout;
        config.map16BitLE = is_16bit;
        applyConfigChange(config);
        if (layout_changed && config.tilesetMode != vchar64::vice::ViceTilesetMode::kStandard1x1 && !config.pictureRipMode && config.customTileTableOverride.empty()) {
            startPassBMapScan();
        }
    });
    connect(_inspectorPanel, &ViceInspectorPanel::autoHeightRequested, this, [this]() {
        const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot = _session.snapshot();
        if (!_validVICEFile || !snapshot) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        if (config.mapRamAddress < 0) {
            return;
        }
        const int max_tile_index = std::max(0, vchar64::vice::EffectiveMaxTilesForConfig(config) - 1);
        const int estimated_height = vchar64::EstimateViceMapHeight(
            snapshot->ramBankData(config.ramBank),
            static_cast<uint16_t>(config.mapRamAddress),
            std::max(1, config.mapSize.width()),
            max_tile_index,
            config.map16BitLE);
        config.mapSize.setHeight(std::clamp(estimated_height, 1, kMaxUiMapDim));
        applyConfigChange(config);
    });
}

void ImportVICEDialog::connectBitmapAndFooterSignals()
{
    connect(_bitmapCanvas, &ViceViewportCanvas::addressScrubStepped, this, [this](int delta) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        const int step = _allowUnaligned ? 256 : 0x2000;
        const int max_offset = _allowUnaligned ? 0xFFFF : kMaxBitmapOffset;
        config.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(static_cast<int>(config.charsetOrBitmapAddress) + delta * step, 0, max_offset));
        applyConfigChange(config);
    });

    connect(_inspectorPanel, &ViceInspectorPanel::bitmapAddressChanged, this, [this](int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        config.pictureRipMode = true;
        config.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        applyConfigChange(config);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::bitmapAddressDragged, this, [this](int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        config.pictureRipMode = true;
        config.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        applyConfigChange(config, ConfigSyncMode::kCoalesceDrag);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::bitmapScreenAddressChanged, this, [this](int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        config.pictureRipMode = true;
        config.screenRamAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        applyConfigChange(config);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::bitmapModeChanged, this, [this](bool multicolor) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        config.pictureRipMode = true;
        config.characterMode = static_cast<uint8_t>(
            multicolor ? State::CHARACTER_MODE_BITMAP_MULTICOLOR : State::CHARACTER_MODE_BITMAP_HIRES);
        applyConfigChange(config);
    });

    // Destination Footer.
    connect(_targetNewProjectRadio, &QRadioButton::toggled, this, &ImportVICEDialog::onTargetRadioChanged);
    connect(_targetCurrentProjectRadio, &QRadioButton::toggled, this, &ImportVICEDialog::onTargetRadioChanged);
    connect(_footerCharsetCheck, &QCheckBox::toggled, this, &ImportVICEDialog::updateFooterSummaryAndButtons);
    connect(_charsetMergeModeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &ImportVICEDialog::updateFooterSummaryAndButtons);
    connect(_footerTilesetCheck, &QCheckBox::toggled, this, &ImportVICEDialog::updateFooterSummaryAndButtons);
    connect(_footerMaterialsCheck, &QCheckBox::toggled, this, &ImportVICEDialog::updateFooterSummaryAndButtons);
    connect(_footerMapCheck, &QCheckBox::toggled, this, &ImportVICEDialog::updateFooterSummaryAndButtons);
    connect(_mapMergeModeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &ImportVICEDialog::updateFooterSummaryAndButtons);
    connect(_footerVicColorsCheck, &QCheckBox::toggled, this, &ImportVICEDialog::updateFooterSummaryAndButtons);
    connect(_cancelBtn, &QPushButton::clicked, this, &ImportVICEDialog::reject);
    connect(_importBtn, &QPushButton::clicked, this, &ImportVICEDialog::accept);
}

void ImportVICEDialog::applyInitialGeometry()
{
    const QByteArray saved = Preferences::getInstance().getViceDialogGeometry();
    if (!saved.isEmpty() && restoreGeometry(saved)) {
        return;
    }
    QSize target(kDefaultWorkbenchWidthPx, kDefaultWorkbenchHeightPx);
    if (QScreen* const screen = QGuiApplication::primaryScreen()) {
        const QRect avail = screen->availableGeometry();
        target.setWidth(std::min(target.width(), static_cast<int>(avail.width() * 0.92)));
        target.setHeight(std::min(target.height(), static_cast<int>(avail.height() * 0.90)));
    }
    resize(target);
}

void ImportVICEDialog::rebuildRecipesMenu()
{
    _recipesMenu->clear();

    const QStringList preset_names = Preferences::getInstance().getViceRipPresetNames();
    QMenu* const load_menu = _recipesMenu->addMenu(tr("Load Preset"));
    load_menu->setEnabled(_validVICEFile && !preset_names.isEmpty());
    if (preset_names.isEmpty()) {
        QAction* const empty = load_menu->addAction(tr("(No saved presets)"));
        empty->setEnabled(false);
    } else {
        for (const QString& name : preset_names) {
            connect(load_menu->addAction(name), &QAction::triggered, this, [this, name]() {
                onLoadNamedPreset(name);
            });
        }
    }

    QAction* const save_action = _recipesMenu->addAction(tr("Save Current as Preset..."));
    save_action->setEnabled(_validVICEFile);
    connect(save_action, &QAction::triggered, this, &ImportVICEDialog::onSaveRipPreset);

    QMenu* const delete_menu = _recipesMenu->addMenu(tr("Delete Preset"));
    delete_menu->setEnabled(!preset_names.isEmpty());
    if (preset_names.isEmpty()) {
        QAction* const empty = delete_menu->addAction(tr("(No saved presets)"));
        empty->setEnabled(false);
    } else {
        for (const QString& name : preset_names) {
            connect(delete_menu->addAction(name), &QAction::triggered, this, [name]() {
                DeleteNamedPreset(name);
            });
        }
    }

    _recipesMenu->addSeparator();
    QAction* const import_json = _recipesMenu->addAction(tr("Import JSON Recipe..."));
    import_json->setObjectName(QStringLiteral("importRecipeAction"));
    import_json->setEnabled(_validVICEFile);
    connect(import_json, &QAction::triggered, this, &ImportVICEDialog::onImportRecipeClicked);

    QAction* const export_json = _recipesMenu->addAction(tr("Export JSON Recipe..."));
    export_json->setObjectName(QStringLiteral("exportRecipeAction"));
    export_json->setEnabled(_validVICEFile);
    connect(export_json, &QAction::triggered, this, &ImportVICEDialog::onExportRecipeClicked);

    _recipesMenu->addSeparator();
    QAction* const reset_vic = _recipesMenu->addAction(tr("Reset to Live VIC-II"));
    reset_vic->setObjectName(QStringLiteral("resetVicAction"));
    reset_vic->setEnabled(_validVICEFile);
    connect(reset_vic, &QAction::triggered, this, &ImportVICEDialog::onResetToVicClicked);
}

bool ImportVICEDialog::loadSnapshotFile(const QString& filepath)
{
    _dragCoalesceTimer.stop();
    cancelAllAnalysis();
    _undoAutoApplyRecipe.reset();
    _inspectorPanel->setCanUndoAutoApply(false);

    const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
        = vchar64::vice::ViceSnapshot::loadFromFile(filepath);
    if (!loaded.isOk()) {
        resetPreviewOnError(loaded.errorMessage());
        return false;
    }

    _labelError->clear();
    _labelError->setVisible(false);
    clearAllCanvases();
    _session.setSnapshot(loaded.value());
    _validVICEFile = true;
    applyDetectedVicDefaults(0);
    startPassAAnalysis();
    return true;
}

void ImportVICEDialog::resetPreviewOnError(const QString& message)
{
    _validVICEFile = false;
    cancelAllAnalysis();
    _viewportToolbar->setCropModeEnabled(false);
    _mapCanvas->setCropModeEnabled(false);
    // Detach all preview canvases before releasing the session's preview State
    // so synchronous layout/resize events triggered below cannot dereference a
    // freed State pointer.
    clearAllCanvases();
    _session.setSnapshot(nullptr);
    _lastAnalysisResult.reset();
    _lastPassBTilesets.clear();
    _lastPassBMapDiscoveries.clear();
    _hasPassBMapResults = false;
    _undoAutoApplyRecipe.reset();
    _activeDuplicateHalfBanner.reset();

    _labelError->setText(message);
    _labelError->setVisible(!message.isEmpty());
    _memoryMapBar->clearPageMap();
    _memoryMapBar->setPins({ });
    _inspectorPanel->clearAnalysis();
    _inspectorPanel->setCanUndoAutoApply(false);
    refreshRamBankCombo();
    refreshHeaderTelemetry();
    syncAllUiFromSession(0U);
}

void ImportVICEDialog::applyDetectedVicDefaults(int ram_bank)
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot = _session.snapshot();
    if (!snapshot) {
        return;
    }

    _allowUnaligned = false;
    _viewportToolbar->setCropModeEnabled(false);
    _viewportToolbar->setInspectedTile(-1);
    _mapCanvas->setCropModeEnabled(false);
    _session.setPaletteOverrides(vchar64::vice::VicePaletteOverrides { });
    const vchar64::vice::ViceRipConfig defaults = BuildWorkbenchDefaultConfig(*snapshot, ram_bank);
    _session.setConfig(defaults);

    {
        const QSignalBlocker charset_blocker(_footerCharsetCheck);
        const QSignalBlocker tileset_blocker(_footerTilesetCheck);
        const QSignalBlocker materials_blocker(_footerMaterialsCheck);
        const QSignalBlocker map_blocker(_footerMapCheck);
        const QSignalBlocker colors_blocker(_footerVicColorsCheck);
        _footerCharsetCheck->setChecked(true);
        _footerTilesetCheck->setChecked(false);
        _footerMaterialsCheck->setChecked(false);
        _footerMapCheck->setChecked(true);
        _footerVicColorsCheck->setChecked(true);
    }

    const ViceViewportToolbar::StageKind initial_stage = defaults.pictureRipMode
        ? ViceViewportToolbar::StageKind::kBitmap
        : ViceViewportToolbar::StageKind::kCharset;
    setActiveStage(initial_stage, false);

    refreshRamBankCombo();
    _pendingUiRefresh = true;
    flushPendingSync();
}

void ImportVICEDialog::setActiveStage(ViceViewportToolbar::StageKind stage, bool sync_mode_config)
{
    _activeStage = stage;
    const int stage_index = static_cast<int>(stage);

    if (_stageTabBar != nullptr && _stageTabBar->currentIndex() != stage_index) {
        const QSignalBlocker blocker(_stageTabBar);
        _stageTabBar->setCurrentIndex(stage_index);
    }
    _stageCanvasStack->setCurrentIndex(stage_index);
    if (stage != ViceViewportToolbar::StageKind::kMap) {
        _mapCanvas->setCropModeEnabled(false);
    }
    _viewportToolbar->setStage(stage);
    _inspectorPanel->setStage(stage);

    if (sync_mode_config && _validVICEFile) {
        vchar64::vice::ViceRipConfig config = _session.config();
        if (stage == ViceViewportToolbar::StageKind::kBitmap) {
            if (!config.pictureRipMode) {
                config.pictureRipMode = true;
                config.tilesetMode = vchar64::vice::ViceTilesetMode::kStandard1x1;
                config.mapRamAddress = -1;
                config.mapSize = LiveScreenMapDimensions(config);
                ClearExtractedTileOverrides(config);
                if (!_allowUnaligned) {
                    config.charsetOrBitmapAddress = static_cast<uint16_t>(
                        AlignAddressDown(static_cast<int>(config.charsetOrBitmapAddress), 0x2000, kMaxBitmapOffset));
                    config.screenRamAddress = static_cast<uint16_t>(
                        AlignAddressDown(static_cast<int>(config.screenRamAddress), 1024, kMaxScreenRamOffset));
                }
                config.characterMode = static_cast<uint8_t>(
                    _inspectorPanel->isBitmapMulticolorChecked()
                        ? State::CHARACTER_MODE_BITMAP_MULTICOLOR
                        : State::CHARACTER_MODE_BITMAP_HIRES);
                {
                    const QSignalBlocker blocker(_footerTilesetCheck);
                    _footerTilesetCheck->setChecked(false);
                }
                restorePassAMapDiscoveries();
                applyConfigChange(config);
            }
        } else if (config.pictureRipMode) {
            ExitBitmapModeToText(config);
            restorePassAMapDiscoveries();
            applyConfigChange(config);
        }
    }

    if (_validVICEFile) {
        switch (stage) {
        case ViceViewportToolbar::StageKind::kCharset:
            _viewportToolbar->setHoverText(tr("Alt+Wheel: scrub RAM · Click screen cell to highlight"));
            break;
        case ViceViewportToolbar::StageKind::kTileset:
            _viewportToolbar->setHoverText(tr("Alt+Wheel: scrub Tile Table RAM"));
            break;
        case ViceViewportToolbar::StageKind::kMap:
            _viewportToolbar->setHoverText(tr("Click map cell to inspect tile · Toggle Crop to trim"));
            break;
        case ViceViewportToolbar::StageKind::kBitmap:
            _viewportToolbar->setHoverText(tr("Alt+Wheel: scrub Bitmap RAM"));
            break;
        }
    }

    refreshMemoryMapBarPins();

    if (_validVICEFile && _session.snapshot() && !_dragInProgress
        && _inspectorPanel->isThumbnailStageDirty(stage)) {
        const vchar64::vice::ViceRipConfig& config = _session.config();
        _inspectorPanel->refreshStageThumbnails(
            stage,
            _session.previewState(),
            _session.snapshot().get(),
            config.ramBank,
            config.mapLayout,
            config.map16BitLE);
    }
}

ViceViewportCanvas* ImportVICEDialog::primaryCanvasForCurrentStage() const noexcept
{
    switch (_activeStage) {
    case ViceViewportToolbar::StageKind::kCharset:
        return _screenCanvas;
    case ViceViewportToolbar::StageKind::kTileset:
        return _tilesetCanvas;
    case ViceViewportToolbar::StageKind::kMap:
        return _mapCanvas;
    case ViceViewportToolbar::StageKind::kBitmap:
        return _bitmapCanvas;
    }
    return _screenCanvas;
}

void ImportVICEDialog::scheduleCoalescedSync()
{
    _pendingUiRefresh = true;
    if (!_dragCoalesceTimer.isActive()) {
        _dragCoalesceTimer.start();
    }
}

void ImportVICEDialog::flushPendingSync()
{
    _dragCoalesceTimer.stop();
    flushPendingSyncInternal(false);
}

void ImportVICEDialog::flushPendingSyncInternal(bool keep_drag_active)
{
    _dragInProgress = keep_drag_active;
    const uint32_t executed = _session.syncDirtyStages();
    if (executed != 0U || _pendingUiRefresh) {
        _pendingUiRefresh = false;
        syncAllUiFromSession(executed);
    }
    if (!keep_drag_active && _thumbnailsDirty) {
        flushDeferredThumbnails();
    }
}

void ImportVICEDialog::onDragCoalesceTimeout()
{
    flushPendingSyncInternal(true);
}

void ImportVICEDialog::requestInspectorThumbnailRefresh()
{
    _inspectorPanel->markAllThumbnailStagesDirty();
    _thumbnailsDirty = true;
    if (!_dragInProgress) {
        flushDeferredThumbnails();
    }
}

void ImportVICEDialog::flushDeferredThumbnails()
{
    _thumbnailsDirty = false;
    if (!_validVICEFile || !_session.snapshot()) {
        return;
    }
    const vchar64::vice::ViceRipConfig& config = _session.config();
    _inspectorPanel->refreshStageThumbnails(
        _activeStage,
        _session.previewState(),
        _session.snapshot().get(),
        config.ramBank,
        config.mapLayout,
        config.map16BitLE);
}

void ImportVICEDialog::applyConfigChange(
    const vchar64::vice::ViceRipConfig& config,
    ConfigSyncMode sync_mode)
{
    _session.setConfig(config);
    if (sync_mode == ConfigSyncMode::kCoalesceDrag) {
        _dragInProgress = true;
        scheduleCoalescedSync();
    } else {
        _dragInProgress = false;
        _pendingUiRefresh = true;
        flushPendingSync();
    }
}

void ImportVICEDialog::syncAllUiFromSession(uint32_t executed_stages)
{
    _inspectorPanel->syncFromSession(_session, _allowUnaligned, _validVICEFile);
    _viewportToolbar->setControlsEnabled(_validVICEFile);
    _viewportToolbar->setHasActiveCrop(_session.effectiveMapCropRect().has_value());

    syncCanvasesFromSession();
    refreshHeaderTelemetry();
    refreshMemoryMapBarPins();
    refreshMapDuplicateHalfBanner();
    updateFooterSummaryAndButtons();

    if (executed_stages != 0U) {
        const uint32_t visual_mask = vchar64::vice::StageMask(vchar64::vice::RipDirtyStage::kCharset)
            | vchar64::vice::StageMask(vchar64::vice::RipDirtyStage::kTileset)
            | vchar64::vice::StageMask(vchar64::vice::RipDirtyStage::kPalette);
        if ((executed_stages & visual_mask) != 0U) {
            requestInspectorThumbnailRefresh();
        }
    }
}

void ImportVICEDialog::syncCanvasesFromSession()
{
    const State* const preview_state = _session.previewState();
    if (!_validVICEFile || preview_state == nullptr) {
        clearAllCanvases();
        return;
    }

    const vchar64::vice::ViceRipConfig& config = _session.config();
    TileAtlasCache* const atlas = &_session.tileAtlasCache();

    auto sync_canvas = [preview_state, atlas](ViceViewportCanvas* canvas) {
        if (canvas == nullptr) {
            return;
        }
        if (canvas->sourceState() != preview_state) {
            canvas->setSource(preview_state, atlas);
            canvas->zoomToFit();
        } else {
            canvas->refreshContent();
        }
    };

    // Stage 0: Charset + Screen.
    sync_canvas(_charsetCanvas);
    sync_canvas(_screenCanvas);

    // Stage 1: Tileset (+ optional Split Map).
    const ViceViewportCanvas::ViewMode tiles_mode = (config.tilesetMode != vchar64::vice::ViceTilesetMode::kStandard1x1) && !config.pictureRipMode
        ? ViceViewportCanvas::ViewMode::Tileset
        : ViceViewportCanvas::ViewMode::ScreenMap;
    const bool tiles_mode_changed = (_tilesetCanvas->viewMode() != tiles_mode);
    _tilesetCanvas->setViewMode(tiles_mode);
    sync_canvas(_tilesetCanvas);
    if (tiles_mode_changed) {
        _tilesetCanvas->zoomToFit();
    }
    if (_splitMapVisible) {
        sync_canvas(_tilesetSplitMapCanvas);
    }

    // Stage 2: World Map.
    _mapCanvas->setCropRect(_session.effectiveMapCropRect());
    sync_canvas(_mapCanvas);

    // Stage 3: Bitmap.
    sync_canvas(_bitmapCanvas);
}

void ImportVICEDialog::clearAllCanvases()
{
    for (ViceViewportCanvas* const canvas : { _charsetCanvas, _screenCanvas, _tilesetCanvas, _tilesetSplitMapCanvas, _mapCanvas, _bitmapCanvas }) {
        if (canvas != nullptr) {
            canvas->setHighlightedCell(std::nullopt, false);
            canvas->setCropRect(std::nullopt);
            canvas->setSource(nullptr, nullptr);
        }
    }
    _viewportToolbar->setInspectedTile(-1);
    _viewportToolbar->setHasActiveCrop(false);
    _viewportToolbar->setHoverText(tr("Open a .vsf file to inspect RAM"));
    if (_duplicateHalfBanner != nullptr) {
        _duplicateHalfBanner->setVisible(false);
    }
}

void ImportVICEDialog::refreshHeaderTelemetry()
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot = _session.snapshot();
    if (!_validVICEFile || !snapshot) {
        _hardwarePillLabel->setText(tr("No snapshot loaded"));
        _hardwarePillLabel->setToolTip(QString());
        return;
    }

    const vchar64::vice::ViceSnapshotInfo& info = snapshot->info();
    const vchar64::vice::ViceRipConfig& config = _session.config();
    const std::array<uint8_t, 64> vic = _session.effectiveVicRegisters();

    const QString machine = info.isC128 ? tr("C128 B%1").arg(config.ramBank) : tr("C64");
    const QString mode_name = VideoModeShortLabel(config.characterMode);
    const QString summary = config.pictureRipMode
        ? QStringLiteral("%1 · %2 · BM %3 · SR %4")
              .arg(machine, mode_name, FormatHex4(config.charsetOrBitmapAddress), FormatHex4(config.screenRamAddress))
        : QStringLiteral("%1 · %2 · CS %3 · SR %4")
              .arg(machine, mode_name, FormatHex4(config.charsetOrBitmapAddress), FormatHex4(config.screenRamAddress));
    _hardwarePillLabel->setText(summary);

    const QString tooltip = tr(
        "%1 (VIC Bank %2%3)\n"
        "$D011=%4 · $D016=%5 · $D018=%6\n"
        "BG $D021=%7 · MC1 $D022=%8 · MC2 $D023=%9 · BG3 $D024=%10")
                                .arg(machine)
                                .arg(info.vicBank)
                                .arg(info.isSeuck ? tr(", SEUCK") : QString())
                                .arg(FormatHex2(vic[0x11U]), FormatHex2(vic[0x16U]), FormatHex2(vic[0x18U]))
                                .arg(FormatHex2(vic[0x21U] & 0x0FU), FormatHex2(vic[0x22U] & 0x0FU),
                                    FormatHex2(vic[0x23U] & 0x0FU), FormatHex2(vic[0x24U] & 0x0FU));
    _hardwarePillLabel->setToolTip(tooltip);
}

void ImportVICEDialog::refreshMemoryMapBarPins()
{
    if (_memoryMapBar == nullptr) {
        return;
    }
    _memoryMapBar->setAllowUnaligned(_allowUnaligned);
    if (!_validVICEFile || !_session.snapshot()) {
        _memoryMapBar->setPins({ });
        return;
    }

    const vchar64::vice::ViceRipConfig& config = _session.config();
    _memoryMapBar->setBitmapMode(config.pictureRipMode);
    const ViceMemoryMapBar::PinKind active_pin = activePinForCurrentStage();
    std::vector<ViceMemoryMapBar::MemoryPin> pins;

    pins.push_back(ViceMemoryMapBar::MemoryPin {
        ViceMemoryMapBar::PinKind::kCharset,
        config.charsetOrBitmapAddress,
        config.pictureRipMode ? 8000 : 2048,
        true,
        active_pin == ViceMemoryMapBar::PinKind::kCharset,
    });
    pins.push_back(ViceMemoryMapBar::MemoryPin {
        ViceMemoryMapBar::PinKind::kScreenRam,
        config.screenRamAddress,
        1000,
        true,
        active_pin == ViceMemoryMapBar::PinKind::kScreenRam,
    });
    if (!config.pictureRipMode && config.tilesetMode == vchar64::vice::ViceTilesetMode::kTileTable && config.customTileTableOverride.empty()) {
        const int tile_table_bytes = config.tileCount * std::max(1, config.tileSize.width()) * std::max(1, config.tileSize.height());
        pins.push_back(ViceMemoryMapBar::MemoryPin {
            ViceMemoryMapBar::PinKind::kTileTable,
            config.tileTableAddress,
            tile_table_bytes,
            true,
            active_pin == ViceMemoryMapBar::PinKind::kTileTable,
        });
    }
    if (!config.pictureRipMode && config.mapRamAddress >= 0) {
        const int stride = config.map16BitLE ? 2 : 1;
        const int map_bytes = std::max(1, config.mapSize.width()) * std::max(1, config.mapSize.height()) * stride;
        pins.push_back(ViceMemoryMapBar::MemoryPin {
            ViceMemoryMapBar::PinKind::kMapData,
            static_cast<uint16_t>(config.mapRamAddress),
            map_bytes,
            true,
            active_pin == ViceMemoryMapBar::PinKind::kMapData,
        });
    }

    _memoryMapBar->setActivePin(active_pin);
    _memoryMapBar->setPins(pins);
}

void ImportVICEDialog::refreshRamBankCombo()
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot = _session.snapshot();
    const bool show_banks = _validVICEFile && snapshot && (snapshot->ramBankCount() > 1);
    _ramBankCombo->setVisible(show_banks);
    if (!show_banks) {
        return;
    }

    const QSignalBlocker blocker(_ramBankCombo);
    _ramBankCombo->clear();
    for (int bank = 0; bank < snapshot->ramBankCount(); ++bank) {
        const QString label = snapshot->isRamBankNonEmpty(bank)
            ? tr("Bank %1").arg(bank)
            : tr("Bank %1 (empty)").arg(bank);
        _ramBankCombo->addItem(label, bank);
    }
    const int active_index = _ramBankCombo->findData(_session.config().ramBank);
    _ramBankCombo->setCurrentIndex(std::max(0, active_index));
}

void ImportVICEDialog::refreshMapDuplicateHalfBanner()
{
    _activeDuplicateHalfBanner.reset();
    if (!_validVICEFile || _session.effectiveMapCropRect().has_value()) {
        _duplicateHalfBanner->setVisible(false);
        return;
    }

    const vchar64::vice::ViceRipConfig& config = _session.config();
    if (config.pictureRipMode || config.mapRamAddress < 0) {
        _duplicateHalfBanner->setVisible(false);
        return;
    }

    const std::vector<vchar64::vice::MapDiscovery>& list = _hasPassBMapResults
        ? _lastPassBMapDiscoveries
        : (_lastAnalysisResult.has_value() ? _lastAnalysisResult->mapDiscoveries : _lastPassBMapDiscoveries);

    for (const vchar64::vice::MapDiscovery& discovery : list) {
        if (static_cast<int>(discovery.address) == config.mapRamAddress
            && discovery.width == config.mapSize.width()
            && discovery.height == config.mapSize.height()
            && discovery.isDuplicateHalf
            && discovery.suggestedUniqueCrop.has_value()) {
            _activeDuplicateHalfBanner = discovery;
            const QRect crop = *discovery.suggestedUniqueCrop;
            _duplicateHalfBannerLabel->setText(
                tr("Duplicate half detected at %1 (%2% match) — isolate unique %3x%4 map?")
                    .arg(FormatHex4(discovery.address))
                    .arg(static_cast<int>(discovery.nonDominantMatch * 100.0 + 0.5))
                    .arg(crop.width())
                    .arg(crop.height()));
            _applyDuplicateHalfCropBtn->setText(tr("Crop %1x%2").arg(crop.width()).arg(crop.height()));
            _duplicateHalfBanner->setVisible(true);
            return;
        }
    }
    _duplicateHalfBanner->setVisible(false);
}

void ImportVICEDialog::updateFooterSummaryAndButtons()
{
    const State* const preview_state = _session.previewState();
    const vchar64::vice::ViceRipConfig& config = _session.config();
    const bool is_bitmap = config.pictureRipMode;
    const bool is_tile_table = !is_bitmap && (config.tilesetMode != vchar64::vice::ViceTilesetMode::kStandard1x1);
    const bool has_materials = !is_bitmap && (config.charMaterialsRamAddress >= 0);
    if (_activeState.isNull()) {
        _targetCurrentProjectRadio->setEnabled(false);
        if (_targetCurrentProjectRadio->isChecked()) {
            const QSignalBlocker block_new(_targetNewProjectRadio);
            const QSignalBlocker block_cur(_targetCurrentProjectRadio);
            _targetNewProjectRadio->setChecked(true);
        }
    }
    const bool is_current_project = (selectedTarget() == ViceImportTarget::kCurrentProject);

    const std::optional<QRect> effective_crop = _session.effectiveMapCropRect();
    const QSize full_map_size = (preview_state != nullptr) ? preview_state->getMapSize() : config.mapSize;
    const QSize effective_map_size = effective_crop.has_value() ? effective_crop->size() : full_map_size;
    const QString map_dim_text = QStringLiteral("%1x%2").arg(effective_map_size.width()).arg(effective_map_size.height());
    const QString plan_map_dim_text = effective_crop.has_value()
        ? tr("%1 (cropped from %2x%3)").arg(map_dim_text).arg(full_map_size.width()).arg(full_map_size.height())
        : map_dim_text;

    const std::vector<uint16_t> extra_charsets = _session.effectiveExtraCharsetAddresses();
    const int total_charsets = is_bitmap ? 1 : (1 + static_cast<int>(extra_charsets.size()));
    const bool show_charset_merge_mode = is_current_project
        && !is_bitmap
        && (_activeState != nullptr && _activeState->supportsCharsetBanks());

    if (is_bitmap) {
        _footerCharsetCheck->setText(tr("Bitmap (1,000)"));
    } else if (total_charsets > 1) {
        _footerCharsetCheck->setText(tr("Charsets (%1)").arg(total_charsets));
    } else {
        _footerCharsetCheck->setText(tr("Charset"));
    }
    _charsetMergeModeCombo->setVisible(show_charset_merge_mode);
    _footerMapCheck->setText(tr("Map (%1)").arg(map_dim_text));
    _mapMergeModeCombo->setVisible(is_current_project);

    vchar64::ViceMergeCompatibility compat;
    QString capacity_error;
    if (is_current_project && _activeState != nullptr && _validVICEFile && preview_state != nullptr) {
        vchar64::ViceMergeSelection probe;
        probe.importCharset = true;
        probe.charsetMode = static_cast<vchar64::ViceCharsetMergeMode>(_charsetMergeModeCombo->currentData().toInt());
        probe.importTileset = true;
        probe.importMaterials = true;
        probe.importMap = true;
        probe.mapMode = static_cast<vchar64::ViceMapMergeMode>(_mapMergeModeCombo->currentData().toInt());
        probe.importVicColors = true;

        // Build a lightweight metadata-only payload instead of deep-copying
        // charset/map buffers or re-ripping extra banks at 60 Hz during drags.
        vchar64::ViceMergePayload meta_payload;
        meta_payload.isBitmapSource = preview_state->isBitmapMode();
        meta_payload.characterMode = preview_state->characterMode();
        meta_payload.tileProperties = preview_state->getTileProperties();
        compat = vchar64::CheckViceMergeCompatibility(*_activeState, meta_payload);

        const bool show_tileset_in_merge = is_tile_table
            || (!compat.canMergeMap && compat.canMergeMapIfTilesetImported);
        _footerCharsetCheck->setEnabled(compat.canMergeCharset);
        _footerTilesetCheck->setVisible(show_tileset_in_merge);
        _footerTilesetCheck->setEnabled(compat.canMergeTileset && show_tileset_in_merge);
        _footerTilesetCheck->setText(is_tile_table ? tr("Tileset") : tr("Tileset (1x1)"));
        _footerMaterialsCheck->setVisible(has_materials);
        _footerMaterialsCheck->setEnabled(compat.canMergeMaterials && has_materials);
        const bool map_ok = compat.canMergeMap
            || (_footerTilesetCheck->isEnabled() && _footerTilesetCheck->isChecked() && compat.canMergeMapIfTilesetImported);
        _footerMapCheck->setEnabled(map_ok);
        _footerVicColorsCheck->setEnabled(compat.canMergeVicColors);
        _footerVicColorsCheck->setText(compat.vicColorsBgOnly ? tr("BG ($D021)") : tr("Colors"));

        if (_footerCharsetCheck->isEnabled() && _footerCharsetCheck->isChecked()) {
            const vchar64::Result<void> capacity = vchar64::CheckViceMergeBankCapacity(
                *_activeState,
                static_cast<int>(extra_charsets.size()),
                probe);
            if (!capacity.isOk()) {
                capacity_error = capacity.error().detail;
            }
        }
        if (capacity_error.isEmpty() && _footerMapCheck->isEnabled() && _footerMapCheck->isChecked()) {
            const vchar64::Result<void> map_capacity = vchar64::CheckViceMergeMapCapacity(
                *_activeState,
                effective_map_size,
                probe.mapMode);
            if (!map_capacity.isOk()) {
                capacity_error = map_capacity.error().detail;
            }
        }

        const bool show_incompat = !compat.incompatibilityReason.isEmpty()
            && !(!compat.canMergeMap && map_ok);
        QString footer_notice;
        if (!capacity_error.isEmpty()) {
            footer_notice = capacity_error;
        } else if (show_incompat) {
            footer_notice = compat.incompatibilityReason;
        }
        if (!compat.compatibilityWarning.isEmpty()) {
            if (!footer_notice.isEmpty()) {
                footer_notice.append(QLatin1Char(' '));
            }
            footer_notice.append(compat.compatibilityWarning);
        }
        _incompatibilityLabel->setText(footer_notice);
        _incompatibilityLabel->setVisible(!footer_notice.isEmpty());
    } else {
        _footerCharsetCheck->setEnabled(_validVICEFile);
        _footerTilesetCheck->setVisible(is_tile_table);
        _footerTilesetCheck->setEnabled(_validVICEFile && is_tile_table);
        _footerTilesetCheck->setText(tr("Tileset"));
        _footerMaterialsCheck->setVisible(has_materials);
        _footerMaterialsCheck->setEnabled(_validVICEFile && has_materials);
        _footerMapCheck->setEnabled(
            _validVICEFile
            && (!is_bitmap || _footerCharsetCheck->isChecked())
            && (!is_tile_table || _footerTilesetCheck->isChecked()));
        _footerVicColorsCheck->setEnabled(_validVICEFile);
        _footerVicColorsCheck->setText(tr("Colors"));
        _incompatibilityLabel->clear();
        _incompatibilityLabel->setVisible(false);
    }

    _charsetMergeModeCombo->setEnabled(
        show_charset_merge_mode && _footerCharsetCheck->isEnabled() && _footerCharsetCheck->isChecked());
    _mapMergeModeCombo->setEnabled(_footerMapCheck->isEnabled() && _footerMapCheck->isChecked());
    _importBtn->setText(is_current_project ? tr("Import into Project") : tr("Import as New Project"));

    if (!_validVICEFile || preview_state == nullptr) {
        _actionPlanLabel->setText(tr("Plan: Open a valid VICE snapshot (.vsf) to import."));
        _importBtn->setEnabled(false);
        return;
    }

    const bool want_charset = _footerCharsetCheck->isEnabled() && _footerCharsetCheck->isChecked();
    const bool want_tileset = _footerTilesetCheck->isEnabled() && _footerTilesetCheck->isChecked();
    const bool want_materials = _footerMaterialsCheck->isEnabled() && _footerMaterialsCheck->isChecked();
    const bool want_map = _footerMapCheck->isEnabled() && _footerMapCheck->isChecked();
    const bool want_vic_colors = _footerVicColorsCheck->isEnabled() && _footerVicColorsCheck->isChecked();

    QStringList items;
    if (!is_current_project) {
        if (want_charset) {
            if (is_bitmap) {
                items.append(tr("Bitmap"));
            } else if (total_charsets > 1) {
                items.append(tr("%1 Charset Banks").arg(total_charsets));
            } else {
                items.append(tr("Charset"));
            }
        }
        if (want_tileset) {
            const State::TileProperties tile_properties = preview_state->getTileProperties();
            items.append(tr("Tileset (%1x %2x%3)").arg(preview_state->maxTiles()).arg(tile_properties.size.width()).arg(tile_properties.size.height()));
        }
        if (want_materials) {
            items.append(tr("Materials"));
        }
        if (want_map) {
            items.append(tr("Map (%1)").arg(plan_map_dim_text));
        }
        if (want_vic_colors) {
            items.append(tr("VIC Colors"));
        }
        if (items.isEmpty()) {
            _actionPlanLabel->setText(tr("Plan: Select at least one asset to create a new project."));
            _importBtn->setEnabled(false);
        } else {
            _actionPlanLabel->setText(tr("Plan: Create new project with %1.").arg(items.join(QStringLiteral(", "))));
            _importBtn->setEnabled(true);
        }
        return;
    }

    const vchar64::ViceCharsetMergeMode charset_mode = static_cast<vchar64::ViceCharsetMergeMode>(_charsetMergeModeCombo->currentData().toInt());
    const bool adds_primary_bank = want_charset && (charset_mode == vchar64::ViceCharsetMergeMode::kAddNewBank);
    if (want_charset) {
        if (adds_primary_bank) {
            items.append(total_charsets > 1
                    ? tr("add %1 Charset Banks").arg(total_charsets)
                    : tr("add new Charset Bank"));
        } else if (!extra_charsets.empty()) {
            items.append(tr("replace Charset + add %1 Bank(s)").arg(extra_charsets.size()));
        } else {
            items.append(tr("replace Charset"));
        }
    }
    if (want_tileset) {
        const State::TileProperties tile_properties = preview_state->getTileProperties();
        items.append(tr("replace Tileset (%1x %2x%3)").arg(preview_state->maxTiles()).arg(tile_properties.size.width()).arg(tile_properties.size.height()));
    }
    if (want_materials) {
        items.append(tr("replace Materials"));
    }
    if (want_map) {
        const vchar64::ViceMapMergeMode mode = static_cast<vchar64::ViceMapMergeMode>(_mapMergeModeCombo->currentData().toInt());
        if (adds_primary_bank) {
            items.append(mode == vchar64::ViceMapMergeMode::kReplaceActiveMap
                    ? tr("replace active map (%1, bound to new bank)").arg(plan_map_dim_text)
                    : tr("add %1 map tab (bound to new bank)").arg(plan_map_dim_text));
        } else {
            items.append(mode == vchar64::ViceMapMergeMode::kReplaceActiveMap
                    ? tr("replace active map (%1)").arg(plan_map_dim_text)
                    : tr("add %1 map tab").arg(plan_map_dim_text));
        }
    }
    if (want_vic_colors) {
        items.append(compat.vicColorsBgOnly ? tr("update $D021") : tr("update VIC colors"));
    }

    if (!capacity_error.isEmpty()) {
        _actionPlanLabel->setText(tr("Plan: %1").arg(capacity_error));
        _importBtn->setEnabled(false);
        return;
    }
    if (items.isEmpty()) {
        _actionPlanLabel->setText(tr("Plan: Select at least one compatible asset to merge."));
        _importBtn->setEnabled(false);
        return;
    }
    const QString doc_name = QStringLiteral("\"%1\"").arg(_activeDocumentTitle.isEmpty() ? tr("(untitled)") : _activeDocumentTitle);
    _actionPlanLabel->setText(tr("Plan: %1 into %2 (1 Undo step).").arg(items.join(QStringLiteral(", ")), doc_name));
    _importBtn->setEnabled(true);
}

void ImportVICEDialog::cancelAllAnalysis()
{
    _scanCoordinator.cancelAll();
    _pendingPassBMapScanAfterPassA = false;
}

void ImportVICEDialog::cancelPassBMapAnalysis()
{
    _scanCoordinator.cancelPassBMap();
    _pendingPassBMapScanAfterPassA = false;
}

void ImportVICEDialog::restorePassAMapDiscoveries()
{
    const bool had_pass_b = _hasPassBMapResults || _scanCoordinator.isPassBMapInFlight();
    cancelPassBMapAnalysis();
    _hasPassBMapResults = false;
    _lastPassBMapDiscoveries.clear();
    if (!had_pass_b) {
        return;
    }
    if (_lastAnalysisResult.has_value()) {
        _inspectorPanel->setMapDiscoveries(_lastAnalysisResult->mapDiscoveries, true);
        if (!_scanCoordinator.isPassAInFlight() && !_scanCoordinator.isPassBTilesetInFlight()) {
            _inspectorPanel->setScanning(false);
        }
        requestInspectorThumbnailRefresh();
    }
    refreshMapDuplicateHalfBanner();
}

void ImportVICEDialog::startPassAAnalysis()
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot> snapshot = _session.snapshot();
    if (!_validVICEFile || !snapshot) {
        return;
    }

    cancelAllAnalysis();
    const int ram_bank = _session.config().ramBank;
    _hasPassBMapResults = false;
    _lastPassBTilesets.clear();
    _lastPassBMapDiscoveries.clear();
    _lastAnalysisResult.reset();
    _memoryMapBar->clearPageMap();
    _inspectorPanel->clearAnalysis();
    refreshMapDuplicateHalfBanner();

    const vchar64::vice::ActiveVicSummary active_vic = vchar64::vice::BuildActiveVicSummary(*snapshot);
    _inspectorPanel->setActiveVicSummary(active_vic, snapshot->info().isC128, ram_bank);
    _inspectorPanel->setScanning(true, tr("Scanning 64 KiB RAM..."));
    _scanCoordinator.startPassA(snapshot, ram_bank);
}

void ImportVICEDialog::startPassBTilesetScan()
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot> snapshot = _session.snapshot();
    if (!_validVICEFile || !snapshot) {
        return;
    }

    const vchar64::vice::ViceRipConfig config = _session.config();
    const int ram_bank = config.ramBank;
    const uint16_t charset_address = config.charsetOrBitmapAddress;
    const uint16_t screen_address = config.screenRamAddress;
    const bool is_multicolor = (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
    const bool is_ecm = (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR));

    std::vector<vchar64::vice::MapDiscovery> paired_maps = _hasPassBMapResults
        ? _lastPassBMapDiscoveries
        : (_lastAnalysisResult.has_value() ? _lastAnalysisResult->mapDiscoveries : std::vector<vchar64::vice::MapDiscovery> { });

    std::vector<std::pair<int, int>> excludes;
    if (_lastAnalysisResult.has_value() && _lastAnalysisResult->ramBank == ram_bank) {
        for (const vchar64::vice::CharsetDiscovery& charset : _lastAnalysisResult->charsets) {
            excludes.emplace_back(static_cast<int>(charset.address), 2048);
        }
    }

    _inspectorPanel->setScanning(true, tr("Scanning tilesets..."));
    _scanCoordinator.startPassBTileset(
        snapshot,
        ram_bank,
        charset_address,
        screen_address,
        is_multicolor,
        std::move(paired_maps),
        std::move(excludes),
        is_ecm);
}

void ImportVICEDialog::startPassBMapScan()
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot> snapshot = _session.snapshot();
    if (!_validVICEFile || !snapshot) {
        return;
    }

    const vchar64::vice::ViceRipConfig config = _session.config();
    const int ram_bank = config.ramBank;
    const int max_tile_index = std::max(0, vchar64::vice::EffectiveMaxTilesForConfig(config) - 1);

    std::vector<std::pair<int, int>> excludes;
    excludes.emplace_back(static_cast<int>(config.charsetOrBitmapAddress), config.pictureRipMode ? 8000 : 2048);
    if (config.tilesetMode == vchar64::vice::ViceTilesetMode::kTileTable && config.customTileTableOverride.empty()) {
        const int tile_table_bytes = config.tileCount * std::max(1, config.tileSize.width()) * std::max(1, config.tileSize.height());
        excludes.emplace_back(static_cast<int>(config.tileTableAddress), tile_table_bytes);
    }
    if (_lastAnalysisResult.has_value() && _lastAnalysisResult->ramBank == ram_bank) {
        for (const vchar64::vice::CharsetDiscovery& charset : _lastAnalysisResult->charsets) {
            excludes.emplace_back(static_cast<int>(charset.address), 2048);
        }
    }

    _pendingPassBMapScanAfterPassA = false;
    _inspectorPanel->setScanning(true, tr("Scanning maps..."));
    _scanCoordinator.startPassBMap(snapshot, config, max_tile_index, std::move(excludes));
}

void ImportVICEDialog::onPassAAnalysisFinished(const vchar64::vice::ViceAnalysisResult& analysis)
{
    if (!_validVICEFile || !_session.snapshot()) {
        return;
    }

    _lastAnalysisResult = analysis;
    _memoryMapBar->setPageMap(_lastAnalysisResult->pageMap);
    _inspectorPanel->setAnalysisResult(*_lastAnalysisResult);

    const bool run_deferred_pass_b_map = _pendingPassBMapScanAfterPassA;
    _pendingPassBMapScanAfterPassA = false;
    if (run_deferred_pass_b_map) {
        const vchar64::vice::ViceRipConfig& active_config = _session.config();
        if (active_config.tilesetMode != vchar64::vice::ViceTilesetMode::kStandard1x1
            && !active_config.pictureRipMode
            && active_config.customTileTableOverride.empty()) {
            startPassBMapScan();
        }
    }

    if (_hasPassBMapResults) {
        _inspectorPanel->setMapDiscoveries(_lastPassBMapDiscoveries, false);
    }
    if (_scanCoordinator.isPassBMapInFlight()) {
        _inspectorPanel->setScanning(true, tr("Scanning maps..."));
    } else if (_scanCoordinator.isPassBTilesetInFlight()) {
        _inspectorPanel->setScanning(true, tr("Scanning tilesets..."));
    }

    requestInspectorThumbnailRefresh();
    refreshMapDuplicateHalfBanner();
}

void ImportVICEDialog::onPassBTilesetScanFinished(const vchar64::vice::ViceTilesetScanResult& scan_result)
{
    if (!_validVICEFile || !_session.snapshot()) {
        return;
    }

    _lastPassBTilesets = scan_result.tilesets;
    _inspectorPanel->setTilesetDiscoveries(_lastPassBTilesets);
    if (!_scanCoordinator.isPassAInFlight() && !_scanCoordinator.isPassBMapInFlight()) {
        _inspectorPanel->setScanning(false);
    }
    requestInspectorThumbnailRefresh();
}

void ImportVICEDialog::onPassBMapScanFinished(const vchar64::vice::ViceMapScanResult& scan_result)
{
    if (!_validVICEFile || !_session.snapshot()) {
        return;
    }

    _hasPassBMapResults = true;
    _lastPassBMapDiscoveries = scan_result.mapDiscoveries;
    _inspectorPanel->setMapDiscoveries(_lastPassBMapDiscoveries, false);
    if (!_scanCoordinator.isPassAInFlight() && !_scanCoordinator.isPassBTilesetInFlight()) {
        _inspectorPanel->setScanning(false);
    }
    requestInspectorThumbnailRefresh();
    refreshMapDuplicateHalfBanner();
}

ViceMemoryMapBar::PinKind ImportVICEDialog::activePinForCurrentStage() const noexcept
{
    const vchar64::vice::ViceRipConfig& config = _session.config();
    switch (_activeStage) {
    case ViceViewportToolbar::StageKind::kCharset:
        return _focusedCharsetStagePin;
    case ViceViewportToolbar::StageKind::kTileset:
        if (config.tilesetMode == vchar64::vice::ViceTilesetMode::kTileTable && !config.pictureRipMode) {
            return ViceMemoryMapBar::PinKind::kTileTable;
        }
        return (config.tilesetMode == vchar64::vice::ViceTilesetMode::kFormulaic && !config.pictureRipMode)
            ? ViceMemoryMapBar::PinKind::kCharset
            : ViceMemoryMapBar::PinKind::kScreenRam;
    case ViceViewportToolbar::StageKind::kMap:
        return (config.mapRamAddress >= 0)
            ? ViceMemoryMapBar::PinKind::kMapData
            : ViceMemoryMapBar::PinKind::kScreenRam;
    case ViceViewportToolbar::StageKind::kBitmap:
        return ViceMemoryMapBar::PinKind::kCharset;
    }
    return ViceMemoryMapBar::PinKind::kCharset;
}

vchar64::vice::ViceRipRecipe ImportVICEDialog::captureCurrentRecipe() const
{
    vchar64::vice::ViceRipRecipe recipe;
    recipe.config = _session.config();
    recipe.paletteOverrides = _session.paletteOverrides();
    return recipe;
}

void ImportVICEDialog::applyRecipe(const vchar64::vice::ViceRipRecipe& recipe, bool record_undo)
{
    const std::optional<vchar64::vice::ViceRipRecipe> before = record_undo
        ? std::optional<vchar64::vice::ViceRipRecipe>(captureCurrentRecipe())
        : std::nullopt;

    const int prev_bank = _session.config().ramBank;
    vchar64::vice::ViceRipConfig config = recipe.config;
    if (!config.pictureRipMode) {
        ExitBitmapModeToText(config);
    }
    if (const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot = _session.snapshot()) {
        config.ramBank = std::clamp(config.ramBank, 0, std::max(0, snapshot->ramBankCount() - 1));
    }

    _allowUnaligned = vchar64::vice::RecipeRequiresUnalignedAddresses(config);

    {
        const QSignalBlocker tileset_blocker(_footerTilesetCheck);
        const QSignalBlocker materials_blocker(_footerMaterialsCheck);
        _footerTilesetCheck->setChecked(!config.pictureRipMode && config.tilesetMode != vchar64::vice::ViceTilesetMode::kStandard1x1);
        _footerMaterialsCheck->setChecked(!config.pictureRipMode && (config.charMaterialsRamAddress >= 0));
    }

    const std::optional<QRect> target_crop = config.mapCropRect;
    config.mapCropRect.reset();
    _session.setPaletteOverrides(recipe.paletteOverrides);
    _session.setConfig(config);
    if (target_crop.has_value()) {
        config.mapCropRect = target_crop;
        _session.setConfig(config);
    }

    if (config.pictureRipMode) {
        setActiveStage(ViceViewportToolbar::StageKind::kBitmap, false);
    } else if (config.mapRamAddress >= 0) {
        setActiveStage(ViceViewportToolbar::StageKind::kMap, false);
    } else if (config.tilesetMode != vchar64::vice::ViceTilesetMode::kStandard1x1) {
        setActiveStage(ViceViewportToolbar::StageKind::kTileset, false);
    } else {
        setActiveStage(ViceViewportToolbar::StageKind::kCharset, false);
    }

    _pendingUiRefresh = true;
    flushPendingSync();
    refreshRamBankCombo();

    if (before.has_value()) {
        commitUndoAutoApplyIfChanged(*before);
    }

    if (_validVICEFile && _session.snapshot()) {
        const bool bank_changed = (prev_bank != _session.config().ramBank);
        const bool wants_pass_b_map = (config.tilesetMode != vchar64::vice::ViceTilesetMode::kStandard1x1
            && !config.pictureRipMode
            && config.customTileTableOverride.empty());
        if (bank_changed) {
            startPassAAnalysis();
            if (wants_pass_b_map) {
                _pendingPassBMapScanAfterPassA = true;
            }
        } else if (wants_pass_b_map) {
            startPassBMapScan();
        } else {
            restorePassAMapDiscoveries();
        }
    }
}

void ImportVICEDialog::commitUndoAutoApplyIfChanged(const vchar64::vice::ViceRipRecipe& before_recipe)
{
    if (captureCurrentRecipe() == before_recipe) {
        return;
    }
    _undoAutoApplyRecipe = before_recipe;
    _inspectorPanel->setCanUndoAutoApply(true);
}

void ImportVICEDialog::applyAddressToPin(
    ViceMemoryMapBar::PinKind kind,
    uint16_t address,
    ConfigSyncMode sync_mode)
{
    if (!_validVICEFile) {
        return;
    }
    vchar64::vice::ViceRipConfig config = _session.config();
    const int raw_address = static_cast<int>(address);

    switch (kind) {
    case ViceMemoryMapBar::PinKind::kCharset:
        if (_allowUnaligned) {
            config.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(raw_address, 0, 0xFFFF));
        } else if (config.pictureRipMode) {
            config.charsetOrBitmapAddress = static_cast<uint16_t>(
                AlignAddressDown(raw_address, 0x2000, kMaxBitmapOffset));
        } else {
            config.charsetOrBitmapAddress = static_cast<uint16_t>(
                AlignAddressDown(raw_address, 2048, kMaxCharsetOffset));
        }
        _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kCharset;
        break;
    case ViceMemoryMapBar::PinKind::kScreenRam:
        config.screenRamAddress = static_cast<uint16_t>(
            _allowUnaligned ? std::clamp(raw_address, 0, 0xFFFF) : AlignAddressDown(raw_address, 1024, kMaxScreenRamOffset));
        _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kScreenRam;
        break;
    case ViceMemoryMapBar::PinKind::kTileTable:
        ExitBitmapModeToText(config);
        ClearExtractedTileOverrides(config);
        config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
        config.tileTableAddress = address;
        if (config.mapRamAddress < 0) {
            config.mapSize = LiveScreenMapDimensions(config);
        }
        break;
    case ViceMemoryMapBar::PinKind::kMapData:
        ExitBitmapModeToText(config);
        ClearExtractedTileOverrides(config);
        config.mapRamAddress = raw_address;
        if (_session.config().mapRamAddress < 0) {
            config.mapSize = _inspectorPanel->rememberedCustomMapSize();
        }
        break;
    }

    applyConfigChange(config, sync_mode);
}

void ImportVICEDialog::applyMapDiscovery(
    const vchar64::vice::MapDiscovery& discovery,
    std::optional<QRect> crop)
{
    if (!_validVICEFile) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before = captureCurrentRecipe();
    vchar64::vice::ViceRipConfig config = _session.config();
    ExitBitmapModeToText(config);
    ClearExtractedTileOverrides(config);
    config.mapRamAddress = static_cast<int32_t>(discovery.address);
    config.mapSize = QSize(
        std::clamp(discovery.width, 1, kMaxUiMapDim),
        std::clamp(discovery.height, 1, kMaxUiMapDim));
    if (discovery.layoutInferred) {
        config.mapLayout = discovery.suggestedLayout;
    }
    config.map16BitLE = discovery.is16BitLE;
    // Clear mapCropRect first while updating map identity so ViceRipSession::setConfig()'s
    // stale-crop guard does not wipe an intentionally supplied crop with identical bounds.
    config.mapCropRect.reset();
    _session.setConfig(config);
    config.mapCropRect = crop;
    setActiveStage(ViceViewportToolbar::StageKind::kMap, false);
    applyConfigChange(config);
    commitUndoAutoApplyIfChanged(before);
}

QString ImportVICEDialog::defaultSnapshotAssetPrefix() const
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot = _session.snapshot();
    if (snapshot && snapshot->isLiveCapture()) {
        return tr("VICE Live");
    }
    return QFileInfo(_filepath).baseName();
}

vchar64::Result<void> ImportVICEDialog::finalizeAcceptedResult()
{
    _finalizedImportedState.reset();
    _finalizedMergePayload = vchar64::ViceMergePayload { };
    _finalizedMergeSelection = vchar64::ViceMergeSelection { };

    if (!_validVICEFile || _session.previewState() == nullptr) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidDimensions,
            tr("No synchronized VICE snapshot preview is available to import."));
    }

    const QString default_map_name = defaultSnapshotAssetPrefix();

    vchar64::ViceMergeSelection selection;
    selection.importCharset = _footerCharsetCheck->isEnabled() && _footerCharsetCheck->isChecked();
    selection.charsetMode = static_cast<vchar64::ViceCharsetMergeMode>(_charsetMergeModeCombo->currentData().toInt());
    selection.importTileset = _footerTilesetCheck->isEnabled() && _footerTilesetCheck->isChecked();
    selection.importMaterials = _footerMaterialsCheck->isEnabled() && _footerMaterialsCheck->isChecked();
    selection.importMap = _footerMapCheck->isEnabled() && _footerMapCheck->isChecked();
    selection.mapMode = static_cast<vchar64::ViceMapMergeMode>(_mapMergeModeCombo->currentData().toInt());
    selection.newMapName = default_map_name;
    selection.importVicColors = _footerVicColorsCheck->isEnabled() && _footerVicColorsCheck->isChecked();

    if (selectedTarget() == ViceImportTarget::kNewProject) {
        vchar64::Result<std::unique_ptr<State>> finalized = _session.buildFinalizedNewProjectState(selection);
        if (!finalized.isOk()) {
            return vchar64::Result<void>::err(finalized.error().code, finalized.error().detail);
        }
        _finalizedImportedState = std::move(finalized.value());
        return vchar64::Result<void>::ok();
    }

    if (_activeState.isNull()) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::InvalidDimensions,
            tr("The target document is no longer open."));
    }

    vchar64::ViceMergePayload staged_payload = _session.buildFinalizedMergePayload(selection, default_map_name);
    if (selection.importCharset) {
        const vchar64::Result<void> bank_capacity = vchar64::CheckViceMergeBankCapacity(
            *_activeState,
            staged_payload,
            selection);
        if (!bank_capacity.isOk()) {
            return bank_capacity;
        }
    }
    if (selection.importMap) {
        const vchar64::Result<void> map_capacity = vchar64::CheckViceMergeMapCapacity(
            *_activeState,
            staged_payload.mapSize,
            selection.mapMode);
        if (!map_capacity.isOk()) {
            return map_capacity;
        }
    }
    _finalizedMergePayload = std::move(staged_payload);
    _finalizedMergeSelection = std::move(selection);
    return vchar64::Result<void>::ok();
}

void ImportVICEDialog::onBrowseClicked()
{
    const QString dir = Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Snapshot);
    const QString picked = QFileDialog::getOpenFileName(
        this,
        tr("Select VICE Snapshot"),
        dir,
        tr("VICE snapshot files (*.vsf);;All files (*)"));
    if (!picked.isEmpty()) {
        setFilepath(picked);
    }
}

void ImportVICEDialog::onFilepathEditingFinished()
{
    const QString edited = _filepathEdit->text().trimmed();
    if (!edited.isEmpty()) {
        setFilepath(edited);
    }
}

void ImportVICEDialog::onRamBankChanged(int index)
{
    if (!_validVICEFile || !_session.snapshot() || index < 0) {
        return;
    }
    const int bank_index = _ramBankCombo->itemData(index).toInt();
    vchar64::vice::ViceRipConfig config = _session.config();
    if (config.ramBank == bank_index) {
        return;
    }
    config.ramBank = bank_index;
    const bool had_extracted_overrides = !config.customTileTableOverride.empty()
        || !config.customMapCellsOverride.empty()
        || !config.customMapColorsOverride.empty();
    ClearExtractedTileOverrides(config);
    if (had_extracted_overrides && config.mapRamAddress < 0) {
        config.mapSize = LiveScreenMapDimensions(config);
    }
    _undoAutoApplyRecipe.reset();
    _inspectorPanel->setCanUndoAutoApply(false);
    applyConfigChange(config);
    startPassAAnalysis();
    if (config.tilesetMode != vchar64::vice::ViceTilesetMode::kStandard1x1 && !config.pictureRipMode) {
        _pendingPassBMapScanAfterPassA = true;
    }
}

void ImportVICEDialog::onAllowUnalignedToggled(bool checked)
{
    _allowUnaligned = checked;
    vchar64::vice::ViceRipConfig config = _session.config();
    if (!checked) {
        config.charsetOrBitmapAddress = static_cast<uint16_t>(
            config.pictureRipMode
                ? AlignAddressDown(static_cast<int>(config.charsetOrBitmapAddress), 0x2000, kMaxBitmapOffset)
                : AlignAddressDown(static_cast<int>(config.charsetOrBitmapAddress), 2048, kMaxCharsetOffset));
        config.screenRamAddress = static_cast<uint16_t>(
            AlignAddressDown(static_cast<int>(config.screenRamAddress), 1024, kMaxScreenRamOffset));
        _session.setConfig(config);
    }
    _pendingUiRefresh = true;
    flushPendingSync();
}

void ImportVICEDialog::onGridToggled(bool checked)
{
    _viewportToolbar->setGridVisible(checked);
    for (ViceViewportCanvas* const canvas : { _charsetCanvas, _screenCanvas, _tilesetCanvas, _tilesetSplitMapCanvas, _mapCanvas, _bitmapCanvas }) {
        if (canvas != nullptr) {
            canvas->setGridVisible(checked);
        }
    }
}

void ImportVICEDialog::onCrtPreviewToggled(bool checked)
{
    _viewportToolbar->setCrtPreviewEnabled(checked);
    for (ViceViewportCanvas* const canvas : { _charsetCanvas, _screenCanvas, _tilesetCanvas, _tilesetSplitMapCanvas, _mapCanvas, _bitmapCanvas }) {
        if (canvas != nullptr) {
            canvas->setCrtPreviewEnabled(checked);
        }
    }
}

void ImportVICEDialog::onColorSwatchClicked(int swatch_slot)
{
    if (!_validVICEFile || !_session.snapshot()) {
        return;
    }
    const std::array<uint8_t, 64> vic = _session.effectiveVicRegisters();
    vchar64::vice::VicePaletteOverrides overrides = _session.paletteOverrides();

    int current_color = 0;
    if (swatch_slot == static_cast<int>(ViceInspectorPanel::SwatchSlot::kFg)) {
        current_color = static_cast<int>(vchar64::vice::EffectiveGlobalForeground(overrides));
    } else {
        const int register_index = std::clamp(swatch_slot, 0, 3);
        current_color = static_cast<int>(vic[static_cast<size_t>(0x21 + register_index)] & 0x0FU);
    }

    SelectColorDialog color_dialog(this);
    color_dialog.setCurrentColor(current_color);
    if (color_dialog.exec() != QDialog::Accepted) {
        return;
    }
    const uint8_t picked = static_cast<uint8_t>(std::clamp(color_dialog.getSelectedColor(), 0, 15));
    if (swatch_slot == static_cast<int>(ViceInspectorPanel::SwatchSlot::kFg)) {
        overrides.globalForeground = picked;
    } else {
        std::array<uint8_t, 4> bg {
            static_cast<uint8_t>(vic[0x21U] & 0x0FU),
            static_cast<uint8_t>(vic[0x22U] & 0x0FU),
            static_cast<uint8_t>(vic[0x23U] & 0x0FU),
            static_cast<uint8_t>(vic[0x24U] & 0x0FU),
        };
        bg[static_cast<size_t>(std::clamp(swatch_slot, 0, 3))] = picked;
        overrides.vicBgColors = bg;
    }
    _session.setPaletteOverrides(overrides);
    _pendingUiRefresh = true;
    flushPendingSync();
}

void ImportVICEDialog::onResetColorsClicked()
{
    if (!_validVICEFile) {
        return;
    }
    _session.setPaletteOverrides(vchar64::vice::VicePaletteOverrides { });
    _pendingUiRefresh = true;
    flushPendingSync();
}

void ImportVICEDialog::onResetToVicClicked()
{
    if (!_validVICEFile || !_session.snapshot()) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before = captureCurrentRecipe();
    applyDetectedVicDefaults(_session.config().ramBank);
    restorePassAMapDiscoveries();
    commitUndoAutoApplyIfChanged(before);
}

void ImportVICEDialog::onTargetRadioChanged()
{
    updateFooterSummaryAndButtons();
}

void ImportVICEDialog::onLoadNamedPreset(const QString& preset_name)
{
    if (!_validVICEFile || preset_name.isEmpty()) {
        return;
    }
    const QByteArray payload = Preferences::getInstance().getViceRipPreset(preset_name);
    if (payload.isEmpty()) {
        return;
    }
    const vchar64::Result<vchar64::vice::ViceRipRecipe> parsed = vchar64::vice::DeserializeViceRipRecipeJson(payload);
    if (!parsed.isOk()) {
        QMessageBox::warning(this, tr("Preset Error"), parsed.error().detail);
        return;
    }
    applyRecipe(parsed.value(), true);
}

void ImportVICEDialog::onSaveRipPreset()
{
    if (!_validVICEFile) {
        return;
    }
    bool ok = false;
    const QString name = QInputDialog::getText(
        this,
        tr("Save VICE Rip Preset"),
        tr("Preset name:"),
        QLineEdit::Normal,
        QFileInfo(_filepath).baseName(),
        &ok);
    const QString trimmed = name.trimmed();
    if (!ok || trimmed.isEmpty()) {
        return;
    }
    flushPendingSync();
    const QByteArray payload = vchar64::vice::SerializeViceRipRecipeJson(captureCurrentRecipe(), true);
    Preferences::getInstance().saveViceRipPreset(trimmed, payload);
}

void ImportVICEDialog::onImportRecipeClicked()
{
    if (!_validVICEFile) {
        return;
    }
    const QString dir = Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Snapshot);
    const QString picked = QFileDialog::getOpenFileName(
        this,
        tr("Import VICE Rip Recipe"),
        dir,
        tr("VChar64 VICE Recipe (*.vchar64vice.json *.json);;All files (*)"));
    if (picked.isEmpty()) {
        return;
    }
    QString error_message;
    if (!importRecipeFromFile(picked, &error_message)) {
        QMessageBox::warning(this, tr("Recipe Import Error"), error_message);
    }
}

void ImportVICEDialog::onExportRecipeClicked()
{
    if (!_validVICEFile) {
        return;
    }
    const QString dir = Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Snapshot);
    const QString suggested = dir + QLatin1Char('/') + QFileInfo(_filepath).baseName() + QStringLiteral(".vchar64vice.json");
    const QString dest = QFileDialog::getSaveFileName(
        this,
        tr("Export VICE Rip Recipe"),
        suggested,
        tr("VChar64 VICE Recipe (*.vchar64vice.json);;All files (*)"));
    if (dest.isEmpty()) {
        return;
    }
    if (!exportRecipeToFile(dest)) {
        QMessageBox::warning(this, tr("Recipe Export Error"), tr("Could not write recipe to '%1'.").arg(dest));
    }
}

void ImportVICEDialog::onSceneActivated(const vchar64::vice::ViceSceneDiscovery& scene)
{
    if (!_validVICEFile) {
        return;
    }
    if (scene.isLiveVic && scene.recipe.config.charsetOrBitmapAddress == 0x2000U
        && _session.snapshot() && scene.recipe.config == vchar64::vice::ViceRipConfig { }) {
        onResetToVicClicked();
        return;
    }
    applyRecipe(scene.recipe, true);
}

void ImportVICEDialog::onCharsetDiscoveryActivated(const vchar64::vice::CharsetDiscovery& discovery)
{
    if (!_validVICEFile) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before = captureCurrentRecipe();
    vchar64::vice::ViceRipConfig config = _session.config();
    ExitBitmapModeToText(config);
    config.charsetOrBitmapAddress = discovery.address;
    config.characterMode = discovery.suggestedCharacterMode;
    _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kCharset;
    setActiveStage(ViceViewportToolbar::StageKind::kCharset, false);
    applyConfigChange(config);
    commitUndoAutoApplyIfChanged(before);
}

void ImportVICEDialog::onPaletteClusterActivated(const vchar64::vice::VicRegisterCluster& cluster)
{
    if (!_validVICEFile || !_session.snapshot()) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before = captureCurrentRecipe();
    const std::array<uint8_t, 64> vic = _session.effectiveVicRegisters();
    vchar64::vice::VicePaletteOverrides overrides = _session.paletteOverrides();
    if (cluster.hasBgPalette()) {
        std::array<uint8_t, 4> bg_colors {
            static_cast<uint8_t>(vic[0x21U] & 0x0FU),
            static_cast<uint8_t>(vic[0x22U] & 0x0FU),
            static_cast<uint8_t>(vic[0x23U] & 0x0FU),
            static_cast<uint8_t>(vic[0x24U] & 0x0FU),
        };
        if (cluster.d021.has_value()) {
            bg_colors[0] = *cluster.d021;
        }
        if (cluster.d022.has_value()) {
            bg_colors[1] = *cluster.d022;
        }
        if (cluster.d023.has_value()) {
            bg_colors[2] = *cluster.d023;
        }
        if (cluster.d024.has_value()) {
            bg_colors[3] = *cluster.d024;
        }
        overrides.vicBgColors = bg_colors;
    }
    _session.setPaletteOverrides(overrides);

    vchar64::vice::ViceRipConfig config = _session.config();
    if (const std::optional<uint8_t> mode = cluster.resolvedCharacterMode()) {
        if (!State::isBitmapMode(static_cast<State::CharacterMode>(*mode))) {
            ExitBitmapModeToText(config);
            config.characterMode = *mode;
        }
    }
    if (!cluster.hasBgPalette() && cluster.d018.has_value()) {
        const uint8_t fallback_vic_bank = _session.snapshot()->info().vicBank;
        if (const std::optional<uint16_t> charset_address = cluster.resolvedCharsetAddress(fallback_vic_bank)) {
            config.charsetOrBitmapAddress = *charset_address;
        }
        if (const std::optional<uint16_t> screen_address = cluster.resolvedScreenAddress(fallback_vic_bank)) {
            config.screenRamAddress = *screen_address;
        }
    }
    _session.setConfig(config);
    _pendingUiRefresh = true;
    flushPendingSync();
    commitUndoAutoApplyIfChanged(before);
}

void ImportVICEDialog::onTilesetDiscoveryActivated(const vchar64::vice::TilesetDiscovery& discovery)
{
    if (!_validVICEFile) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before = captureCurrentRecipe();
    vchar64::vice::ViceRipConfig config = _session.config();
    ExitBitmapModeToText(config);
    ClearExtractedTileOverrides(config);
    vchar64::vice::ApplyTilesetDiscoveryToConfig(discovery, config);

    if (discovery.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
        if (!discovery.extractedMapCells.empty()) {
            config.mapRamAddress = -1;
            config.mapSize = discovery.extractedMapSize;
            if (discovery.screenOffsetY > 0) {
                config.customMapCellsOverride = discovery.extractedMapCells;
                config.customMapColorsOverride = discovery.extractedMapColors;
            }
            config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
        } else if (config.mapRamAddress < 0) {
            config.mapSize = LiveScreenMapDimensions(config);
        }
    } else if (discovery.sourceKind == vchar64::vice::TilesetSourceKind::kLiveScreenBlocks) {
        config.customTileTableOverride = discovery.extractedTileTable;
        config.customMapCellsOverride = discovery.extractedMapCells;
        config.customMapColorsOverride = discovery.extractedMapColors;
        config.mapRamAddress = -1;
        config.mapSize = discovery.extractedMapSize;
        config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
    } else if (config.mapRamAddress < 0) {
        config.mapSize = LiveScreenMapDimensions(config);
    }

    {
        const QSignalBlocker blocker(_footerTilesetCheck);
        _footerTilesetCheck->setChecked(true);
    }
    setActiveStage(ViceViewportToolbar::StageKind::kTileset, false);
    applyConfigChange(config);
    commitUndoAutoApplyIfChanged(before);

    if (discovery.sourceKind == vchar64::vice::TilesetSourceKind::kRamTileTable
        || discovery.sourceKind == vchar64::vice::TilesetSourceKind::kSeuckBlocks
        || discovery.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
        startPassBMapScan();
    } else {
        restorePassAMapDiscoveries();
    }
}

void ImportVICEDialog::onMapDiscoveryActivated(const vchar64::vice::MapDiscovery& discovery)
{
    applyMapDiscovery(discovery, std::nullopt);
}

void ImportVICEDialog::onMapDuplicateHalfCropActivated(
    const vchar64::vice::MapDiscovery& discovery,
    const QRect& crop)
{
    applyMapDiscovery(discovery, crop);
}

void ImportVICEDialog::onBitmapDiscoveryActivated(const vchar64::vice::BitmapDiscovery& discovery)
{
    if (!_validVICEFile) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before = captureCurrentRecipe();
    vchar64::vice::ViceRipConfig config = _session.config();
    ClearExtractedTileOverrides(config);
    config.pictureRipMode = true;
    config.tilesetMode = vchar64::vice::ViceTilesetMode::kStandard1x1;
    config.mapRamAddress = -1;
    config.mapSize = LiveScreenMapDimensions(config);
    config.charsetOrBitmapAddress = discovery.address;
    config.screenRamAddress = discovery.screenRamAddress;
    config.characterMode = static_cast<uint8_t>(
        discovery.suggestedMulticolor ? State::CHARACTER_MODE_BITMAP_MULTICOLOR : State::CHARACTER_MODE_BITMAP_HIRES);
    {
        const QSignalBlocker blocker(_footerTilesetCheck);
        _footerTilesetCheck->setChecked(false);
    }
    restorePassAMapDiscoveries();
    setActiveStage(ViceViewportToolbar::StageKind::kBitmap, false);
    applyConfigChange(config);
    commitUndoAutoApplyIfChanged(before);
}

void ImportVICEDialog::onUndoAutoApplyRequested()
{
    if (!_undoAutoApplyRecipe.has_value()) {
        return;
    }
    const vchar64::vice::ViceRipRecipe revert = *_undoAutoApplyRecipe;
    _undoAutoApplyRecipe.reset();
    _inspectorPanel->setCanUndoAutoApply(false);
    applyRecipe(revert, false);
}

void ImportVICEDialog::onMemoryMapRegionActivated(
    vchar64::vice::MemoryRegionKind kind,
    uint16_t address)
{
    if (!_validVICEFile) {
        return;
    }
    using vchar64::vice::MemoryRegionKind;
    switch (kind) {
    case MemoryRegionKind::kCharset:
        setActiveStage(ViceViewportToolbar::StageKind::kCharset, true);
        applyAddressToPin(ViceMemoryMapBar::PinKind::kCharset, address, ConfigSyncMode::kImmediate);
        break;
    case MemoryRegionKind::kBitmap: {
        vchar64::vice::ViceRipConfig config = _session.config();
        ClearExtractedTileOverrides(config);
        config.pictureRipMode = true;
        config.tilesetMode = vchar64::vice::ViceTilesetMode::kStandard1x1;
        config.mapRamAddress = -1;
        config.mapSize = LiveScreenMapDimensions(config);
        config.charsetOrBitmapAddress = address;
        if (!State::isBitmapMode(static_cast<State::CharacterMode>(config.characterMode))) {
            config.characterMode = static_cast<uint8_t>(
                _inspectorPanel->isBitmapMulticolorChecked()
                    ? State::CHARACTER_MODE_BITMAP_MULTICOLOR
                    : State::CHARACTER_MODE_BITMAP_HIRES);
        }
        {
            const QSignalBlocker blocker(_footerTilesetCheck);
            _footerTilesetCheck->setChecked(false);
        }
        restorePassAMapDiscoveries();
        setActiveStage(ViceViewportToolbar::StageKind::kBitmap, false);
        applyConfigChange(config);
        break;
    }
    case MemoryRegionKind::kScreenRam:
        setActiveStage(ViceViewportToolbar::StageKind::kCharset, true);
        applyAddressToPin(ViceMemoryMapBar::PinKind::kScreenRam, address, ConfigSyncMode::kImmediate);
        break;
    case MemoryRegionKind::kTileTable: {
        const std::vector<vchar64::vice::TilesetDiscovery>& list = !_lastPassBTilesets.empty()
            ? _lastPassBTilesets
            : (_lastAnalysisResult.has_value() ? _lastAnalysisResult->tilesets : _lastPassBTilesets);
        if (const vchar64::vice::TilesetDiscovery* match = FindMatchingTilesetDiscovery(list, address)) {
            onTilesetDiscoveryActivated(*match);
        } else {
            setActiveStage(ViceViewportToolbar::StageKind::kTileset, false);
            applyAddressToPin(ViceMemoryMapBar::PinKind::kTileTable, address, ConfigSyncMode::kImmediate);
        }
        break;
    }
    case MemoryRegionKind::kMapData: {
        const std::vector<vchar64::vice::MapDiscovery>& list = _hasPassBMapResults
            ? _lastPassBMapDiscoveries
            : (_lastAnalysisResult.has_value() ? _lastAnalysisResult->mapDiscoveries : _lastPassBMapDiscoveries);
        if (const vchar64::vice::MapDiscovery* match = FindMatchingMapDiscovery(list, address)) {
            onMapDiscoveryActivated(*match);
        } else {
            setActiveStage(ViceViewportToolbar::StageKind::kMap, false);
            applyAddressToPin(ViceMemoryMapBar::PinKind::kMapData, address, ConfigSyncMode::kImmediate);
        }
        break;
    }
    case MemoryRegionKind::kEmpty:
    case MemoryRegionKind::kCode6502:
    case MemoryRegionKind::kSpriteData:
    case MemoryRegionKind::kUnknownData:
        applyAddressToPin(activePinForCurrentStage(), address, ConfigSyncMode::kImmediate);
        break;
    }
}

void ImportVICEDialog::onMemoryMapPinClicked(ViceMemoryMapBar::PinKind kind, uint16_t)
{
    switch (kind) {
    case ViceMemoryMapBar::PinKind::kCharset:
    case ViceMemoryMapBar::PinKind::kScreenRam:
        _focusedCharsetStagePin = kind;
        setActiveStage(
            _session.config().pictureRipMode ? ViceViewportToolbar::StageKind::kBitmap : ViceViewportToolbar::StageKind::kCharset,
            false);
        break;
    case ViceMemoryMapBar::PinKind::kTileTable:
        setActiveStage(ViceViewportToolbar::StageKind::kTileset, false);
        break;
    case ViceMemoryMapBar::PinKind::kMapData:
        setActiveStage(ViceViewportToolbar::StageKind::kMap, false);
        break;
    }
}

void ImportVICEDialog::onMemoryMapPinDragged(ViceMemoryMapBar::PinKind kind, uint16_t address)
{
    applyAddressToPin(kind, address, ConfigSyncMode::kCoalesceDrag);
}

void ImportVICEDialog::onMemoryMapPinDragFinished(ViceMemoryMapBar::PinKind kind, uint16_t address)
{
    applyAddressToPin(kind, address, ConfigSyncMode::kImmediate);
}

void ImportVICEDialog::onCharsetCanvasHovered(const QPoint& cell)
{
    if (!_validVICEFile || cell.x() < 0 || cell.y() < 0) {
        _viewportToolbar->setHoverText(tr("Alt+Wheel: scrub RAM"));
        return;
    }
    const int char_index = cell.y() * 16 + cell.x();
    const unsigned int address = (static_cast<unsigned int>(_session.config().charsetOrBitmapAddress) + static_cast<unsigned int>(char_index) * 8U) & 0xFFFFU;
    _viewportToolbar->setHoverText(tr("Char #%1 @ %2").arg(FormatHex2(static_cast<unsigned int>(char_index)), FormatHex4(address)));
}

void ImportVICEDialog::onScreenCanvasHovered(const QPoint& cell)
{
    const State* const preview_state = _session.previewState();
    if (!_validVICEFile || preview_state == nullptr || cell.x() < 0 || cell.y() < 0) {
        _viewportToolbar->setHoverText(tr("Click screen cell to highlight glyph"));
        return;
    }
    const bool force_screen_ram = (_session.config().mapRamAddress < 0);
    const QString text = FormatMapCellHoverText(
        *preview_state, _session.config(), cell, force_screen_ram, /*force_map_label=*/false);
    if (!text.isEmpty()) {
        _viewportToolbar->setHoverText(text);
    }
}

void ImportVICEDialog::onScreenCanvasCellActivated(const QPoint& cell)
{
    const State* const preview_state = _session.previewState();
    if (!_validVICEFile || preview_state == nullptr || cell.x() < 0 || cell.y() < 0) {
        return;
    }
    const QSize map_size = preview_state->getMapSize();
    if (cell.x() >= map_size.width() || cell.y() >= map_size.height()) {
        return;
    }
    const size_t cell_index = static_cast<size_t>(cell.y()) * static_cast<size_t>(map_size.width()) + static_cast<size_t>(cell.x());
    if (cell_index < preview_state->map().size()) {
        const int tile_id = static_cast<int>(preview_state->map()[cell_index]);
        const int char_index = preview_state->isBitmapMode()
            ? tile_id
            : preview_state->getTileCharIndex(tile_id, 0, 0);
        if (char_index < 0 || char_index >= 256) {
            _charsetCanvas->setHighlightedCell(std::nullopt, false);
            if (preview_state->isBitmapMode()) {
                _viewportToolbar->setHoverText(tr("Bitmap cell #%1 (outside 0..255 charset view)").arg(tile_id));
            } else {
                _viewportToolbar->setHoverText(tr("Tile #%1 (outside 0..255 charset view)").arg(tile_id));
            }
            return;
        }
        _charsetCanvas->setHighlightedTileIndex(char_index, true);
        const unsigned int address = (static_cast<unsigned int>(_session.config().charsetOrBitmapAddress) + static_cast<unsigned int>(char_index) * 8U) & 0xFFFFU;
        _viewportToolbar->setHoverText(tr("Char #%1 @ %2").arg(FormatHex2(static_cast<unsigned int>(char_index)), FormatHex4(address)));
    }
}

void ImportVICEDialog::onTilesetCanvasHovered(const QPoint& cell)
{
    const State* const preview_state = _session.previewState();
    if (!_validVICEFile || preview_state == nullptr || cell.x() < 0 || cell.y() < 0) {
        _viewportToolbar->setHoverText(tr("Alt+Wheel: scrub Tile Table RAM"));
        return;
    }
    if (_tilesetCanvas->viewMode() == ViceViewportCanvas::ViewMode::ScreenMap) {
        const QString text = FormatMapCellHoverText(
            *preview_state, _session.config(), cell, /*force_screen_ram=*/false, /*force_map_label=*/false);
        if (!text.isEmpty()) {
            _viewportToolbar->setHoverText(text);
        }
        return;
    }
    const QSize grid = _tilesetCanvas->gridDimensions();
    if (grid.width() <= 0) {
        return;
    }
    const int tile_index = cell.y() * grid.width() + cell.x();
    if (tile_index >= 0 && tile_index < preview_state->maxTiles()) {
        _viewportToolbar->setHoverText(FormatTilesetTileHoverText(_session.config(), tile_index));
    }
}

void ImportVICEDialog::onMapCanvasHovered(const QPoint& cell)
{
    const State* const preview_state = _session.previewState();
    if (!_validVICEFile || preview_state == nullptr || cell.x() < 0 || cell.y() < 0) {
        _viewportToolbar->setHoverText(tr("Click map cell to inspect tile"));
        return;
    }
    const QString text = FormatMapCellHoverText(
        *preview_state, _session.config(), cell, /*force_screen_ram=*/false, /*force_map_label=*/true);
    if (!text.isEmpty()) {
        _viewportToolbar->setHoverText(text);
    }
}

void ImportVICEDialog::onMapCanvasCellActivated(const QPoint& cell)
{
    const State* const preview_state = _session.previewState();
    if (!_validVICEFile || preview_state == nullptr || _session.config().pictureRipMode || cell.x() < 0 || cell.y() < 0) {
        return;
    }
    const QSize map_size = preview_state->getMapSize();
    if (cell.x() >= map_size.width() || cell.y() >= map_size.height()) {
        return;
    }
    const size_t offset = static_cast<size_t>(cell.y()) * static_cast<size_t>(map_size.width()) + static_cast<size_t>(cell.x());
    if (offset < preview_state->map().size()) {
        _mapCanvas->setHighlightedCell(cell, false);
        _viewportToolbar->setInspectedTile(static_cast<int>(preview_state->map()[offset]));
    }
}
