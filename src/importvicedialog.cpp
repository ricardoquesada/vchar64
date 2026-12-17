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
#include <atomic>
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
#include <QFile>
#include <QFileDevice>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIODevice>
#include <QInputDialog>
#include <QLabel>
#include <QLatin1Char>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QRect>
#include <QSaveFile>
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
constexpr int kMaxScreenRamOffset = 0xFC00;
constexpr int kMaxUiMapDim = 1024;
constexpr qint64 kMaxRecipeFileBytes = 1024 * 1024;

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
    const int tw = std::max(1, config.tileSize.width());
    const int th = std::max(1, config.tileSize.height());
    return QSize(std::max(1, 40 / tw), std::max(1, 25 / th));
}

// Normalizes Bitmap character modes back to Text modes when leaving Bitmap mode.
void ExitBitmapModeToText(vchar64::vice::ViceRipConfig& config) noexcept
{
    if (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR)) {
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
    } else if (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES)) {
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
    }
    config.pictureRipMode = false;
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

    for (const vchar64::vice::MapDiscovery& disc : discoveries) {
        const uint32_t start = static_cast<uint32_t>(disc.address);
        const int raw_len = (disc.byteLength > 0) ? disc.byteLength : (disc.width * disc.height);
        const uint32_t end = std::min<uint32_t>(65536U, start + static_cast<uint32_t>(std::max(1, raw_len)));
        if (target >= start && target < end) {
            return &disc;
        }
        if (page_match == nullptr && start < page_end && end > page_start) {
            page_match = &disc;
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
    const vchar64::vice::ViceRipConfig& cfg,
    int tile_index)
{
    const QString tile_hex = tile_index > 0xFF
        ? FormatHex4(static_cast<unsigned int>(tile_index))
        : FormatHex2(static_cast<unsigned int>(tile_index));
    if (cfg.tilesetMode == vchar64::vice::ViceTilesetMode::kFormulaic && !cfg.pictureRipMode) {
        const State::TileProperties props = vchar64::vice::BuildFormulaicTileProperties(cfg);
        const int first_char = State::formulaTileCharIndex(props, tile_index, 0, 0, 256);
        const int last_char = State::formulaTileCharIndex(
            props,
            tile_index,
            std::max(0, props.size.width() - 1),
            std::max(0, props.size.height() - 1),
            256);
        if (first_char >= 0 && last_char >= 0) {
            if (props.layoutMode == State::TILE_LAYOUT_FORMULA_SHEET) {
                return ImportVICEDialog::tr("Tile #%1 · chars %2..%3 (%4-col sheet)")
                    .arg(tile_hex, FormatHex2(static_cast<unsigned int>(first_char)), FormatHex2(static_cast<unsigned int>(last_char)))
                    .arg(props.interleaved);
            }
            if (props.interleaved > 1) {
                return ImportVICEDialog::tr("Tile #%1 · char %2 +%3")
                    .arg(tile_hex, FormatHex2(static_cast<unsigned int>(first_char)))
                    .arg(props.interleaved);
            }
            return ImportVICEDialog::tr("Tile #%1 · chars %2..%3 (linear)")
                .arg(tile_hex, FormatHex2(static_cast<unsigned int>(first_char)), FormatHex2(static_cast<unsigned int>(last_char)));
        }
    }
    if (cfg.tilesetMode == vchar64::vice::ViceTilesetMode::kTileTable && !cfg.pictureRipMode && cfg.customTileTableOverride.empty()) {
        const bool is_planar = (cfg.tileLayout == vchar64::vice::ViceTileLayout::kPlanarRowMajor);
        if (is_planar) {
            const unsigned int ram_addr = (static_cast<unsigned int>(cfg.tileTableAddress) + static_cast<unsigned int>(tile_index)) & 0xFFFFU;
            return ImportVICEDialog::tr("Tile #%1 @ %2 (plane 0)").arg(tile_hex, FormatHex4(ram_addr));
        }
        const unsigned int bytes_per_tile = static_cast<unsigned int>(std::max(1, cfg.tileSize.width()) * std::max(1, cfg.tileSize.height()));
        const unsigned int ram_addr = (static_cast<unsigned int>(cfg.tileTableAddress) + static_cast<unsigned int>(tile_index) * bytes_per_tile) & 0xFFFFU;
        return ImportVICEDialog::tr("Tile #%1 @ %2").arg(tile_hex, FormatHex4(ram_addr));
    }
    return ImportVICEDialog::tr("Tile #%1").arg(tile_hex);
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
    _analysisPool.setMaxThreadCount(1);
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
    _analysisPool.waitForDone();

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

const State* ImportVICEDialog::previewState() const
{
    if (_dragCoalesceTimer.isActive() || _session.hasPendingDirtyStages() || _pendingUiRefresh) {
        const_cast<ImportVICEDialog*>(this)->flushPendingSync();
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
    if (filepath.isEmpty()) {
        return false;
    }
    if (_dragCoalesceTimer.isActive() || _session.hasPendingDirtyStages()) {
        const_cast<ImportVICEDialog*>(this)->flushPendingSync();
    }
    const vchar64::vice::ViceRipRecipe recipe = captureCurrentRecipe();
    const bool compact_json = false;
    const QByteArray payload = vchar64::vice::SerializeViceRipRecipeJson(recipe, compact_json);
    QSaveFile file(filepath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return false;
    }
    const qint64 written = file.write(payload);
    if (written != payload.size() || file.error() != QFileDevice::NoError) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

bool ImportVICEDialog::importRecipeFromFile(const QString& filepath, QString* error_message)
{
    if (filepath.isEmpty()) {
        if (error_message != nullptr) {
            *error_message = tr("Recipe file path is empty.");
        }
        return false;
    }
    QFile file(filepath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error_message != nullptr) {
            *error_message = tr("Could not open recipe file: %1").arg(file.errorString());
        }
        return false;
    }
    if (file.size() > kMaxRecipeFileBytes) {
        if (error_message != nullptr) {
            *error_message = tr("Recipe file exceeds the maximum supported size of 1 MiB (%1 bytes).")
                                 .arg(file.size());
        }
        file.close();
        return false;
    }
    const QByteArray payload = file.readAll();
    const bool read_failed = (file.error() != QFileDevice::NoError);
    const QString read_error = file.errorString();
    file.close();
    if (read_failed) {
        if (error_message != nullptr) {
            *error_message = tr("Could not read recipe file: %1").arg(read_error);
        }
        return false;
    }

    const vchar64::Result<vchar64::vice::ViceRipRecipe> parsed = vchar64::vice::DeserializeViceRipRecipeJson(payload);
    if (!parsed.isOk()) {
        if (error_message != nullptr) {
            *error_message = parsed.error().detail;
        }
        return false;
    }
    const bool record_undo = false;
    applyRecipe(parsed.value(), record_undo);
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
        Preferences::getInstance().setLastViceSnapshotPath(_filepath);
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
    auto* const mm_layout = new QVBoxLayout(_memoryMapPanel);
    mm_layout->setContentsMargins(6, 4, 6, 4);
    mm_layout->setSpacing(3);

    _memoryMapBar = new ViceMemoryMapBar(_memoryMapPanel);
    _memoryMapBar->setObjectName(QStringLiteral("viceMemoryMapBar"));
    mm_layout->addWidget(_memoryMapBar);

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
    mm_layout->addLayout(legend_row);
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
        setActiveStage(ViceViewportToolbar::StageKind::kTileset, false);
        _tilesetCanvas->setHighlightedTileIndex(tile_index, true);
        _viewportToolbar->setHoverText(FormatTilesetTileHoverText(_session.config(), tile_index));
    });

    // Stage Canvases: hover, scrubbing, cell activation, crop.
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
    connect(_bitmapCanvas, &ViceViewportCanvas::addressScrubStepped, this, [this](int delta) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        const int step = _allowUnaligned ? 256 : 0x2000;
        const int max_offset = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
        config.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(static_cast<int>(config.charsetOrBitmapAddress) + delta * step, 0, max_offset));
        applyConfigChange(config);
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

    // Right Context Inspector: Stage 1 (Charset & Screen).
    connect(_inspectorPanel, &ViceInspectorPanel::charsetAddressChanged, this, [this](int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kCharset;
        applyConfigChange(cfg);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::charsetAddressDragged, this, [this](int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kCharset;
        applyConfigChange(cfg, true);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::screenAddressChanged, this, [this](int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.screenRamAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kScreenRam;
        applyConfigChange(cfg);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::screenAddressDragged, this, [this](int address) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.screenRamAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kScreenRam;
        applyConfigChange(cfg, true);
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
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.charsetOrBitmapAddress = static_cast<uint16_t>(bank_base + (cfg.charsetOrBitmapAddress & 0x3FFFU));
        cfg.screenRamAddress = static_cast<uint16_t>(bank_base + (cfg.screenRamAddress & 0x3FFFU));
        applyConfigChange(cfg);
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

    // Right Context Inspector: Stage 2 (Tileset).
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
            {
                const QSignalBlocker blocker(_footerTilesetCheck);
                _footerTilesetCheck->setChecked(true);
            }
        } else if (mode == vchar64::vice::ViceTilesetMode::kTileTable) {
            config.tileTableAddress = static_cast<uint16_t>(std::clamp(_inspectorPanel->rememberedTileTableAddress(), 0, 0xFFFF));
            config.tileSize = _inspectorPanel->rememberedTileSize();
            config.tileCount = _inspectorPanel->rememberedTileCount();
            config.tileLayout = _inspectorPanel->rememberedTileLayout();
            {
                const QSignalBlocker blocker(_footerTilesetCheck);
                _footerTilesetCheck->setChecked(true);
            }
        } else {
            {
                const QSignalBlocker blocker(_footerTilesetCheck);
                _footerTilesetCheck->setChecked(false);
            }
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
        applyConfigChange(config, /*coalesce_drag=*/true);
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

    // Right Context Inspector: Stage 3 (Map).
    connect(_inspectorPanel, &ViceInspectorPanel::scanMapsRequested, this, &ImportVICEDialog::startPassBMapScan);
    connect(_inspectorPanel, &ViceInspectorPanel::mapSourceChanged, this, [this](bool custom_map) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig cfg = _session.config();
        ExitBitmapModeToText(cfg);
        ClearExtractedTileOverrides(cfg);
        if (custom_map) {
            cfg.mapRamAddress = std::clamp(_inspectorPanel->rememberedCustomMapAddress(), 0, 0xFFFF);
            cfg.mapSize = _inspectorPanel->rememberedCustomMapSize();
            cfg.mapLayout = _inspectorPanel->rememberedMapLayout();
            cfg.map16BitLE = _inspectorPanel->isMap16BitChecked();
        } else {
            cfg.mapRamAddress = -1;
            cfg.mapSize = LiveScreenMapDimensions(cfg);
        }
        applyConfigChange(cfg);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::mapAddressChanged, this, [this](int addr) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig cfg = _session.config();
        ClearExtractedTileOverrides(cfg);
        cfg.mapRamAddress = std::clamp(addr, 0, 0xFFFF);
        applyConfigChange(cfg);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::mapAddressDragged, this, [this](int addr) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig cfg = _session.config();
        ClearExtractedTileOverrides(cfg);
        cfg.mapRamAddress = std::clamp(addr, 0, 0xFFFF);
        applyConfigChange(cfg, true);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::mapGeometryChanged, this, [this](QSize map_size, vchar64::vice::ViceMapLayout layout, bool is_16bit) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig cfg = _session.config();
        const bool layout_changed = (cfg.mapLayout != layout);
        ClearExtractedTileOverrides(cfg);
        cfg.mapSize = map_size;
        cfg.mapLayout = layout;
        cfg.map16BitLE = is_16bit;
        applyConfigChange(cfg);
        if (layout_changed && cfg.tilesetMode != vchar64::vice::ViceTilesetMode::kStandard1x1 && !cfg.pictureRipMode && cfg.customTileTableOverride.empty()) {
            startPassBMapScan();
        }
    });
    connect(_inspectorPanel, &ViceInspectorPanel::autoHeightRequested, this, [this]() {
        const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snap = _session.snapshot();
        if (!_validVICEFile || !snap) {
            return;
        }
        vchar64::vice::ViceRipConfig cfg = _session.config();
        if (cfg.mapRamAddress < 0) {
            return;
        }
        const int max_tile = std::max(0, vchar64::vice::EffectiveMaxTilesForConfig(cfg) - 1);
        const int est_h = vchar64::EstimateViceMapHeight(
            snap->ramBankData(cfg.ramBank),
            static_cast<uint16_t>(cfg.mapRamAddress),
            std::max(1, cfg.mapSize.width()),
            max_tile,
            cfg.map16BitLE);
        cfg.mapSize.setHeight(std::clamp(est_h, 1, kMaxUiMapDim));
        applyConfigChange(cfg);
    });

    // Right Context Inspector: Stage 4 (Bitmap).
    connect(_inspectorPanel, &ViceInspectorPanel::bitmapAddressChanged, this, [this](int addr) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.pictureRipMode = true;
        cfg.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(addr, 0, 0xFFFF));
        applyConfigChange(cfg);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::bitmapAddressDragged, this, [this](int addr) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.pictureRipMode = true;
        cfg.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(addr, 0, 0xFFFF));
        applyConfigChange(cfg, true);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::bitmapScreenAddressChanged, this, [this](int addr) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.pictureRipMode = true;
        cfg.screenRamAddress = static_cast<uint16_t>(std::clamp(addr, 0, 0xFFFF));
        applyConfigChange(cfg);
    });
    connect(_inspectorPanel, &ViceInspectorPanel::bitmapModeChanged, this, [this](bool multicolor) {
        if (!_validVICEFile) {
            return;
        }
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.pictureRipMode = true;
        cfg.characterMode = static_cast<uint8_t>(
            multicolor ? State::CHARACTER_MODE_BITMAP_MULTICOLOR : State::CHARACTER_MODE_BITMAP_HIRES);
        applyConfigChange(cfg);
    });

    // Destination Footer.
    connect(_targetNewProjectRadio, &QRadioButton::toggled, this, &ImportVICEDialog::onTargetRadioChanged);
    connect(_targetCurrentProjectRadio, &QRadioButton::toggled, this, &ImportVICEDialog::onTargetRadioChanged);
    connect(_footerCharsetCheck, &QCheckBox::toggled, this, &ImportVICEDialog::updateFooterSummaryAndButtons);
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
            connect(delete_menu->addAction(name), &QAction::triggered, this, [this, name]() {
                onDeleteNamedPreset(name);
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
    ++_snapshotLoadRevision;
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
    clearAllCanvases();
    refreshRamBankCombo();
    refreshHeaderTelemetry();
    syncAllUiFromSession(0U);
}

void ImportVICEDialog::applyDetectedVicDefaults(int ram_bank)
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snap = _session.snapshot();
    if (!snap) {
        return;
    }

    _allowUnaligned = false;
    _viewportToolbar->setCropModeEnabled(false);
    _viewportToolbar->setInspectedTile(-1);
    _mapCanvas->setCropModeEnabled(false);
    _session.setPaletteOverrides(vchar64::vice::VicePaletteOverrides { });
    const vchar64::vice::ViceRipConfig defaults = BuildWorkbenchDefaultConfig(*snap, ram_bank);
    _session.setConfig(defaults);

    {
        const QSignalBlocker b1(_footerCharsetCheck);
        const QSignalBlocker b2(_footerTilesetCheck);
        const QSignalBlocker b3(_footerMaterialsCheck);
        const QSignalBlocker b4(_footerMapCheck);
        const QSignalBlocker b5(_footerVicColorsCheck);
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
    const int stage_idx = static_cast<int>(stage);

    if (_stageTabBar != nullptr && _stageTabBar->currentIndex() != stage_idx) {
        const QSignalBlocker blocker(_stageTabBar);
        _stageTabBar->setCurrentIndex(stage_idx);
    }
    _stageCanvasStack->setCurrentIndex(stage_idx);
    _viewportToolbar->setStage(stage);
    _inspectorPanel->setStage(stage);

    if (sync_mode_config && _validVICEFile) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        if (stage == ViceViewportToolbar::StageKind::kBitmap) {
            if (!cfg.pictureRipMode) {
                cfg.pictureRipMode = true;
                cfg.tilesetMode = vchar64::vice::ViceTilesetMode::kStandard1x1;
                cfg.mapRamAddress = -1;
                ClearExtractedTileOverrides(cfg);
                cfg.characterMode = static_cast<uint8_t>(
                    _inspectorPanel->isBitmapMulticolorChecked()
                        ? State::CHARACTER_MODE_BITMAP_MULTICOLOR
                        : State::CHARACTER_MODE_BITMAP_HIRES);
                applyConfigChange(cfg);
            }
        } else if (cfg.pictureRipMode) {
            ExitBitmapModeToText(cfg);
            applyConfigChange(cfg);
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
    const vchar64::vice::ViceRipConfig& cfg = _session.config();
    _inspectorPanel->refreshThumbnails(
        _session.previewState(),
        _session.snapshot().get(),
        cfg.ramBank,
        cfg.mapLayout,
        cfg.map16BitLE);
}

void ImportVICEDialog::applyConfigChange(const vchar64::vice::ViceRipConfig& cfg, bool from_drag)
{
    _session.setConfig(cfg);
    if (from_drag) {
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

    const vchar64::vice::ViceRipConfig& cfg = _session.config();
    const bool is_custom_map = !cfg.pictureRipMode && (cfg.mapRamAddress >= 0);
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
    _screenCanvas->setCustomMapActive(is_custom_map);
    sync_canvas(_charsetCanvas);
    sync_canvas(_screenCanvas);

    // Stage 1: Tileset (+ optional Split Map).
    const ViceViewportCanvas::ViewMode tiles_mode = (cfg.tilesetMode != vchar64::vice::ViceTilesetMode::kStandard1x1) && !cfg.pictureRipMode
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
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snap = _session.snapshot();
    if (!_validVICEFile || !snap) {
        _hardwarePillLabel->setText(tr("No snapshot loaded"));
        _hardwarePillLabel->setToolTip(QString());
        return;
    }

    const vchar64::vice::ViceSnapshotInfo& info = snap->info();
    const vchar64::vice::ViceRipConfig& cfg = _session.config();
    const std::array<uint8_t, 64> vic = _session.effectiveVicRegisters();

    const QString machine = info.isC128 ? tr("C128 B%1").arg(cfg.ramBank) : tr("C64");
    const QString mode_name = VideoModeShortLabel(cfg.characterMode);
    const QString summary = cfg.pictureRipMode
        ? QStringLiteral("%1 · %2 · BM %3 · SR %4")
              .arg(machine, mode_name, FormatHex4(cfg.charsetOrBitmapAddress), FormatHex4(cfg.screenRamAddress))
        : QStringLiteral("%1 · %2 · CS %3 · SR %4")
              .arg(machine, mode_name, FormatHex4(cfg.charsetOrBitmapAddress), FormatHex4(cfg.screenRamAddress));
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

    const vchar64::vice::ViceRipConfig& cfg = _session.config();
    const ViceMemoryMapBar::PinKind active_pin = activePinForCurrentStage();
    std::vector<ViceMemoryMapBar::MemoryPin> pins;

    pins.push_back(ViceMemoryMapBar::MemoryPin {
        ViceMemoryMapBar::PinKind::kCharset,
        cfg.charsetOrBitmapAddress,
        cfg.pictureRipMode ? 8000 : 2048,
        true,
        active_pin == ViceMemoryMapBar::PinKind::kCharset,
    });
    pins.push_back(ViceMemoryMapBar::MemoryPin {
        ViceMemoryMapBar::PinKind::kScreenRam,
        cfg.screenRamAddress,
        1000,
        true,
        active_pin == ViceMemoryMapBar::PinKind::kScreenRam,
    });
    if (!cfg.pictureRipMode && cfg.tilesetMode == vchar64::vice::ViceTilesetMode::kTileTable && cfg.customTileTableOverride.empty()) {
        const int tl_bytes = cfg.tileCount * std::max(1, cfg.tileSize.width()) * std::max(1, cfg.tileSize.height());
        pins.push_back(ViceMemoryMapBar::MemoryPin {
            ViceMemoryMapBar::PinKind::kTileTable,
            cfg.tileTableAddress,
            tl_bytes,
            true,
            active_pin == ViceMemoryMapBar::PinKind::kTileTable,
        });
    }
    if (!cfg.pictureRipMode && cfg.mapRamAddress >= 0) {
        const int stride = cfg.map16BitLE ? 2 : 1;
        const int mp_bytes = std::max(1, cfg.mapSize.width()) * std::max(1, cfg.mapSize.height()) * stride;
        pins.push_back(ViceMemoryMapBar::MemoryPin {
            ViceMemoryMapBar::PinKind::kMapData,
            static_cast<uint16_t>(cfg.mapRamAddress),
            mp_bytes,
            true,
            active_pin == ViceMemoryMapBar::PinKind::kMapData,
        });
    }

    _memoryMapBar->setActivePin(active_pin);
    _memoryMapBar->setPins(pins);
}

void ImportVICEDialog::refreshRamBankCombo()
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snap = _session.snapshot();
    const bool show_banks = _validVICEFile && snap && (snap->ramBankCount() > 1);
    _ramBankCombo->setVisible(show_banks);
    if (!show_banks) {
        return;
    }

    const QSignalBlocker blocker(_ramBankCombo);
    _ramBankCombo->clear();
    for (int bank = 0; bank < snap->ramBankCount(); ++bank) {
        const QString label = snap->isRamBankNonEmpty(bank)
            ? tr("Bank %1").arg(bank)
            : tr("Bank %1 (empty)").arg(bank);
        _ramBankCombo->addItem(label, bank);
    }
    const int active_idx = _ramBankCombo->findData(_session.config().ramBank);
    _ramBankCombo->setCurrentIndex(std::max(0, active_idx));
}

void ImportVICEDialog::refreshMapDuplicateHalfBanner()
{
    _activeDuplicateHalfBanner.reset();
    if (!_validVICEFile || _session.effectiveMapCropRect().has_value()) {
        _duplicateHalfBanner->setVisible(false);
        return;
    }

    const vchar64::vice::ViceRipConfig& cfg = _session.config();
    if (cfg.pictureRipMode || cfg.mapRamAddress < 0) {
        _duplicateHalfBanner->setVisible(false);
        return;
    }

    const std::vector<vchar64::vice::MapDiscovery>& list = _hasPassBMapResults
        ? _lastPassBMapDiscoveries
        : (_lastAnalysisResult.has_value() ? _lastAnalysisResult->mapDiscoveries : _lastPassBMapDiscoveries);

    for (const vchar64::vice::MapDiscovery& disc : list) {
        if (static_cast<int>(disc.address) == cfg.mapRamAddress
            && disc.width == cfg.mapSize.width()
            && disc.height == cfg.mapSize.height()
            && disc.isDuplicateHalf
            && disc.suggestedUniqueCrop.has_value()) {
            _activeDuplicateHalfBanner = disc;
            const QRect crop = *disc.suggestedUniqueCrop;
            _duplicateHalfBannerLabel->setText(
                tr("Duplicate half detected at %1 (%2% match) — isolate unique %3x%4 map?")
                    .arg(FormatHex4(disc.address))
                    .arg(static_cast<int>(disc.nonDominantMatch * 100.0 + 0.5))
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
    const vchar64::vice::ViceRipConfig& cfg = _session.config();
    const bool is_bitmap = cfg.pictureRipMode;
    const bool is_tile_table = !is_bitmap && (cfg.tilesetMode != vchar64::vice::ViceTilesetMode::kStandard1x1);
    const bool has_materials = !is_bitmap && (cfg.charMaterialsRamAddress >= 0);
    const bool is_current_project = (selectedTarget() == ViceImportTarget::kCurrentProject);

    const std::optional<QRect> effective_crop = _session.effectiveMapCropRect();
    const QSize full_map_size = (preview_state != nullptr) ? preview_state->getMapSize() : cfg.mapSize;
    const QSize effective_map_size = effective_crop.has_value() ? effective_crop->size() : full_map_size;
    const QString map_dim_text = QStringLiteral("%1x%2").arg(effective_map_size.width()).arg(effective_map_size.height());
    const QString plan_map_dim_text = effective_crop.has_value()
        ? tr("%1 (cropped from %2x%3)").arg(map_dim_text).arg(full_map_size.width()).arg(full_map_size.height())
        : map_dim_text;

    _footerCharsetCheck->setText(is_bitmap ? tr("Bitmap (1,000)") : tr("Charset"));
    _footerMapCheck->setText(tr("Map (%1)").arg(map_dim_text));
    _mapMergeModeCombo->setVisible(is_current_project);

    vchar64::ViceMergeCompatibility compat;
    if (is_current_project && _activeState != nullptr && _validVICEFile && preview_state != nullptr) {
        vchar64::ViceMergeSelection probe;
        probe.importCharset = true;
        probe.importTileset = true;
        probe.importMaterials = true;
        probe.importMap = true;
        probe.importVicColors = true;
        const vchar64::ViceMergePayload payload = _session.buildFinalizedMergePayload(probe);
        compat = vchar64::CheckViceMergeCompatibility(*_activeState, payload);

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

        const bool show_incompat = !compat.incompatibilityReason.isEmpty()
            && !(!compat.canMergeMap && map_ok);
        _incompatibilityLabel->setText(show_incompat ? compat.incompatibilityReason : QString());
        _incompatibilityLabel->setVisible(show_incompat);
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

    _mapMergeModeCombo->setEnabled(_footerMapCheck->isEnabled() && _footerMapCheck->isChecked());
    _importBtn->setText(is_current_project ? tr("Import into Project") : tr("Import as New Project"));

    if (!_validVICEFile || preview_state == nullptr) {
        _actionPlanLabel->setText(tr("Plan: Open a valid VICE snapshot (.vsf) to import."));
        _importBtn->setEnabled(false);
        return;
    }

    const bool want_cs = _footerCharsetCheck->isEnabled() && _footerCharsetCheck->isChecked();
    const bool want_ts = _footerTilesetCheck->isEnabled() && _footerTilesetCheck->isChecked();
    const bool want_mat = _footerMaterialsCheck->isEnabled() && _footerMaterialsCheck->isChecked();
    const bool want_map = _footerMapCheck->isEnabled() && _footerMapCheck->isChecked();
    const bool want_col = _footerVicColorsCheck->isEnabled() && _footerVicColorsCheck->isChecked();

    QStringList items;
    if (!is_current_project) {
        if (want_cs) {
            items.append(is_bitmap ? tr("Bitmap") : tr("Charset"));
        }
        if (want_ts) {
            const State::TileProperties tp = preview_state->getTileProperties();
            items.append(tr("Tileset (%1x %2x%3)").arg(preview_state->maxTiles()).arg(tp.size.width()).arg(tp.size.height()));
        }
        if (want_mat) {
            items.append(tr("Materials"));
        }
        if (want_map) {
            items.append(tr("Map (%1)").arg(plan_map_dim_text));
        }
        if (want_col) {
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

    if (want_cs) {
        items.append(tr("replace Charset"));
    }
    if (want_ts) {
        const State::TileProperties tp = preview_state->getTileProperties();
        items.append(tr("replace Tileset (%1x %2x%3)").arg(preview_state->maxTiles()).arg(tp.size.width()).arg(tp.size.height()));
    }
    if (want_mat) {
        items.append(tr("replace Materials"));
    }
    if (want_map) {
        const auto mode = static_cast<vchar64::ViceMapMergeMode>(_mapMergeModeCombo->currentData().toInt());
        items.append(mode == vchar64::ViceMapMergeMode::kReplaceActiveMap
                ? tr("replace active map (%1)").arg(plan_map_dim_text)
                : tr("add %1 map tab").arg(plan_map_dim_text));
    }
    if (want_col) {
        items.append(compat.vicColorsBgOnly ? tr("update $D021") : tr("update VIC colors"));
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
    ++_passAGeneration;
    ++_passBTilesetGeneration;
    ++_passBMapGeneration;
    if (_activePassACancel) {
        _activePassACancel->store(true, std::memory_order_relaxed);
    }
    if (_activePassBTilesetCancel) {
        _activePassBTilesetCancel->store(true, std::memory_order_relaxed);
    }
    if (_activePassBMapCancel) {
        _activePassBMapCancel->store(true, std::memory_order_relaxed);
    }
    _passAInFlight = false;
    _passBTilesetInFlight = false;
    _passBMapInFlight = false;
    _analysisPool.clear();
}

void ImportVICEDialog::cancelPassBTilesetAnalysis()
{
    ++_passBTilesetGeneration;
    if (_activePassBTilesetCancel) {
        _activePassBTilesetCancel->store(true, std::memory_order_relaxed);
    }
    _passBTilesetInFlight = false;
}

void ImportVICEDialog::cancelPassBMapAnalysis()
{
    ++_passBMapGeneration;
    if (_activePassBMapCancel) {
        _activePassBMapCancel->store(true, std::memory_order_relaxed);
    }
    _passBMapInFlight = false;
}

void ImportVICEDialog::restorePassAMapDiscoveries()
{
    const bool had_pass_b = _hasPassBMapResults || _passBMapInFlight;
    cancelPassBMapAnalysis();
    _hasPassBMapResults = false;
    _lastPassBMapDiscoveries.clear();
    if (!had_pass_b) {
        return;
    }
    if (_lastAnalysisResult.has_value()) {
        _inspectorPanel->setMapDiscoveries(_lastAnalysisResult->mapDiscoveries, true);
        if (!_passAInFlight && !_passBTilesetInFlight) {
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
    const uint64_t generation = _passAGeneration;
    const int ram_bank = _session.config().ramBank;
    auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
    _activePassACancel = cancel_flag;
    _passAInFlight = true;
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

    QObject* const receiver = this;
    QPointer<ImportVICEDialog> weak_self(this);
    _analysisPool.start([receiver, weak_self, snapshot, ram_bank, generation, cancel_flag]() {
        if (cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        vchar64::vice::ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(
            *snapshot,
            ram_bank,
            cancel_flag.get());
        if (analysis.wasCanceled || cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        QMetaObject::invokeMethod(
            receiver,
            [weak_self, generation, analysis = std::move(analysis)]() mutable {
                if (weak_self.isNull() || weak_self->_passAGeneration != generation) {
                    return;
                }
                weak_self->onPassAAnalysisFinished(std::move(analysis));
            },
            Qt::QueuedConnection);
    });
}

void ImportVICEDialog::startPassBTilesetScan()
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot> snapshot = _session.snapshot();
    if (!_validVICEFile || !snapshot) {
        return;
    }

    cancelPassBTilesetAnalysis();
    const uint64_t generation = _passBTilesetGeneration;
    const vchar64::vice::ViceRipConfig cfg = _session.config();
    const int ram_bank = cfg.ramBank;
    const uint16_t charset_addr = cfg.charsetOrBitmapAddress;
    const uint16_t screen_addr = cfg.screenRamAddress;
    const bool is_mc = (cfg.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));

    std::vector<vchar64::vice::MapDiscovery> paired_maps = _hasPassBMapResults
        ? _lastPassBMapDiscoveries
        : (_lastAnalysisResult.has_value() ? _lastAnalysisResult->mapDiscoveries : std::vector<vchar64::vice::MapDiscovery> { });

    std::vector<std::pair<int, int>> excludes;
    if (_lastAnalysisResult.has_value() && _lastAnalysisResult->ramBank == ram_bank) {
        for (const vchar64::vice::CharsetDiscovery& cs : _lastAnalysisResult->charsets) {
            excludes.emplace_back(static_cast<int>(cs.address), 2048);
        }
    }

    auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
    _activePassBTilesetCancel = cancel_flag;
    _passBTilesetInFlight = true;
    _inspectorPanel->setScanning(true, tr("Scanning tilesets..."));

    QObject* const receiver = this;
    QPointer<ImportVICEDialog> weak_self(this);
    _analysisPool.start([receiver, weak_self, snapshot, ram_bank, charset_addr, screen_addr, is_mc, paired_maps = std::move(paired_maps), excludes = std::move(excludes), generation, cancel_flag]() {
        if (cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        vchar64::vice::ViceTilesetScanResult res = vchar64::vice::ScanViceTilesetDiscoveries(
            *snapshot,
            ram_bank,
            charset_addr,
            screen_addr,
            is_mc,
            paired_maps,
            excludes,
            cancel_flag.get());
        if (res.wasCanceled || cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        QMetaObject::invokeMethod(
            receiver,
            [weak_self, generation, res = std::move(res)]() mutable {
                if (weak_self.isNull() || weak_self->_passBTilesetGeneration != generation) {
                    return;
                }
                weak_self->onPassBTilesetScanFinished(std::move(res));
            },
            Qt::QueuedConnection);
    });
}

void ImportVICEDialog::startPassBMapScan()
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot> snapshot = _session.snapshot();
    if (!_validVICEFile || !snapshot) {
        return;
    }

    cancelPassBMapAnalysis();
    const uint64_t generation = _passBMapGeneration;
    const vchar64::vice::ViceRipConfig cfg = _session.config();
    const int ram_bank = cfg.ramBank;
    const int max_tile = std::max(0, vchar64::vice::EffectiveMaxTilesForConfig(cfg) - 1);
    const vchar64::vice::ViceMapLayout map_layout = cfg.mapLayout;

    std::vector<std::pair<int, int>> excludes;
    excludes.emplace_back(static_cast<int>(cfg.charsetOrBitmapAddress), cfg.pictureRipMode ? 8000 : 2048);
    if (cfg.tilesetMode == vchar64::vice::ViceTilesetMode::kTileTable && cfg.customTileTableOverride.empty()) {
        const int tl_bytes = cfg.tileCount * std::max(1, cfg.tileSize.width()) * std::max(1, cfg.tileSize.height());
        excludes.emplace_back(static_cast<int>(cfg.tileTableAddress), tl_bytes);
    }
    if (_lastAnalysisResult.has_value() && _lastAnalysisResult->ramBank == ram_bank) {
        for (const vchar64::vice::CharsetDiscovery& cs : _lastAnalysisResult->charsets) {
            excludes.emplace_back(static_cast<int>(cs.address), 2048);
        }
    }

    auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
    _activePassBMapCancel = cancel_flag;
    _passBMapInFlight = true;
    _inspectorPanel->setScanning(true, tr("Scanning maps..."));

    // Capture a value snapshot of cfg so the worker runs screen-anchored
    // matching safely off the UI thread.
    QObject* const receiver = this;
    QPointer<ImportVICEDialog> weak_self(this);
    _analysisPool.start([receiver, weak_self, snapshot, cfg, ram_bank, max_tile, map_layout, excludes = std::move(excludes), generation, cancel_flag]() {
        if (cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        vchar64::vice::ViceMapScanResult scan_result = vchar64::vice::ScanViceMapDiscoveries(
            *snapshot,
            ram_bank,
            max_tile,
            map_layout,
            excludes,
            cancel_flag.get(),
            12,
            &cfg);
        if (scan_result.wasCanceled || cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        QMetaObject::invokeMethod(
            receiver,
            [weak_self, generation, scan_result = std::move(scan_result)]() mutable {
                if (weak_self.isNull() || weak_self->_passBMapGeneration != generation) {
                    return;
                }
                weak_self->onPassBMapScanFinished(std::move(scan_result));
            },
            Qt::QueuedConnection);
    });
}

void ImportVICEDialog::onPassAAnalysisFinished(vchar64::vice::ViceAnalysisResult analysis)
{
    _passAInFlight = false;
    if (!_validVICEFile || !_session.snapshot()) {
        return;
    }

    _lastAnalysisResult = std::move(analysis);
    _memoryMapBar->setPageMap(_lastAnalysisResult->pageMap);
    _inspectorPanel->setAnalysisResult(*_lastAnalysisResult);

    if (_hasPassBMapResults) {
        _inspectorPanel->setMapDiscoveries(_lastPassBMapDiscoveries, false);
    }
    if (_passBMapInFlight) {
        _inspectorPanel->setScanning(true, tr("Scanning maps..."));
    } else if (_passBTilesetInFlight) {
        _inspectorPanel->setScanning(true, tr("Scanning tilesets..."));
    }

    requestInspectorThumbnailRefresh();
    refreshMapDuplicateHalfBanner();
}

void ImportVICEDialog::onPassBTilesetScanFinished(vchar64::vice::ViceTilesetScanResult scan_result)
{
    _passBTilesetInFlight = false;
    if (!_validVICEFile || !_session.snapshot()) {
        return;
    }

    _lastPassBTilesets = std::move(scan_result.tilesets);
    _inspectorPanel->setTilesetDiscoveries(_lastPassBTilesets);
    if (!_passAInFlight && !_passBMapInFlight) {
        _inspectorPanel->setScanning(false);
    }
    requestInspectorThumbnailRefresh();
}

void ImportVICEDialog::onPassBMapScanFinished(vchar64::vice::ViceMapScanResult scan_result)
{
    _passBMapInFlight = false;
    if (!_validVICEFile || !_session.snapshot()) {
        return;
    }

    _hasPassBMapResults = true;
    _lastPassBMapDiscoveries = std::move(scan_result.mapDiscoveries);
    _inspectorPanel->setMapDiscoveries(_lastPassBMapDiscoveries, false);
    if (!_passAInFlight && !_passBTilesetInFlight) {
        _inspectorPanel->setScanning(false);
    }
    requestInspectorThumbnailRefresh();
    refreshMapDuplicateHalfBanner();
}

ViceMemoryMapBar::PinKind ImportVICEDialog::activePinForCurrentStage() const noexcept
{
    const vchar64::vice::ViceRipConfig& cfg = _session.config();
    switch (_activeStage) {
    case ViceViewportToolbar::StageKind::kCharset:
        return _focusedCharsetStagePin;
    case ViceViewportToolbar::StageKind::kTileset:
        if (cfg.tilesetMode == vchar64::vice::ViceTilesetMode::kTileTable && !cfg.pictureRipMode) {
            return ViceMemoryMapBar::PinKind::kTileTable;
        }
        return (cfg.tilesetMode == vchar64::vice::ViceTilesetMode::kFormulaic && !cfg.pictureRipMode)
            ? ViceMemoryMapBar::PinKind::kCharset
            : ViceMemoryMapBar::PinKind::kScreenRam;
    case ViceViewportToolbar::StageKind::kMap:
        return (cfg.mapRamAddress >= 0)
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
    vchar64::vice::ViceRipConfig cfg = recipe.config;
    if (!cfg.pictureRipMode) {
        ExitBitmapModeToText(cfg);
    }
    if (const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snap = _session.snapshot()) {
        cfg.ramBank = std::clamp(cfg.ramBank, 0, std::max(0, snap->ramBankCount() - 1));
    }

    _allowUnaligned = vchar64::vice::RecipeRequiresUnalignedAddresses(cfg);

    {
        const QSignalBlocker b1(_footerTilesetCheck);
        const QSignalBlocker b2(_footerMaterialsCheck);
        _footerTilesetCheck->setChecked(!cfg.pictureRipMode && cfg.tilesetMode != vchar64::vice::ViceTilesetMode::kStandard1x1);
        _footerMaterialsCheck->setChecked(!cfg.pictureRipMode && (cfg.charMaterialsRamAddress >= 0));
    }

    const std::optional<QRect> target_crop = cfg.mapCropRect;
    cfg.mapCropRect.reset();
    _session.setPaletteOverrides(recipe.paletteOverrides);
    _session.setConfig(cfg);
    if (target_crop.has_value()) {
        cfg.mapCropRect = target_crop;
        _session.setConfig(cfg);
    }

    if (cfg.pictureRipMode) {
        setActiveStage(ViceViewportToolbar::StageKind::kBitmap, false);
    } else if (cfg.mapRamAddress >= 0) {
        setActiveStage(ViceViewportToolbar::StageKind::kMap, false);
    } else if (cfg.tilesetMode != vchar64::vice::ViceTilesetMode::kStandard1x1) {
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
        if (bank_changed) {
            startPassAAnalysis();
        }
        if (cfg.tilesetMode != vchar64::vice::ViceTilesetMode::kStandard1x1 && !cfg.pictureRipMode && cfg.customTileTableOverride.empty()) {
            startPassBMapScan();
        } else if (!bank_changed) {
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
    bool from_drag)
{
    if (!_validVICEFile) {
        return;
    }
    vchar64::vice::ViceRipConfig cfg = _session.config();
    const int raw_addr = static_cast<int>(address);

    switch (kind) {
    case ViceMemoryMapBar::PinKind::kCharset:
        cfg.charsetOrBitmapAddress = static_cast<uint16_t>(
            _allowUnaligned ? std::clamp(raw_addr, 0, 0xFFFF) : AlignAddressDown(raw_addr, 2048, kMaxCharsetOffset));
        _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kCharset;
        break;
    case ViceMemoryMapBar::PinKind::kScreenRam:
        cfg.screenRamAddress = static_cast<uint16_t>(
            _allowUnaligned ? std::clamp(raw_addr, 0, 0xFFFF) : AlignAddressDown(raw_addr, 1024, kMaxScreenRamOffset));
        _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kScreenRam;
        break;
    case ViceMemoryMapBar::PinKind::kTileTable:
        ExitBitmapModeToText(cfg);
        ClearExtractedTileOverrides(cfg);
        cfg.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
        cfg.tileTableAddress = address;
        if (cfg.mapRamAddress < 0) {
            cfg.mapSize = LiveScreenMapDimensions(cfg);
        }
        break;
    case ViceMemoryMapBar::PinKind::kMapData:
        ExitBitmapModeToText(cfg);
        ClearExtractedTileOverrides(cfg);
        cfg.mapRamAddress = raw_addr;
        if (_session.config().mapRamAddress < 0) {
            cfg.mapSize = _inspectorPanel->rememberedCustomMapSize();
        }
        break;
    }

    applyConfigChange(cfg, from_drag);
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

    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snap = _session.snapshot();
    const QString default_map_name = (snap && snap->isLiveCapture())
        ? tr("VICE Live")
        : QFileInfo(_filepath).baseName();

    vchar64::ViceMergeSelection sel;
    sel.importCharset = _footerCharsetCheck->isEnabled() && _footerCharsetCheck->isChecked();
    sel.importTileset = _footerTilesetCheck->isEnabled() && _footerTilesetCheck->isChecked();
    sel.importMaterials = _footerMaterialsCheck->isEnabled() && _footerMaterialsCheck->isChecked();
    sel.importMap = _footerMapCheck->isEnabled() && _footerMapCheck->isChecked();
    sel.mapMode = static_cast<vchar64::ViceMapMergeMode>(_mapMergeModeCombo->currentData().toInt());
    sel.newMapName = default_map_name;
    sel.importVicColors = _footerVicColorsCheck->isEnabled() && _footerVicColorsCheck->isChecked();

    if (selectedTarget() == ViceImportTarget::kNewProject) {
        vchar64::Result<std::unique_ptr<State>> finalized = _session.buildFinalizedNewProjectState(sel);
        if (!finalized.isOk()) {
            return vchar64::Result<void>::err(finalized.error().code, finalized.error().detail);
        }
        _finalizedImportedState = std::move(finalized.value());
        return vchar64::Result<void>::ok();
    }

    _finalizedMergePayload = _session.buildFinalizedMergePayload(sel);
    _finalizedMergeSelection = std::move(sel);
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
    vchar64::vice::ViceRipConfig cfg = _session.config();
    if (cfg.ramBank == bank_index) {
        return;
    }
    cfg.ramBank = bank_index;
    _undoAutoApplyRecipe.reset();
    _inspectorPanel->setCanUndoAutoApply(false);
    applyConfigChange(cfg);
    startPassAAnalysis();
    if (cfg.tilesetMode != vchar64::vice::ViceTilesetMode::kStandard1x1 && !cfg.pictureRipMode) {
        startPassBMapScan();
    }
}

void ImportVICEDialog::onAllowUnalignedToggled(bool checked)
{
    _allowUnaligned = checked;
    vchar64::vice::ViceRipConfig cfg = _session.config();
    if (!checked) {
        cfg.charsetOrBitmapAddress = static_cast<uint16_t>(
            AlignAddressDown(static_cast<int>(cfg.charsetOrBitmapAddress), 2048, kMaxCharsetOffset));
        cfg.screenRamAddress = static_cast<uint16_t>(
            AlignAddressDown(static_cast<int>(cfg.screenRamAddress), 1024, kMaxScreenRamOffset));
        _session.setConfig(cfg);
    }
    _pendingUiRefresh = true;
    flushPendingSync();
}

void ImportVICEDialog::onGridToggled(bool checked)
{
    _gridVisible = checked;
    _viewportToolbar->setGridVisible(checked);
    for (ViceViewportCanvas* const canvas : { _charsetCanvas, _screenCanvas, _tilesetCanvas, _tilesetSplitMapCanvas, _mapCanvas, _bitmapCanvas }) {
        if (canvas != nullptr) {
            canvas->setGridVisible(checked);
        }
    }
}

void ImportVICEDialog::onCrtPreviewToggled(bool checked)
{
    _crtPreviewEnabled = checked;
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

void ImportVICEDialog::onDeleteNamedPreset(const QString& preset_name)
{
    if (preset_name.isEmpty()) {
        return;
    }
    Preferences::getInstance().deleteViceRipPreset(preset_name);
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
    QString err;
    if (!importRecipeFromFile(picked, &err)) {
        QMessageBox::warning(this, tr("Recipe Import Error"), err);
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
    vchar64::vice::ViceRipConfig cfg = _session.config();
    ExitBitmapModeToText(cfg);
    cfg.charsetOrBitmapAddress = discovery.address;
    cfg.characterMode = discovery.suggestedCharacterMode;
    _focusedCharsetStagePin = ViceMemoryMapBar::PinKind::kCharset;
    setActiveStage(ViceViewportToolbar::StageKind::kCharset, false);
    applyConfigChange(cfg);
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
        std::array<uint8_t, 4> bg {
            static_cast<uint8_t>(vic[0x21U] & 0x0FU),
            static_cast<uint8_t>(vic[0x22U] & 0x0FU),
            static_cast<uint8_t>(vic[0x23U] & 0x0FU),
            static_cast<uint8_t>(vic[0x24U] & 0x0FU),
        };
        if (cluster.d021.has_value()) {
            bg[0] = *cluster.d021;
        }
        if (cluster.d022.has_value()) {
            bg[1] = *cluster.d022;
        }
        if (cluster.d023.has_value()) {
            bg[2] = *cluster.d023;
        }
        if (cluster.d024.has_value()) {
            bg[3] = *cluster.d024;
        }
        overrides.vicBgColors = bg;
    }
    _session.setPaletteOverrides(overrides);

    vchar64::vice::ViceRipConfig cfg = _session.config();
    if (const std::optional<uint8_t> mode = cluster.resolvedCharacterMode()) {
        if (!State::isBitmapMode(static_cast<State::CharacterMode>(*mode))) {
            ExitBitmapModeToText(cfg);
            cfg.characterMode = *mode;
        }
    }
    if (!cluster.hasBgPalette() && cluster.d018.has_value()) {
        const uint8_t fb = _session.snapshot()->info().vicBank;
        if (const std::optional<uint16_t> cs = cluster.resolvedCharsetAddress(fb)) {
            cfg.charsetOrBitmapAddress = *cs;
        }
        if (const std::optional<uint16_t> sr = cluster.resolvedScreenAddress(fb)) {
            cfg.screenRamAddress = *sr;
        }
    }
    _session.setConfig(cfg);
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
    vchar64::vice::ViceRipConfig cfg = _session.config();
    ExitBitmapModeToText(cfg);
    ClearExtractedTileOverrides(cfg);

    cfg.charsetOrBitmapAddress = discovery.charsetAddress;
    cfg.tileSize = discovery.tileSize;
    cfg.tileCount = discovery.tileCount;
    cfg.tileLayout = discovery.layout;

    if (discovery.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
        cfg.tilesetMode = vchar64::vice::ViceTilesetMode::kFormulaic;
        cfg.formulaicLayoutMode = discovery.formulaicLayoutMode;
        cfg.tileInterleaved = discovery.tileInterleaved;
        if (!discovery.extractedMapCells.empty()) {
            cfg.mapRamAddress = -1;
            cfg.mapSize = discovery.extractedMapSize;
            if (discovery.screenOffsetY > 0) {
                cfg.customMapCellsOverride = discovery.extractedMapCells;
                cfg.customMapColorsOverride = discovery.extractedMapColors;
            }
            cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
        } else if (cfg.mapRamAddress < 0) {
            cfg.mapSize = LiveScreenMapDimensions(cfg);
        }
    } else if (discovery.sourceKind == vchar64::vice::TilesetSourceKind::kLiveScreenBlocks) {
        cfg.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
        cfg.tileTableAddress = discovery.address;
        cfg.customTileTableOverride = discovery.extractedTileTable;
        cfg.customMapCellsOverride = discovery.extractedMapCells;
        cfg.customMapColorsOverride = discovery.extractedMapColors;
        cfg.mapRamAddress = -1;
        cfg.mapSize = discovery.extractedMapSize;
        cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
    } else {
        cfg.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
        cfg.tileTableAddress = discovery.address;
        if (discovery.tileColorRamAddress >= 0) {
            cfg.tileOrCharColorRamAddress = discovery.tileColorRamAddress;
            cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
        }
        if (cfg.mapRamAddress < 0) {
            cfg.mapSize = LiveScreenMapDimensions(cfg);
        }
    }

    {
        const QSignalBlocker blocker(_footerTilesetCheck);
        _footerTilesetCheck->setChecked(true);
    }
    setActiveStage(ViceViewportToolbar::StageKind::kTileset, false);
    applyConfigChange(cfg);
    commitUndoAutoApplyIfChanged(before);

    if (discovery.sourceKind == vchar64::vice::TilesetSourceKind::kRamTileTable
        || discovery.sourceKind == vchar64::vice::TilesetSourceKind::kSeuckBlocks
        || discovery.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
        startPassBMapScan();
    }
}

void ImportVICEDialog::onMapDiscoveryActivated(const vchar64::vice::MapDiscovery& discovery)
{
    if (!_validVICEFile) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before = captureCurrentRecipe();
    vchar64::vice::ViceRipConfig cfg = _session.config();
    ExitBitmapModeToText(cfg);
    ClearExtractedTileOverrides(cfg);
    cfg.mapRamAddress = static_cast<int32_t>(discovery.address);
    cfg.mapSize = QSize(std::clamp(discovery.width, 1, kMaxUiMapDim), std::clamp(discovery.height, 1, kMaxUiMapDim));
    if (discovery.layoutInferred) {
        cfg.mapLayout = discovery.suggestedLayout;
    }
    cfg.map16BitLE = discovery.is16BitLE;
    cfg.mapCropRect.reset();
    setActiveStage(ViceViewportToolbar::StageKind::kMap, false);
    applyConfigChange(cfg);
    commitUndoAutoApplyIfChanged(before);
}

void ImportVICEDialog::onMapDuplicateHalfCropActivated(
    const vchar64::vice::MapDiscovery& discovery,
    const QRect& crop)
{
    if (!_validVICEFile) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before = captureCurrentRecipe();
    vchar64::vice::ViceRipConfig cfg = _session.config();
    ExitBitmapModeToText(cfg);
    ClearExtractedTileOverrides(cfg);
    cfg.mapRamAddress = static_cast<int32_t>(discovery.address);
    cfg.mapSize = QSize(std::clamp(discovery.width, 1, kMaxUiMapDim), std::clamp(discovery.height, 1, kMaxUiMapDim));
    if (discovery.layoutInferred) {
        cfg.mapLayout = discovery.suggestedLayout;
    }
    cfg.map16BitLE = discovery.is16BitLE;
    cfg.mapCropRect = crop;
    setActiveStage(ViceViewportToolbar::StageKind::kMap, false);
    applyConfigChange(cfg);
    commitUndoAutoApplyIfChanged(before);
}

void ImportVICEDialog::onBitmapDiscoveryActivated(const vchar64::vice::BitmapDiscovery& discovery)
{
    if (!_validVICEFile) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before = captureCurrentRecipe();
    vchar64::vice::ViceRipConfig cfg = _session.config();
    ClearExtractedTileOverrides(cfg);
    cfg.pictureRipMode = true;
    cfg.tilesetMode = vchar64::vice::ViceTilesetMode::kStandard1x1;
    cfg.mapRamAddress = -1;
    cfg.charsetOrBitmapAddress = discovery.address;
    cfg.screenRamAddress = discovery.screenRamAddress;
    cfg.characterMode = static_cast<uint8_t>(
        discovery.suggestedMulticolor ? State::CHARACTER_MODE_BITMAP_MULTICOLOR : State::CHARACTER_MODE_BITMAP_HIRES);
    setActiveStage(ViceViewportToolbar::StageKind::kBitmap, false);
    applyConfigChange(cfg);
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
        applyAddressToPin(ViceMemoryMapBar::PinKind::kCharset, address, false);
        break;
    case MemoryRegionKind::kBitmap: {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        ClearExtractedTileOverrides(cfg);
        cfg.pictureRipMode = true;
        cfg.tilesetMode = vchar64::vice::ViceTilesetMode::kStandard1x1;
        cfg.mapRamAddress = -1;
        cfg.charsetOrBitmapAddress = address;
        if (!State::isBitmapMode(static_cast<State::CharacterMode>(cfg.characterMode))) {
            cfg.characterMode = static_cast<uint8_t>(
                _inspectorPanel->isBitmapMulticolorChecked()
                    ? State::CHARACTER_MODE_BITMAP_MULTICOLOR
                    : State::CHARACTER_MODE_BITMAP_HIRES);
        }
        setActiveStage(ViceViewportToolbar::StageKind::kBitmap, false);
        applyConfigChange(cfg);
        break;
    }
    case MemoryRegionKind::kScreenRam:
        setActiveStage(ViceViewportToolbar::StageKind::kCharset, true);
        applyAddressToPin(ViceMemoryMapBar::PinKind::kScreenRam, address, false);
        break;
    case MemoryRegionKind::kTileTable: {
        const std::vector<vchar64::vice::TilesetDiscovery>& list = !_lastPassBTilesets.empty()
            ? _lastPassBTilesets
            : (_lastAnalysisResult.has_value() ? _lastAnalysisResult->tilesets : _lastPassBTilesets);
        if (const vchar64::vice::TilesetDiscovery* match = FindMatchingTilesetDiscovery(list, address)) {
            onTilesetDiscoveryActivated(*match);
        } else {
            setActiveStage(ViceViewportToolbar::StageKind::kTileset, false);
            applyAddressToPin(ViceMemoryMapBar::PinKind::kTileTable, address, false);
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
            applyAddressToPin(ViceMemoryMapBar::PinKind::kMapData, address, false);
        }
        break;
    }
    case MemoryRegionKind::kEmpty:
    case MemoryRegionKind::kCode6502:
    case MemoryRegionKind::kSpriteData:
    case MemoryRegionKind::kUnknownData:
        applyAddressToPin(activePinForCurrentStage(), address, false);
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
    applyAddressToPin(kind, address, true);
}

void ImportVICEDialog::onMemoryMapPinDragFinished(ViceMemoryMapBar::PinKind kind, uint16_t address)
{
    applyAddressToPin(kind, address, false);
}

void ImportVICEDialog::onCharsetCanvasHovered(const QPoint& cell)
{
    if (!_validVICEFile || cell.x() < 0 || cell.y() < 0) {
        _viewportToolbar->setHoverText(tr("Alt+Wheel: scrub RAM"));
        return;
    }
    const int ch = cell.y() * 16 + cell.x();
    const unsigned int addr = (static_cast<unsigned int>(_session.config().charsetOrBitmapAddress) + static_cast<unsigned int>(ch) * 8U) & 0xFFFFU;
    _viewportToolbar->setHoverText(tr("Char #%1 @ %2").arg(FormatHex2(static_cast<unsigned int>(ch)), FormatHex4(addr)));
}

void ImportVICEDialog::onScreenCanvasHovered(const QPoint& cell)
{
    const State* const preview_state = _session.previewState();
    if (!_validVICEFile || preview_state == nullptr || cell.x() < 0 || cell.y() < 0) {
        _viewportToolbar->setHoverText(tr("Click screen cell to highlight glyph"));
        return;
    }
    const QSize map_size = preview_state->getMapSize();
    if (cell.x() >= map_size.width() || cell.y() >= map_size.height()) {
        return;
    }
    const size_t cell_index = static_cast<size_t>(cell.y()) * static_cast<size_t>(map_size.width()) + static_cast<size_t>(cell.x());
    if (cell_index < preview_state->map().size()) {
        const unsigned int screen_code = preview_state->map()[cell_index];
        const unsigned int address = (static_cast<unsigned int>(_session.config().screenRamAddress) + static_cast<unsigned int>(cell_index)) & 0xFFFFU;
        _viewportToolbar->setHoverText(tr("Screen (%1,%2) -> #%3 @ %4").arg(cell.x()).arg(cell.y()).arg(FormatHex2(screen_code), FormatHex4(address)));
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
        const int char_index = static_cast<int>(preview_state->map()[cell_index]);
        if (char_index >= 256) {
            _charsetCanvas->setHighlightedCell(std::nullopt, false);
            _viewportToolbar->setHoverText(tr("Bitmap cell #%1 (outside 0..255 charset view)").arg(char_index));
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
    const QSize map_size = preview_state->getMapSize();
    if (cell.x() >= map_size.width() || cell.y() >= map_size.height()) {
        return;
    }
    const size_t offset = static_cast<size_t>(cell.y()) * static_cast<size_t>(map_size.width()) + static_cast<size_t>(cell.x());
    if (offset >= preview_state->map().size()) {
        return;
    }
    const unsigned int tile = preview_state->map()[offset];
    const vchar64::vice::ViceRipConfig& config = _session.config();
    const bool is_custom = (config.mapRamAddress >= 0);
    const unsigned int base = is_custom ? static_cast<unsigned int>(config.mapRamAddress) : static_cast<unsigned int>(config.screenRamAddress);
    const unsigned int stride = (is_custom && config.map16BitLE) ? 2U : 1U;
    const size_t source_index = vchar64::vice::MapSourceCellIndex(
        cell.x(),
        cell.y(),
        map_size.width(),
        map_size.height(),
        is_custom ? config.mapLayout : vchar64::vice::ViceMapLayout::kRowMajor);
    const unsigned int ram_address = (base + static_cast<unsigned int>(source_index) * stride) & 0xFFFFU;
    _viewportToolbar->setHoverText(
        tr("Map (%1,%2) -> Tile #%3 @ %4")
            .arg(cell.x())
            .arg(cell.y())
            .arg(tile > 0xFFU ? FormatHex4(tile) : FormatHex2(tile), FormatHex4(ram_address)));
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
