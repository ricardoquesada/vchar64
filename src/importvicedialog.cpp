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

// Thin 2-column VICE Snapshot Studio shell coordinating headless
// vchar64::vice::ViceRipSession, a private 1-thread cancelable QThreadPool
// running ViceMemoryAnalyzer (Pass A & Pass B), interactive 64 KiB
// ViceMemoryMapBar, collapsible ViceDiscoverySidebar, three modular workspace
// tabs (ViceCharsetTab, ViceTilesTab, ViceMapTab), C128 RAM bank switching,
// versioned .vchar64vice.json recipes, and the Destination & Asset Checklist
// footer.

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
#include <QMessageBox>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QRect>
#include <QResizeEvent>
#include <QSaveFile>
#include <QScreen>
#include <QSignalBlocker>
#include <QSize>
#include <QSizePolicy>
#include <QSplitter>
#include <QString>
#include <QStringList>
#include <QTabWidget>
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
#include "vice_ui/vicecharsettab.h"
#include "vice_ui/vicediscoverysidebar.h"
#include "vice_ui/vicemaptab.h"
#include "vice_ui/vicememorymapbar.h"
#include "vice_ui/vicetilestab.h"
#include "vice_ui/viceuicommon.h"

namespace {

using ::vchar64::vice::ui::AlignAddressDown;
using ::vchar64::vice::ui::FormatHex2;
using ::vchar64::vice::ui::FormatHex4;

constexpr int kDefaultStudioWidthPx = 1280;
constexpr int kDefaultStudioHeightPx = 860;
constexpr int kSidebarDefaultWidthPx = 276;
constexpr int kSidebarAutoOpenThresholdPx = 1000;
constexpr int kDragCoalesceIntervalMs = 16;

constexpr int kMaxCharsetOffset = 0xF800; // 65536 - 2048
constexpr int kMaxScreenRamOffset = 0xFC00; // 65536 - 1024
constexpr int kMaxUiMapDim = 512;
constexpr qint64 kMaxRecipeFileBytes = 1024 * 1024; // 1 MiB

constexpr int kTabCharsetScreen = 0;
constexpr int kTabTilesBitmap = 1;
constexpr int kTabMap = 2;

// Palette swatch slot indices on Tab 1 (0..4).
constexpr int kSwatchSlotBg = 0;
constexpr int kSwatchSlotBg3 = 3;
constexpr int kSwatchSlotFg = 4;

// Returns a localized human-readable label for a decoded State::CharacterMode byte.
[[nodiscard]] QString VideoModeDisplayName(uint8_t mode)
{
    switch (static_cast<State::CharacterMode>(mode)) {
    case State::CHARACTER_MODE_HIRES:
        return ImportVICEDialog::tr("Text Hi-Res");
    case State::CHARACTER_MODE_MULTICOLOR:
        return ImportVICEDialog::tr("Text Multicolor");
    case State::CHARACTER_MODE_EXTENDED_COLOR:
        return ImportVICEDialog::tr("Extended Color");
    case State::CHARACTER_MODE_BITMAP_HIRES:
        return ImportVICEDialog::tr("Bitmap Hi-Res");
    case State::CHARACTER_MODE_BITMAP_MULTICOLOR:
        return ImportVICEDialog::tr("Bitmap Multicolor");
    default:
        return ImportVICEDialog::tr("Text Hi-Res");
    }
}

// Computes the effective Live Screen RAM map dimensions for a non-custom map config.
[[nodiscard]] QSize LiveScreenMapDimensions(const vchar64::vice::ViceRipConfig& config) noexcept
{
    if (config.pictureRipMode || !config.useTileTable) {
        return QSize(40, 25);
    }
    const int tile_width = std::max(1, config.tileSize.width());
    const int tile_height = std::max(1, config.tileSize.height());
    return QSize(std::max(1, 40 / tile_width), std::max(1, 25 / tile_height));
}

// Normalizes Bitmap character modes (3 or 4) back to the matching Text mode
// (Hi-Res or Multicolor) whenever clearing pictureRipMode.
void ExitBitmapModeToText(vchar64::vice::ViceRipConfig& config) noexcept
{
    if (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR)) {
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
    } else if (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES)) {
        config.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
    }
    config.pictureRipMode = false;
}

// Builds the Studio's default ViceRipConfig for `snapshot` on `ram_bank`.
[[nodiscard]] vchar64::vice::ViceRipConfig BuildStudioDefaultConfig(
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

// Resolves a clicked 256-byte page address to the highest-ranked MapDiscovery
// covering it by exact [start, end) containment first, falling back to 256-byte
// page overlap for non-page-aligned map candidates. Returns nullptr if uncovered.
[[nodiscard]] const vchar64::vice::MapDiscovery* FindMatchingMapDiscovery(
    const std::vector<vchar64::vice::MapDiscovery>& discoveries,
    uint16_t address) noexcept
{
    const uint32_t target_address = static_cast<uint32_t>(address);
    const uint32_t page_start = target_address & 0xFF00U;
    const uint32_t page_end = std::min<uint32_t>(65536U, page_start + 256U);
    const vchar64::vice::MapDiscovery* page_match = nullptr;

    for (const vchar64::vice::MapDiscovery& discovery : discoveries) {
        const uint32_t start = static_cast<uint32_t>(discovery.address);
        const int raw_length = (discovery.byteLength > 0)
            ? discovery.byteLength
            : (discovery.width * discovery.height);
        const uint32_t end = std::min<uint32_t>(
            65536U,
            start + static_cast<uint32_t>(std::max(1, raw_length)));
        if (target_address >= start && target_address < end) {
            return &discovery;
        }
        if (page_match == nullptr && start < page_end && end > page_start) {
            page_match = &discovery;
        }
    }
    return page_match;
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

} // namespace

ImportVICEDialog::ImportVICEDialog(
    QWidget* parent,
    const State* active_state,
    const QString& active_document_title,
    const QString& preselected_path)
    : QDialog(parent)
    , _activeState(active_state)
    , _activeDocumentTitle(active_document_title)
    , _sidebarPrefVisible(Preferences::getInstance().getViceSidebarVisible())
{
    _analysisPool.setMaxThreadCount(1);
    _dragCoalesceTimer.setSingleShot(true);
    _dragCoalesceTimer.setInterval(kDragCoalesceIntervalMs);

    setWindowTitle(tr("Import VICE Snapshot (.vsf)"));

    buildUi();
    connectSignals();
    refreshPresetCombo();
    syncAllUiFromSession(0U);
    applyInitialGeometry();
    applyResponsiveSidebarState();

    // Load an explicit preselected path directly, falling back to the persisted
    // last snapshot path only when no explicit path was supplied.
    if (!preselected_path.isEmpty()) {
        setFilepath(preselected_path);
    } else {
        const QString last_snapshot_path = Preferences::getInstance().getLastViceSnapshotPath();
        if (!last_snapshot_path.isEmpty()) {
            const QFileInfo last_info(last_snapshot_path);
            if (last_info.exists() && last_info.isFile()) {
                setFilepath(last_snapshot_path);
            }
        }
    }
}

ImportVICEDialog::~ImportVICEDialog()
{
    // Stop drag coalescing, bump analysis generations, raise atomic cancel flags,
    // drop queued runnables via _analysisPool.clear() inside cancelAllAnalysis(),
    // and join the single worker thread via waitForDone() before any members or
    // child widgets are torn down. Any already-queued Qt::QueuedConnection UI
    // callbacks are safely ignored by QPointer + generation checks.
    _dragCoalesceTimer.stop();
    cancelAllAnalysis();
    _analysisPool.waitForDone();

    // Disconnect child-widget signals targeting `this` before ~QWidget() destroys
    // children so focus-loss or toggle signals cannot fire on a partially destroyed dialog.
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
        const QSignalBlocker edit_blocker(_filepathEdit);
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

void ImportVICEDialog::resizeEvent(QResizeEvent* event)
{
    QDialog::resizeEvent(event);
    applyResponsiveSidebarState();
}

void ImportVICEDialog::buildUi()
{
    auto* const root_layout = new QVBoxLayout(this);
    root_layout->setContentsMargins(10, 8, 10, 8);
    root_layout->setSpacing(6);

    const QString toolbar_toggle_style = QStringLiteral(
        "QPushButton { min-width: 0px; padding: 3px 9px; border: 1px solid rgba(150, 156, 168, 90); border-radius: 4px; }"
        "QPushButton:checked { background-color: rgba(130, 145, 170, 65); border-color: rgba(165, 180, 210, 165); }");
    const QString compact_bar_btn_style = QStringLiteral("QPushButton { min-width: 0px; padding: 2px 8px; }");

    // 1. Top File, C128 Bank, and Calm Progressive-Disclosure Toolbar Row.
    auto* const file_row = new QHBoxLayout();
    file_row->setSpacing(6);
    file_row->addWidget(new QLabel(tr("Snapshot:"), this));
    _filepathEdit = new QLineEdit(this);
    _filepathEdit->setObjectName(QStringLiteral("filepathEdit"));
    _filepathEdit->setPlaceholderText(tr("Select a VICE emulator snapshot (.vsf)..."));
    _browseBtn = new QPushButton(tr("Browse..."), this);
    _browseBtn->setObjectName(QStringLiteral("browseButton"));
    file_row->addWidget(_filepathEdit, 1);
    file_row->addWidget(_browseBtn);

    _ramBankLabel = new QLabel(tr("RAM Bank:"), this);
    _ramBankLabel->setObjectName(QStringLiteral("ramBankLabel"));
    _ramBankCombo = new QComboBox(this);
    _ramBankCombo->setObjectName(QStringLiteral("ramBankCombo"));
    _ramBankLabel->setVisible(false);
    _ramBankCombo->setVisible(false);
    file_row->addWidget(_ramBankLabel);
    file_row->addWidget(_ramBankCombo);

    _toggleSidebarBtn = new QPushButton(tr("Discovery"), this);
    _toggleSidebarBtn->setObjectName(QStringLiteral("toggleSidebarButton"));
    _toggleSidebarBtn->setCheckable(true);
    _toggleSidebarBtn->setStyleSheet(toolbar_toggle_style);
    _toggleSidebarBtn->setToolTip(tr("Show or hide auto-detected charsets, palettes, and maps"));
    file_row->addWidget(_toggleSidebarBtn);

    _toggleMemoryMapBtn = new QPushButton(tr("RAM Map"), this);
    _toggleMemoryMapBtn->setObjectName(QStringLiteral("toggleMemoryMapButton"));
    _toggleMemoryMapBtn->setCheckable(true);
    _toggleMemoryMapBtn->setChecked(false);
    _toggleMemoryMapBtn->setStyleSheet(toolbar_toggle_style);
    _toggleMemoryMapBtn->setToolTip(tr("Show or hide the interactive 64 KiB visual memory map"));
    file_row->addWidget(_toggleMemoryMapBtn);

    _togglePresetsBtn = new QPushButton(tr("Presets"), this);
    _togglePresetsBtn->setObjectName(QStringLiteral("togglePresetsButton"));
    _togglePresetsBtn->setCheckable(true);
    _togglePresetsBtn->setChecked(false);
    _togglePresetsBtn->setStyleSheet(toolbar_toggle_style);
    _togglePresetsBtn->setToolTip(tr("Show or hide saved presets and JSON rip recipes"));
    file_row->addWidget(_togglePresetsBtn);

    _resetVicBtn = new QPushButton(tr("Reset"), this);
    _resetVicBtn->setObjectName(QStringLiteral("resetVicButton"));
    _resetVicBtn->setStyleSheet(compact_bar_btn_style);
    _resetVicBtn->setToolTip(tr("Reset all settings to the snapshot's live VIC-II hardware state"));
    file_row->addWidget(_resetVicBtn);
    root_layout->addLayout(file_row);

    _labelError = new QLabel(this);
    _labelError->setObjectName(QStringLiteral("errorLabel"));
    _labelError->setStyleSheet(QStringLiteral("QLabel { color: #ff5555; font-weight: bold; }"));
    _labelError->setWordWrap(true);
    _labelError->setVisible(false);
    root_layout->addWidget(_labelError);

    // 2. Slim 1-Line Hardware Summary Bar (raw register bytes moved to tooltip).
    auto* const telemetry_frame = new QFrame(this);
    telemetry_frame->setFrameShape(QFrame::StyledPanel);
    auto* const telemetry_row = new QHBoxLayout(telemetry_frame);
    telemetry_row->setContentsMargins(8, 4, 8, 4);
    telemetry_row->setSpacing(10);

    _telemetryLine1 = new QLabel(
        tr("No VICE snapshot loaded. Browse for a .vsf file to inspect RAM, tiles, and bitmaps."),
        telemetry_frame);
    _telemetryLine1->setObjectName(QStringLiteral("telemetryLine1"));
    _telemetryLine1->setTextInteractionFlags(Qt::TextSelectableByMouse);
    _telemetryLine1->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    telemetry_row->addWidget(_telemetryLine1, 1);

    _telemetryLine2 = new QLabel(tr("BG $00 · MC1 $00 · MC2 $00 · BG3 $00"), telemetry_frame);
    _telemetryLine2->setObjectName(QStringLiteral("telemetryLine2"));
    _telemetryLine2->setTextInteractionFlags(Qt::TextSelectableByMouse);
    _telemetryLine2->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    QFont telemetry_muted_font = _telemetryLine2->font();
    telemetry_muted_font.setPointSize(std::max(8, telemetry_muted_font.pointSize() - 1));
    _telemetryLine2->setFont(telemetry_muted_font);
    _telemetryLine2->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); }"));
    telemetry_row->addWidget(_telemetryLine2);
    root_layout->addWidget(telemetry_frame);

    // 3. Collapsible Presets & JSON Recipes Drawer (hidden by default for calm initial UX).
    _presetsDrawer = new QFrame(this);
    _presetsDrawer->setObjectName(QStringLiteral("presetsDrawer"));
    static_cast<QFrame*>(_presetsDrawer)->setFrameShape(QFrame::StyledPanel);
    auto* const presets_row = new QHBoxLayout(_presetsDrawer);
    presets_row->setContentsMargins(8, 4, 8, 4);
    presets_row->setSpacing(6);

    presets_row->addWidget(new QLabel(tr("Preset:"), _presetsDrawer));
    _presetCombo = new QComboBox(_presetsDrawer);
    _presetCombo->setObjectName(QStringLiteral("presetCombo"));
    _presetCombo->setMinimumWidth(140);
    _loadPresetBtn = new QPushButton(tr("Load"), _presetsDrawer);
    _loadPresetBtn->setObjectName(QStringLiteral("loadPresetButton"));
    _loadPresetBtn->setStyleSheet(compact_bar_btn_style);
    _savePresetBtn = new QPushButton(tr("Save..."), _presetsDrawer);
    _savePresetBtn->setObjectName(QStringLiteral("savePresetButton"));
    _savePresetBtn->setStyleSheet(compact_bar_btn_style);
    _delPresetBtn = new QPushButton(tr("Delete"), _presetsDrawer);
    _delPresetBtn->setObjectName(QStringLiteral("deletePresetButton"));
    _delPresetBtn->setStyleSheet(compact_bar_btn_style);

    auto* const recipe_divider = new QFrame(_presetsDrawer);
    recipe_divider->setFrameShape(QFrame::VLine);
    recipe_divider->setFrameShadow(QFrame::Sunken);

    _importRecipeBtn = new QPushButton(tr("Import JSON..."), _presetsDrawer);
    _importRecipeBtn->setObjectName(QStringLiteral("importRecipeButton"));
    _importRecipeBtn->setStyleSheet(compact_bar_btn_style);
    _importRecipeBtn->setToolTip(tr("Import a shareable .vchar64vice.json rip recipe"));
    _exportRecipeBtn = new QPushButton(tr("Export JSON..."), _presetsDrawer);
    _exportRecipeBtn->setObjectName(QStringLiteral("exportRecipeButton"));
    _exportRecipeBtn->setStyleSheet(compact_bar_btn_style);
    _exportRecipeBtn->setToolTip(tr("Export the active configuration as a .vchar64vice.json rip recipe"));

    presets_row->addWidget(_presetCombo);
    presets_row->addWidget(_loadPresetBtn);
    presets_row->addWidget(_savePresetBtn);
    presets_row->addWidget(_delPresetBtn);
    presets_row->addWidget(recipe_divider);
    presets_row->addWidget(_importRecipeBtn);
    presets_row->addWidget(_exportRecipeBtn);
    presets_row->addStretch(1);
    _presetsDrawer->setVisible(false);
    root_layout->addWidget(_presetsDrawer);

    // 4. Collapsible Interactive 64 KiB Visual Memory Map Panel with Legend (hidden by default).
    _memoryMapPanel = new QFrame(this);
    _memoryMapPanel->setObjectName(QStringLiteral("memoryMapPanel"));
    static_cast<QFrame*>(_memoryMapPanel)->setFrameShape(QFrame::StyledPanel);
    auto* const memory_panel_layout = new QVBoxLayout(_memoryMapPanel);
    memory_panel_layout->setContentsMargins(6, 4, 6, 4);
    memory_panel_layout->setSpacing(3);

    _memoryMapBar = new ViceMemoryMapBar(_memoryMapPanel);
    _memoryMapBar->setObjectName(QStringLiteral("viceMemoryMapBar"));
    memory_panel_layout->addWidget(_memoryMapBar);

    auto* const legend_row = new QHBoxLayout();
    legend_row->setContentsMargins(6, 0, 6, 0);
    legend_row->setSpacing(10);
    using vchar64::vice::MemoryRegionKind;
    legend_row->addWidget(MakeLegendChip(ViceMemoryMapBar::regionKindColor(MemoryRegionKind::kCharset), tr("Charset"), _memoryMapPanel));
    legend_row->addWidget(MakeLegendChip(ViceMemoryMapBar::regionKindColor(MemoryRegionKind::kScreenRam), tr("Screen RAM"), _memoryMapPanel));
    legend_row->addWidget(MakeLegendChip(ViceMemoryMapBar::regionKindColor(MemoryRegionKind::kMapData), tr("Map Data"), _memoryMapPanel));
    legend_row->addWidget(MakeLegendChip(ViceMemoryMapBar::regionKindColor(MemoryRegionKind::kBitmap), tr("Bitmap"), _memoryMapPanel));
    legend_row->addWidget(MakeLegendChip(ViceMemoryMapBar::regionKindColor(MemoryRegionKind::kCode6502), tr("6502 Code"), _memoryMapPanel));
    legend_row->addStretch(1);
    auto* const memory_hint = new QLabel(
        tr("$0000–$FFFF (4 x 16 KiB VIC Banks) · Click a region or drag pins (CS/SR/TL/MP)"),
        _memoryMapPanel);
    memory_hint->setFont(telemetry_muted_font);
    memory_hint->setStyleSheet(QStringLiteral("QLabel { color: palette(placeholderText); }"));
    legend_row->addWidget(memory_hint);
    memory_panel_layout->addLayout(legend_row);
    _memoryMapPanel->setVisible(false);
    root_layout->addWidget(_memoryMapPanel);

    // 5. 2-Column Studio Splitter (Auto-Detected Sidebar + 3 Workspace Tabs).
    _studioSplitter = new QSplitter(Qt::Horizontal, this);
    _studioSplitter->setObjectName(QStringLiteral("studioSplitter"));
    _studioSplitter->setChildrenCollapsible(false);

    _discoverySidebar = new ViceDiscoverySidebar(_studioSplitter);
    _discoverySidebar->setObjectName(QStringLiteral("viceDiscoverySidebar"));
    _discoverySidebar->setMapsSectionExpanded(false);

    _tabWidget = new QTabWidget(_studioSplitter);
    _tabWidget->setObjectName(QStringLiteral("viceTabWidget"));

    _charsetTab = new ViceCharsetTab(_tabWidget);
    _charsetTab->setObjectName(QStringLiteral("viceCharsetTab"));
    _tilesTab = new ViceTilesTab(_tabWidget);
    _tilesTab->setObjectName(QStringLiteral("viceTilesTab"));
    _mapTab = new ViceMapTab(_tabWidget);
    _mapTab->setObjectName(QStringLiteral("viceMapTab"));

    _tabWidget->addTab(_charsetTab, tr("Charset && Screen"));
    _tabWidget->addTab(_tilesTab, tr("Tiles && Bitmap"));
    _tabWidget->addTab(_mapTab, tr("Map"));
    _tabWidget->setCurrentIndex(kTabCharsetScreen);

    _studioSplitter->addWidget(_discoverySidebar);
    _studioSplitter->addWidget(_tabWidget);
    _studioSplitter->setStretchFactor(0, 0);
    _studioSplitter->setStretchFactor(1, 1);
    _studioSplitter->setSizes({ kSidebarDefaultWidthPx, kDefaultStudioWidthPx - kSidebarDefaultWidthPx });
    root_layout->addWidget(_studioSplitter, 1);

    // 6. Persistent Destination & Asset Checklist Footer.
    root_layout->addWidget(buildDestinationFooter());
}

QWidget* ImportVICEDialog::buildDestinationFooter()
{
    auto* const footer_box = new QFrame(this);
    footer_box->setObjectName(QStringLiteral("destinationFooterBox"));
    footer_box->setFrameShape(QFrame::StyledPanel);
    auto* const footer_layout = new QVBoxLayout(footer_box);
    footer_layout->setContentsMargins(10, 6, 10, 6);
    footer_layout->setSpacing(5);

    // Target radios (hidden when no active project is open to merge into).
    _targetRowWidget = new QWidget(footer_box);
    auto* const target_row = new QHBoxLayout(_targetRowWidget);
    target_row->setContentsMargins(0, 0, 0, 0);
    target_row->setSpacing(12);
    target_row->addWidget(new QLabel(tr("Destination:"), _targetRowWidget));

    auto* const target_group = new QButtonGroup(_targetRowWidget);
    _targetNewProjectRadio = new QRadioButton(tr("Create New Project"), _targetRowWidget);
    _targetNewProjectRadio->setObjectName(QStringLiteral("targetNewProjectRadio"));

    const QString project_label = (_activeState != nullptr)
        ? tr("Merge into Current Project (\"%1\")")
              .arg(_activeDocumentTitle.isEmpty() ? tr("(untitled)") : _activeDocumentTitle)
        : tr("Merge into Current Project (no open project)");
    _targetCurrentProjectRadio = new QRadioButton(project_label, _targetRowWidget);
    _targetCurrentProjectRadio->setObjectName(QStringLiteral("targetCurrentProjectRadio"));
    _targetCurrentProjectRadio->setEnabled(_activeState != nullptr);

    target_group->addButton(_targetNewProjectRadio, 0);
    target_group->addButton(_targetCurrentProjectRadio, 1);
    _targetNewProjectRadio->setChecked(true);

    target_row->addWidget(_targetNewProjectRadio);
    target_row->addWidget(_targetCurrentProjectRadio);
    target_row->addStretch(1);
    _targetRowWidget->setVisible(_activeState != nullptr);
    footer_layout->addWidget(_targetRowWidget);

    // Single-row Asset checklist (irrelevant unavailable items hidden automatically).
    auto* const assets_row = new QHBoxLayout();
    assets_row->setContentsMargins(0, 0, 0, 0);
    assets_row->setSpacing(14);
    assets_row->addWidget(new QLabel(tr("Include:"), footer_box));

    _footerCharsetCheck = new QCheckBox(tr("Charset (256 chars)"), footer_box);
    _footerCharsetCheck->setObjectName(QStringLiteral("footerCharsetCheck"));
    _footerCharsetCheck->setChecked(true);

    _footerTilesetCheck = new QCheckBox(tr("Tileset"), footer_box);
    _footerTilesetCheck->setObjectName(QStringLiteral("footerTilesetCheck"));
    _footerTilesetCheck->setChecked(false);

    _footerMaterialsCheck = new QCheckBox(tr("Materials (256 chars)"), footer_box);
    _footerMaterialsCheck->setObjectName(QStringLiteral("footerMaterialsCheck"));
    _footerMaterialsCheck->setChecked(false);

    _footerMapCheck = new QCheckBox(tr("Map (40x25)"), footer_box);
    _footerMapCheck->setObjectName(QStringLiteral("footerMapCheck"));
    _footerMapCheck->setChecked(true);

    _mapMergeModeWidget = new QWidget(footer_box);
    auto* const map_mode_layout = new QHBoxLayout(_mapMergeModeWidget);
    map_mode_layout->setContentsMargins(0, 0, 0, 0);
    map_mode_layout->setSpacing(8);
    auto* const map_mode_group = new QButtonGroup(_mapMergeModeWidget);
    _mapAddTabRadio = new QRadioButton(tr("New Map Tab"), _mapMergeModeWidget);
    _mapAddTabRadio->setObjectName(QStringLiteral("mapAddTabRadio"));
    _mapReplaceActiveRadio = new QRadioButton(tr("Replace Active Map"), _mapMergeModeWidget);
    _mapReplaceActiveRadio->setObjectName(QStringLiteral("mapReplaceActiveRadio"));
    _mapAddTabRadio->setChecked(true);
    map_mode_group->addButton(_mapAddTabRadio, 0);
    map_mode_group->addButton(_mapReplaceActiveRadio, 1);
    map_mode_layout->addWidget(_mapAddTabRadio);
    map_mode_layout->addWidget(_mapReplaceActiveRadio);

    _footerVicColorsCheck = new QCheckBox(tr("Colors"), footer_box);
    _footerVicColorsCheck->setObjectName(QStringLiteral("footerVicColorsCheck"));
    _footerVicColorsCheck->setToolTip(tr("Import VIC-II background and multicolor registers ($D021-$D024)"));
    _footerVicColorsCheck->setChecked(true);

    assets_row->addWidget(_footerCharsetCheck);
    assets_row->addWidget(_footerTilesetCheck);
    assets_row->addWidget(_footerMaterialsCheck);
    assets_row->addWidget(_footerMapCheck);
    assets_row->addWidget(_mapMergeModeWidget);
    assets_row->addWidget(_footerVicColorsCheck);
    assets_row->addStretch(1);
    footer_layout->addLayout(assets_row);

    _incompatibilityLabel = new QLabel(footer_box);
    _incompatibilityLabel->setObjectName(QStringLiteral("incompatibilityLabel"));
    _incompatibilityLabel->setStyleSheet(QStringLiteral("QLabel { color: #e5a54b; }"));
    _incompatibilityLabel->setWordWrap(true);
    _incompatibilityLabel->setVisible(false);
    footer_layout->addWidget(_incompatibilityLabel);

    auto* const action_row = new QHBoxLayout();
    action_row->setSpacing(8);
    _actionPlanLabel = new QLabel(tr("Select a VICE snapshot (.vsf) to import."), footer_box);
    _actionPlanLabel->setObjectName(QStringLiteral("actionPlanLabel"));
    _actionPlanLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _actionPlanLabel->setWordWrap(true);
    _cancelBtn = new QPushButton(tr("Cancel"), footer_box);
    _cancelBtn->setObjectName(QStringLiteral("cancelButton"));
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
    connectHeaderSignals();
    connectWorkspaceSignals();
    connectFooterSignals();
}

void ImportVICEDialog::connectHeaderSignals()
{
    connect(&_dragCoalesceTimer, &QTimer::timeout, this, &ImportVICEDialog::onDragCoalesceTimeout);

    // Top bars.
    connect(_browseBtn, &QPushButton::clicked, this, &ImportVICEDialog::onBrowseClicked);
    connect(_filepathEdit, &QLineEdit::editingFinished, this, &ImportVICEDialog::onFilepathEditingFinished);
    connect(_ramBankCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, &ImportVICEDialog::onRamBankChanged);
    connect(_toggleSidebarBtn, &QPushButton::clicked, this, [this](bool checked) {
        setSidebarVisibleExplicit(checked, true);
    });
    connect(_toggleMemoryMapBtn, &QPushButton::toggled, this, [this](bool checked) {
        if (_memoryMapPanel != nullptr) {
            _memoryMapPanel->setVisible(checked);
        }
    });
    connect(_togglePresetsBtn, &QPushButton::toggled, this, [this](bool checked) {
        if (_presetsDrawer != nullptr) {
            _presetsDrawer->setVisible(checked);
        }
    });
    connect(_loadPresetBtn, &QPushButton::clicked, this, &ImportVICEDialog::onLoadRipPreset);
    connect(_savePresetBtn, &QPushButton::clicked, this, &ImportVICEDialog::onSaveRipPreset);
    connect(_delPresetBtn, &QPushButton::clicked, this, &ImportVICEDialog::onDeleteRipPreset);
    connect(_importRecipeBtn, &QPushButton::clicked, this, &ImportVICEDialog::onImportRecipeClicked);
    connect(_exportRecipeBtn, &QPushButton::clicked, this, &ImportVICEDialog::onExportRecipeClicked);
    connect(_resetVicBtn, &QPushButton::clicked, this, &ImportVICEDialog::onResetToVicClicked);
    connect(_tabWidget, &QTabWidget::currentChanged, this, &ImportVICEDialog::onTabChanged);

    // 64 KiB Memory Map Bar.
    connect(_memoryMapBar, &ViceMemoryMapBar::regionActivated, this, &ImportVICEDialog::onMemoryMapRegionActivated);
    connect(_memoryMapBar, &ViceMemoryMapBar::pinClicked, this, &ImportVICEDialog::onMemoryMapPinClicked);
    connect(_memoryMapBar, &ViceMemoryMapBar::pinDragged, this, &ImportVICEDialog::onMemoryMapPinDragged);
    connect(_memoryMapBar, &ViceMemoryMapBar::pinDragFinished, this, &ImportVICEDialog::onMemoryMapPinDragFinished);

    // Smart Discovery Sidebar.
    connect(_discoverySidebar, &ViceDiscoverySidebar::activeVicActivated, this, &ImportVICEDialog::onActiveVicDiscoveryActivated);
    connect(_discoverySidebar, &ViceDiscoverySidebar::charsetDiscoveryActivated, this, &ImportVICEDialog::onCharsetDiscoveryActivated);
    connect(_discoverySidebar, &ViceDiscoverySidebar::paletteClusterActivated, this, &ImportVICEDialog::onPaletteClusterActivated);
    connect(_discoverySidebar, &ViceDiscoverySidebar::mapDiscoveryActivated, this, &ImportVICEDialog::onMapDiscoveryActivated);
    connect(_discoverySidebar, &ViceDiscoverySidebar::mapDuplicateHalfCropActivated, this, &ImportVICEDialog::onMapDuplicateHalfCropActivated);
    connect(_discoverySidebar, &ViceDiscoverySidebar::undoAutoApplyRequested, this, &ImportVICEDialog::onUndoAutoApplyRequested);
    connect(_discoverySidebar, &ViceDiscoverySidebar::becameVisible, this, &ImportVICEDialog::flushDeferredSidebarThumbnails);
}

void ImportVICEDialog::connectWorkspaceSignals()
{
    // Tab 1: Charset & Screen.
    connect(_charsetTab, &ViceCharsetTab::charsetAddressChanged, this, [this](int address) {
        vchar64::vice::ViceRipConfig config = _session.config();
        const int charset_max = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
        config.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(address, 0, charset_max));
        applyConfigChange(config);
    });
    connect(_charsetTab, &ViceCharsetTab::charsetAddressDragged, this, [this](int address) {
        vchar64::vice::ViceRipConfig config = _session.config();
        const int charset_max = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
        config.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(address, 0, charset_max));
        applyConfigChange(config, true);
    });
    connect(_charsetTab, &ViceCharsetTab::screenAddressChanged, this, [this](int address) {
        vchar64::vice::ViceRipConfig config = _session.config();
        const int screen_ram_max = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        config.screenRamAddress = static_cast<uint16_t>(std::clamp(address, 0, screen_ram_max));
        applyConfigChange(config);
    });
    connect(_charsetTab, &ViceCharsetTab::screenAddressDragged, this, [this](int address) {
        vchar64::vice::ViceRipConfig config = _session.config();
        const int screen_ram_max = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        config.screenRamAddress = static_cast<uint16_t>(std::clamp(address, 0, screen_ram_max));
        applyConfigChange(config, true);
    });
    connect(_charsetTab, &ViceCharsetTab::addressDragFinished, this, &ImportVICEDialog::flushPendingSync);
    connect(_charsetTab, &ViceCharsetTab::allowUnalignedToggled, this, &ImportVICEDialog::onAllowUnalignedToggled);
    connect(_charsetTab, &ViceCharsetTab::vicBankSelected, this, [this](int bank_index) {
        const int clamped_bank = std::clamp(bank_index, 0, 3);
        const int bank_base = clamped_bank * 0x4000;
        vchar64::vice::ViceRipConfig config = _session.config();
        const int charset_max = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
        const int screen_ram_max = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        config.charsetOrBitmapAddress = static_cast<uint16_t>(
            std::clamp(bank_base + (static_cast<int>(config.charsetOrBitmapAddress) & 0x3FFF), 0, charset_max));
        config.screenRamAddress = static_cast<uint16_t>(
            std::clamp(bank_base + (static_cast<int>(config.screenRamAddress) & 0x3FFF), 0, screen_ram_max));
        applyConfigChange(config);
    });
    connect(_charsetTab, &ViceCharsetTab::charModeChanged, this, [this](int combo_index) {
        vchar64::vice::ViceRipConfig config = _session.config();
        if (!config.pictureRipMode) {
            config.characterMode = static_cast<uint8_t>(std::clamp(combo_index, 0, 2));
            applyConfigChange(config);
        }
    });
    connect(_charsetTab, &ViceCharsetTab::fgModeChanged, this, [this](int combo_index) {
        vchar64::vice::ViceRipConfig config = _session.config();
        if (!config.pictureRipMode) {
            config.foregroundColorMode = static_cast<uint8_t>(
                vchar64::vice::ForegroundModeForLegacyComboIndex(combo_index));
            applyConfigChange(config);
        }
    });
    connect(_charsetTab, &ViceCharsetTab::customColorRamChanged, this, [this](bool enabled, int address) {
        vchar64::vice::ViceRipConfig config = _session.config();
        config.colorRamAddress = enabled ? std::clamp(address, 0, 0xFFFF) : -1;
        applyConfigChange(config);
    });
    connect(_charsetTab, &ViceCharsetTab::gridToggled, this, &ImportVICEDialog::onGridToggled);
    connect(_charsetTab, &ViceCharsetTab::crtPreviewToggled, this, &ImportVICEDialog::onCrtPreviewToggled);
    connect(_charsetTab, &ViceCharsetTab::swatchClicked, this, &ImportVICEDialog::onColorSwatchClicked);
    connect(_charsetTab, &ViceCharsetTab::resetColorsRequested, this, &ImportVICEDialog::onResetColorsClicked);
    connect(_charsetTab, &ViceCharsetTab::focusedPointerChanged, this, [this](ViceMemoryMapBar::PinKind kind) {
        _focusedTab1Pin = kind;
        refreshMemoryMapBarPins();
    });

    // Tab 2: Tiles & Bitmap.
    connect(_tilesTab, &ViceTilesTab::layoutModeChanged, this, [this](ViceTilesTab::LayoutMode mode) {
        vchar64::vice::ViceRipConfig config = _session.config();
        if (mode == ViceTilesTab::LayoutMode::kBitmap) {
            config.pictureRipMode = true;
            config.useTileTable = false;
            config.characterMode = static_cast<uint8_t>(
                _tilesTab->isBitmapMulticolorChecked()
                    ? State::CHARACTER_MODE_BITMAP_MULTICOLOR
                    : State::CHARACTER_MODE_BITMAP_HIRES);
            config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);
            config.mapRamAddress = -1;
            config.mapSize = QSize(40, 25);
        } else if (mode == ViceTilesTab::LayoutMode::kTileTable) {
            ExitBitmapModeToText(config);
            config.useTileTable = true;
            config.tileTableAddress = static_cast<uint16_t>(std::clamp(_tilesTab->rememberedTileTableAddress(), 0, 0xFFFF));
            config.tileSize = _tilesTab->rememberedTileSize();
            config.tileCount = _tilesTab->rememberedTileCount();
            config.tileLayout = _tilesTab->rememberedTileLayout();
            if (config.mapRamAddress < 0) {
                config.mapSize = LiveScreenMapDimensions(config);
            }
            {
                const QSignalBlocker block_tileset(_footerTilesetCheck);
                _footerTilesetCheck->setChecked(true);
            }
        } else {
            ExitBitmapModeToText(config);
            config.useTileTable = false;
            if (config.mapRamAddress < 0) {
                config.mapSize = QSize(40, 25);
            }
        }
        applyConfigChange(config);
        if (_validVICEFile && config.useTileTable && !config.pictureRipMode) {
            startPassBMapScan();
        } else {
            restorePassAMapDiscoveries();
        }
    });
    connect(_tilesTab, &ViceTilesTab::tileTableAddressChanged, this, [this](int address) {
        vchar64::vice::ViceRipConfig config = _session.config();
        config.tileTableAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        applyConfigChange(config);
        if (_validVICEFile && config.useTileTable && !config.pictureRipMode) {
            startPassBMapScan();
        }
    });
    connect(_tilesTab, &ViceTilesTab::tileTableAddressDragged, this, [this](int address) {
        vchar64::vice::ViceRipConfig config = _session.config();
        config.tileTableAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        applyConfigChange(config, true);
    });
    connect(_tilesTab, &ViceTilesTab::addressDragFinished, this, [this]() {
        flushPendingSync();
        const vchar64::vice::ViceRipConfig& config = _session.config();
        if (_validVICEFile && config.useTileTable && !config.pictureRipMode) {
            startPassBMapScan();
        }
    });
    connect(_tilesTab, &ViceTilesTab::tileGeometryChanged, this, [this](QSize tile_size, int tile_count, vchar64::vice::ViceTileLayout layout) {
        vchar64::vice::ViceRipConfig config = _session.config();
        config.tileSize = tile_size;
        config.tileCount = tile_count;
        config.tileLayout = layout;
        if (!config.pictureRipMode && config.useTileTable && config.mapRamAddress < 0) {
            config.mapSize = LiveScreenMapDimensions(config);
        }
        applyConfigChange(config);
        if (_validVICEFile && config.useTileTable && !config.pictureRipMode) {
            startPassBMapScan();
        }
    });
    connect(_tilesTab, &ViceTilesTab::bitmapAddressChanged, this, [this](int address) {
        vchar64::vice::ViceRipConfig config = _session.config();
        const int charset_max = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
        config.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(address, 0, charset_max));
        applyConfigChange(config);
    });
    connect(_tilesTab, &ViceTilesTab::bitmapScreenAddressChanged, this, [this](int address) {
        vchar64::vice::ViceRipConfig config = _session.config();
        const int screen_ram_max = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        config.screenRamAddress = static_cast<uint16_t>(std::clamp(address, 0, screen_ram_max));
        applyConfigChange(config);
    });
    connect(_tilesTab, &ViceTilesTab::bitmapModeChanged, this, [this](bool multicolor) {
        vchar64::vice::ViceRipConfig config = _session.config();
        if (config.pictureRipMode) {
            config.characterMode = static_cast<uint8_t>(
                multicolor
                    ? State::CHARACTER_MODE_BITMAP_MULTICOLOR
                    : State::CHARACTER_MODE_BITMAP_HIRES);
            applyConfigChange(config);
        }
    });
    connect(_tilesTab, &ViceTilesTab::standardScreenScrubStepped, this, [this](int delta_steps) {
        vchar64::vice::ViceRipConfig config = _session.config();
        const int screen_ram_max = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        const int step = _allowUnaligned ? 256 : 1024;
        const int next_screen_ram = std::clamp(
            static_cast<int>(config.screenRamAddress) + (delta_steps * step),
            0,
            screen_ram_max);
        config.screenRamAddress = static_cast<uint16_t>(next_screen_ram);
        applyConfigChange(config);
    });
    connect(_tilesTab, &ViceTilesTab::tileColorRamChanged, this, [this](bool enabled, int address) {
        vchar64::vice::ViceRipConfig config = _session.config();
        if (enabled && config.foregroundColorMode == static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR)) {
            config.foregroundColorMode = static_cast<uint8_t>(
                config.useTileTable ? State::FOREGROUND_COLOR_PER_TILE : State::FOREGROUND_COLOR_PER_CHAR_DEF);
        }
        config.tileOrCharColorRamAddress = enabled ? std::clamp(address, 0, 0xFFFF) : -1;
        applyConfigChange(config);
    });
    connect(_tilesTab, &ViceTilesTab::materialsRamChanged, this, [this](bool enabled, int address, bool high_nibble) {
        if (enabled) {
            const QSignalBlocker block_materials(_footerMaterialsCheck);
            _footerMaterialsCheck->setChecked(true);
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        config.charMaterialsRamAddress = enabled ? std::clamp(address, 0, 0xFFFF) : -1;
        config.charMaterialsHighNibble = high_nibble;
        applyConfigChange(config);
    });

    // Tab 3: World Map.
    connect(_mapTab, &ViceMapTab::mapSourceChanged, this, [this](bool custom_map) {
        vchar64::vice::ViceRipConfig config = _session.config();
        if (custom_map) {
            config.mapRamAddress = std::clamp(_mapTab->rememberedCustomMapAddress(), 0, 0xFFFF);
            config.mapSize = _mapTab->rememberedCustomMapSize();
            config.mapLayout = _mapTab->rememberedMapLayout();
            config.map16BitLE = _mapTab->isMap16BitChecked();
        } else {
            config.mapRamAddress = -1;
            config.mapSize = LiveScreenMapDimensions(config);
        }
        applyConfigChange(config);
    });
    connect(_mapTab, &ViceMapTab::mapAddressChanged, this, [this](int address) {
        vchar64::vice::ViceRipConfig config = _session.config();
        if (config.mapRamAddress >= 0) {
            config.mapRamAddress = std::clamp(address, 0, 0xFFFF);
            applyConfigChange(config);
        }
    });
    connect(_mapTab, &ViceMapTab::mapAddressDragged, this, [this](int address) {
        vchar64::vice::ViceRipConfig config = _session.config();
        if (config.mapRamAddress >= 0) {
            config.mapRamAddress = std::clamp(address, 0, 0xFFFF);
            applyConfigChange(config, true);
        }
    });
    connect(_mapTab, &ViceMapTab::addressDragFinished, this, &ImportVICEDialog::flushPendingSync);
    connect(_mapTab, &ViceMapTab::mapGeometryChanged, this, [this](QSize map_size, vchar64::vice::ViceMapLayout layout, bool map_16bit) {
        vchar64::vice::ViceRipConfig config = _session.config();
        const bool layout_changed = (config.mapLayout != layout);
        if (config.mapRamAddress >= 0) {
            config.mapSize = map_size;
            config.mapLayout = layout;
            config.map16BitLE = map_16bit;
            applyConfigChange(config);
            if (_validVICEFile && layout_changed && !config.pictureRipMode) {
                startPassBMapScan();
            }
        }
    });
    connect(_mapTab, &ViceMapTab::autoHeightRequested, this, [this]() {
        const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot = _session.snapshot();
        if (!_validVICEFile || !snapshot) {
            return;
        }
        vchar64::vice::ViceRipConfig config = _session.config();
        if (config.mapRamAddress < 0) {
            return;
        }
        const int max_tile_index = config.useTileTable ? std::max(0, config.tileCount - 1) : 255;
        const int estimated_height = vchar64::EstimateViceMapHeight(
            snapshot->ramBankData(config.ramBank),
            static_cast<uint16_t>(std::clamp(config.mapRamAddress, 0, 0xFFFF)),
            std::clamp(config.mapSize.width(), 1, kMaxUiMapDim),
            max_tile_index,
            config.map16BitLE);
        config.mapSize.setHeight(std::clamp(estimated_height, 1, kMaxUiMapDim));
        applyConfigChange(config);
    });
    connect(_mapTab, &ViceMapTab::scanMapsRequested, this, [this]() {
        if (_validVICEFile && !_session.config().pictureRipMode) {
            startPassBMapScan();
        }
    });
    connect(_mapTab, &ViceMapTab::showDiscoveredMapsRequested, this, [this]() {
        setSidebarVisibleExplicit(true, true);
    });
    connect(_mapTab, &ViceMapTab::screenScrubStepped, this, [this](int delta_steps) {
        vchar64::vice::ViceRipConfig config = _session.config();
        const int screen_ram_max = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        const int step = _allowUnaligned ? 256 : 1024;
        config.screenRamAddress = static_cast<uint16_t>(
            std::clamp(static_cast<int>(config.screenRamAddress) + (delta_steps * step), 0, screen_ram_max));
        applyConfigChange(config);
    });
    connect(_mapTab, &ViceMapTab::cropRectChanged, this, [this](std::optional<QRect> crop_rect) {
        vchar64::vice::ViceRipConfig config = _session.config();
        config.mapCropRect = crop_rect;
        applyConfigChange(config);
    });
    connect(_mapTab, &ViceMapTab::applySuggestedCropRequested, this, [this](const QRect& suggested_crop) {
        const vchar64::vice::ViceRipRecipe before_recipe = captureCurrentRecipe();
        vchar64::vice::ViceRipConfig config = _session.config();
        config.mapCropRect = suggested_crop;
        applyConfigChange(config);
        commitUndoAutoApplyIfChanged(before_recipe);
    });
    connect(_mapTab, &ViceMapTab::inspectTileRequested, this, [this](int tile_index) {
        const vchar64::vice::ViceRipConfig& config = _session.config();
        if (config.useTileTable && !config.pictureRipMode) {
            _tabWidget->setCurrentIndex(kTabTilesBitmap);
            _tilesTab->highlightTileIndex(tile_index);
        } else if (!config.pictureRipMode) {
            _tabWidget->setCurrentIndex(kTabCharsetScreen);
            _charsetTab->highlightCharIndex(tile_index);
        }
    });
    connect(_mapTab, &ViceMapTab::gridToggled, this, &ImportVICEDialog::onGridToggled);
    connect(_mapTab, &ViceMapTab::crtPreviewToggled, this, &ImportVICEDialog::onCrtPreviewToggled);
}

void ImportVICEDialog::connectFooterSignals()
{
    // Footer destination & checklist controls.
    connect(_targetNewProjectRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            onTargetRadioChanged();
        }
    });
    connect(_targetCurrentProjectRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            onTargetRadioChanged();
        }
    });
    connect(_footerCharsetCheck, &QCheckBox::toggled, this, [this](bool) {
        updateFooterSummaryAndButtons();
    });
    connect(_footerTilesetCheck, &QCheckBox::toggled, this, [this](bool) {
        updateFooterSummaryAndButtons();
    });
    connect(_footerMaterialsCheck, &QCheckBox::toggled, this, [this](bool) {
        updateFooterSummaryAndButtons();
    });
    connect(_footerMapCheck, &QCheckBox::toggled, this, [this](bool) {
        updateFooterSummaryAndButtons();
    });
    connect(_mapAddTabRadio, &QRadioButton::toggled, this, [this](bool) {
        updateFooterSummaryAndButtons();
    });
    connect(_mapReplaceActiveRadio, &QRadioButton::toggled, this, [this](bool) {
        updateFooterSummaryAndButtons();
    });
    connect(_footerVicColorsCheck, &QCheckBox::toggled, this, [this](bool) {
        updateFooterSummaryAndButtons();
    });

    connect(_cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(_importBtn, &QPushButton::clicked, this, &ImportVICEDialog::accept);
}

void ImportVICEDialog::applyInitialGeometry()
{
    const QByteArray saved_geometry = Preferences::getInstance().getViceDialogGeometry();
    if (!saved_geometry.isEmpty() && restoreGeometry(saved_geometry)) {
        return;
    }

    int target_width = kDefaultStudioWidthPx;
    int target_height = kDefaultStudioHeightPx;

    QScreen* const active_screen = (screen() != nullptr) ? screen() : QGuiApplication::primaryScreen();
    if (active_screen != nullptr) {
        const QRect available_geometry = active_screen->availableGeometry();
        if (available_geometry.width() > 0 && available_geometry.height() > 0) {
            target_width = std::min(target_width, available_geometry.width());
            target_height = std::min(target_height, available_geometry.height());
        }
    }

    resize(target_width, target_height);
}

void ImportVICEDialog::applyResponsiveSidebarState()
{
    if (_userToggledSidebarInSession || _discoverySidebar == nullptr) {
        return;
    }
    const bool should_show = _sidebarPrefVisible && (width() >= kSidebarAutoOpenThresholdPx);
    _discoverySidebar->setVisible(should_show);
    if (_toggleSidebarBtn != nullptr) {
        const QSignalBlocker blocker(_toggleSidebarBtn);
        _toggleSidebarBtn->setChecked(should_show);
    }
    if (_mapTab != nullptr) {
        _mapTab->setSidebarVisible(should_show);
    }
}

void ImportVICEDialog::setSidebarVisibleExplicit(bool visible, bool persist_preference)
{
    _userToggledSidebarInSession = true;
    _sidebarPrefVisible = visible;
    if (persist_preference) {
        Preferences::getInstance().setViceSidebarVisible(visible);
    }
    if (_discoverySidebar != nullptr) {
        _discoverySidebar->setVisible(visible);
    }
    if (_toggleSidebarBtn != nullptr) {
        const QSignalBlocker blocker(_toggleSidebarBtn);
        _toggleSidebarBtn->setChecked(visible);
    }
    if (_mapTab != nullptr) {
        _mapTab->setSidebarVisible(visible);
    }
    if (visible && _studioSplitter != nullptr) {
        const int total_width = std::max(width(), kSidebarDefaultWidthPx + 400);
        _studioSplitter->setSizes({ kSidebarDefaultWidthPx, std::max(320, total_width - kSidebarDefaultWidthPx) });
    }
    if (visible) {
        flushDeferredSidebarThumbnails();
    }
}

bool ImportVICEDialog::loadSnapshotFile(const QString& filepath)
{
    cancelAllAnalysis();
    _dragCoalesceTimer.stop();
    _dragInProgress = false;
    _sidebarThumbnailsDirty = false;

    const QFileInfo file_info(filepath);
    if (!file_info.exists() || !file_info.isFile()) {
        resetPreviewOnError(tr("Selected path is not a readable VICE snapshot file."));
        return false;
    }

    const vchar64::Result<std::shared_ptr<const vchar64::vice::ViceSnapshot>> loaded
        = vchar64::vice::ViceSnapshot::loadFromFile(filepath);
    if (!loaded.isOk()) {
        resetPreviewOnError(loaded.errorMessage());
        return false;
    }

    _validVICEFile = true;
    ++_snapshotLoadRevision;
    _undoAutoApplyRecipe.reset();
    _discoverySidebar->setCanUndoAutoApply(false);
    _lastAnalysisResult.reset();
    _lastPassBMapDiscoveries.clear();
    _hasPassBMapResults = false;
    _memoryMapBar->clearPageMap();
    _discoverySidebar->clearAnalysis();
    _mapTab->clearPreview();

    if (_labelError != nullptr) {
        _labelError->clear();
        _labelError->setVisible(false);
    }

    _session.setSnapshot(loaded.value());
    refreshRamBankCombo();
    applyDetectedVicDefaults(0);
    startPassAAnalysis();
    return true;
}

void ImportVICEDialog::resetPreviewOnError(const QString& message)
{
    cancelAllAnalysis();
    _dragCoalesceTimer.stop();
    _validVICEFile = false;
    _pendingUiRefresh = false;
    _dragInProgress = false;
    _sidebarThumbnailsDirty = false;
    _undoAutoApplyRecipe.reset();
    _lastAnalysisResult.reset();
    _lastPassBMapDiscoveries.clear();
    _hasPassBMapResults = false;

    _session.setSnapshot(nullptr);
    _memoryMapBar->clearPageMap();
    _memoryMapBar->setPins({ });
    _discoverySidebar->clearAnalysis();
    _discoverySidebar->setCanUndoAutoApply(false);
    _charsetTab->clearPreviews();
    _tilesTab->clearPreview();
    _mapTab->clearPreview();
    refreshRamBankCombo();

    if (_labelError != nullptr) {
        _labelError->setText(message);
        _labelError->setVisible(!message.isEmpty());
    }
    syncAllUiFromSession(0U);
}

void ImportVICEDialog::applyDetectedVicDefaults(int ram_bank)
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot = _session.snapshot();
    if (!snapshot) {
        return;
    }

    _allowUnaligned = false;
    const vchar64::vice::ViceRipConfig default_config = BuildStudioDefaultConfig(*snapshot, ram_bank);

    {
        const QSignalBlocker block_charset(_footerCharsetCheck);
        const QSignalBlocker block_tileset(_footerTilesetCheck);
        const QSignalBlocker block_materials(_footerMaterialsCheck);
        const QSignalBlocker block_map(_footerMapCheck);
        const QSignalBlocker block_vic_colors(_footerVicColorsCheck);

        _footerCharsetCheck->setChecked(true);
        _footerTilesetCheck->setChecked(false);
        _footerMaterialsCheck->setChecked(false);
        _footerMapCheck->setChecked(true);
        _footerVicColorsCheck->setChecked(true);
    }

    restorePassAMapDiscoveries();
    _session.setPaletteOverrides(vchar64::vice::VicePaletteOverrides { });
    _session.setConfig(default_config);
    _pendingUiRefresh = true;
    flushPendingSync();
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
    flushPendingSyncInternal(false);
}

void ImportVICEDialog::flushPendingSyncInternal(bool keep_drag_active)
{
    if (_dragCoalesceTimer.isActive()) {
        _dragCoalesceTimer.stop();
    }
    if (!keep_drag_active) {
        _dragInProgress = false;
    }

    uint32_t executed_stages = 0U;
    if (_validVICEFile && _session.snapshot()) {
        executed_stages = _session.syncDirtyStages();
    }

    if (executed_stages != 0U || _pendingUiRefresh) {
        _pendingUiRefresh = false;
        syncAllUiFromSession(executed_stages);
    }

    if (!keep_drag_active) {
        flushDeferredSidebarThumbnails();
    }
}

void ImportVICEDialog::onDragCoalesceTimeout()
{
    flushPendingSyncInternal(true);
}

// Defer rebuilding sidebar thumbnails during active 16 ms slider/pin drags or
// while the sidebar is collapsed, marking _sidebarThumbnailsDirty so thumbnails
// flush once on drag release or when ViceDiscoverySidebar::becameVisible() fires.
void ImportVICEDialog::requestSidebarThumbnailRefresh()
{
    if (!_validVICEFile || !_session.snapshot() || _discoverySidebar == nullptr) {
        _sidebarThumbnailsDirty = false;
        return;
    }
    if (_dragInProgress || !_discoverySidebar->isVisible()) {
        _sidebarThumbnailsDirty = true;
        return;
    }
    _sidebarThumbnailsDirty = false;
    const vchar64::vice::ViceRipConfig& config = _session.config();
    _discoverySidebar->refreshThumbnails(
        _session.previewState(),
        _session.snapshot().get(),
        config.ramBank,
        config.mapLayout,
        config.map16BitLE);
}

void ImportVICEDialog::flushDeferredSidebarThumbnails()
{
    if (_sidebarThumbnailsDirty) {
        requestSidebarThumbnailRefresh();
    }
}

void ImportVICEDialog::applyConfigChange(const vchar64::vice::ViceRipConfig& config, bool from_drag)
{
    _session.setConfig(config);
    if (from_drag) {
        _dragInProgress = true;
        scheduleCoalescedSync();
        return;
    }
    _dragInProgress = false;
    _pendingUiRefresh = true;
    flushPendingSync();
}

void ImportVICEDialog::syncAllUiFromSession(uint32_t executed_stages)
{
    const bool valid = _validVICEFile && (_session.snapshot() != nullptr);

    _presetCombo->setEnabled(valid);
    _loadPresetBtn->setEnabled(valid && _presetCombo->count() > 0);
    _savePresetBtn->setEnabled(valid);
    _delPresetBtn->setEnabled(valid && _presetCombo->count() > 0);
    _importRecipeBtn->setEnabled(valid);
    _exportRecipeBtn->setEnabled(valid);
    _resetVicBtn->setEnabled(valid);

    _charsetTab->syncFromSession(_session, _allowUnaligned, valid);
    _tilesTab->syncFromSession(_session, _allowUnaligned, valid);
    _mapTab->syncFromSession(_session, valid);

    refreshTelemetryBar();
    refreshMemoryMapBarPins();
    refreshMapDuplicateHalfBanner();

    _discoverySidebar->setTileTableActive(!_session.config().pictureRipMode && _session.config().useTileTable);
    constexpr uint32_t kThumbnailRefreshMask = vchar64::vice::StageMask(vchar64::vice::RipDirtyStage::kCharset)
        | vchar64::vice::StageMask(vchar64::vice::RipDirtyStage::kPalette)
        | vchar64::vice::StageMask(vchar64::vice::RipDirtyStage::kTileset);
    if (valid && ((executed_stages & kThumbnailRefreshMask) != 0U)) {
        requestSidebarThumbnailRefresh();
    }

    // Update merge-mode footer sub-control visibility.
    const bool show_merge_modes = (selectedTarget() == ViceImportTarget::kCurrentProject);
    _mapMergeModeWidget->setVisible(show_merge_modes);

    updateFooterSummaryAndButtons();
}

void ImportVICEDialog::refreshTelemetryBar()
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot = _session.snapshot();
    if (!_validVICEFile || !snapshot) {
        _telemetryLine1->setText(
            tr("No VICE snapshot loaded. Browse for a .vsf file to inspect RAM, tiles, and bitmaps."));
        _telemetryLine1->setToolTip(QString());
        _telemetryLine2->setText(tr("BG $00 · MC1 $00 · MC2 $00 · BG3 $00"));
        return;
    }

    const vchar64::vice::ViceSnapshotInfo& info = snapshot->info();
    const std::array<uint8_t, 64>& raw_registers = snapshot->rawVicRegisters();
    const QString machine_tag = info.isC128
        ? tr("[C128 B%1]").arg(_session.config().ramBank)
        : QStringLiteral("[C64]");
    const QString seuck_tag = info.isSeuck ? QStringLiteral(" [SEUCK]") : QString();
    const unsigned int bank_start = static_cast<unsigned int>(info.vicBank) * 0x4000U;
    const unsigned int bank_end = bank_start + 0x3FFFU;

    _telemetryLine1->setText(
        tr("%1%2 %3 · VIC Bank %4 (%5–%6)")
            .arg(machine_tag, seuck_tag, VideoModeDisplayName(info.detectedVideoMode))
            .arg(static_cast<int>(info.vicBank))
            .arg(FormatHex4(bank_start), FormatHex4(bank_end)));
    _telemetryLine1->setToolTip(
        tr("Hardware VIC-II Registers: $D011=%1  $D016=%2  $D018=%3")
            .arg(FormatHex2(raw_registers[0x11U]))
            .arg(FormatHex2(raw_registers[0x16U]))
            .arg(FormatHex2(raw_registers[0x18U])));

    _telemetryLine2->setText(
        tr("BG %1 · MC1 %2 · MC2 %3 · BG3 %4")
            .arg(FormatHex2(raw_registers[0x21U] & 0x0FU))
            .arg(FormatHex2(raw_registers[0x22U] & 0x0FU))
            .arg(FormatHex2(raw_registers[0x23U] & 0x0FU))
            .arg(FormatHex2(raw_registers[0x24U] & 0x0FU)));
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
    const ViceMemoryMapBar::PinKind active_pin = activePinForCurrentTab();
    const int tile_bytes = config.tileCount * std::max(1, config.tileSize.width()) * std::max(1, config.tileSize.height());
    const int map_bytes = std::max(1, config.mapSize.width())
        * std::max(1, config.mapSize.height())
        * ((config.mapRamAddress >= 0 && config.map16BitLE) ? 2 : 1);
    const uint16_t map_address = (config.mapRamAddress >= 0)
        ? static_cast<uint16_t>(std::clamp(config.mapRamAddress, 0, 0xFFFF))
        : config.screenRamAddress;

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
    pins.push_back(ViceMemoryMapBar::MemoryPin {
        ViceMemoryMapBar::PinKind::kTileTable,
        config.tileTableAddress,
        tile_bytes,
        !config.pictureRipMode && config.useTileTable,
        active_pin == ViceMemoryMapBar::PinKind::kTileTable,
    });
    pins.push_back(ViceMemoryMapBar::MemoryPin {
        ViceMemoryMapBar::PinKind::kMapData,
        map_address,
        map_bytes,
        !config.pictureRipMode,
        active_pin == ViceMemoryMapBar::PinKind::kMapData,
    });

    _memoryMapBar->setPins(pins);
    _memoryMapBar->setActivePin(active_pin);
}

void ImportVICEDialog::refreshRamBankCombo()
{
    if (_ramBankCombo == nullptr || _ramBankLabel == nullptr) {
        return;
    }
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot = _session.snapshot();
    const bool show_banks = _validVICEFile && snapshot && (snapshot->ramBankCount() > 1);
    _ramBankLabel->setVisible(show_banks);
    _ramBankCombo->setVisible(show_banks);

    const QSignalBlocker blocker(_ramBankCombo);
    _ramBankCombo->clear();
    if (!show_banks) {
        return;
    }
    const int bank_count = snapshot->ramBankCount();
    for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
        const QString label = snapshot->isRamBankNonEmpty(bank_index)
            ? tr("Bank %1").arg(bank_index)
            : tr("Bank %1 (empty)").arg(bank_index);
        _ramBankCombo->addItem(label, bank_index);
    }
    const int active_bank = std::clamp(_session.config().ramBank, 0, bank_count - 1);
    _ramBankCombo->setCurrentIndex(active_bank);
}

void ImportVICEDialog::refreshPresetCombo()
{
    if (_presetCombo == nullptr) {
        return;
    }
    _presetCombo->clear();
    _presetCombo->addItems(Preferences::getInstance().getViceRipPresetNames());
}

void ImportVICEDialog::refreshMapDuplicateHalfBanner()
{
    if (_mapTab == nullptr) {
        return;
    }
    const vchar64::vice::ViceRipConfig& config = _session.config();
    const bool has_crop = _session.effectiveMapCropRect().has_value();
    if (!_validVICEFile || config.pictureRipMode || config.mapRamAddress < 0) {
        _mapTab->setSuggestedDuplicateHalfDiscovery(std::nullopt, has_crop);
        return;
    }

    const std::vector<vchar64::vice::MapDiscovery>* source_list = nullptr;
    if (_hasPassBMapResults) {
        source_list = &_lastPassBMapDiscoveries;
    } else if (_lastAnalysisResult.has_value()) {
        source_list = &_lastAnalysisResult->mapDiscoveries;
    }
    if (source_list == nullptr) {
        _mapTab->setSuggestedDuplicateHalfDiscovery(std::nullopt, has_crop);
        return;
    }

    for (const vchar64::vice::MapDiscovery& discovery : *source_list) {
        if (discovery.isDuplicateHalf
            && discovery.suggestedUniqueCrop.has_value()
            && static_cast<int>(discovery.address) == config.mapRamAddress
            && QSize(discovery.width, discovery.height) == config.mapSize) {
            _mapTab->setSuggestedDuplicateHalfDiscovery(discovery, has_crop);
            return;
        }
    }
    _mapTab->setSuggestedDuplicateHalfDiscovery(std::nullopt, has_crop);
}

void ImportVICEDialog::updateFooterSummaryAndButtons()
{
    const State* const preview_state = _session.previewState();
    const vchar64::vice::ViceRipConfig& config = _session.config();
    const bool is_bitmap = _validVICEFile && (preview_state != nullptr) && preview_state->isBitmapMode();
    const bool is_tile_table = _validVICEFile && !is_bitmap && config.useTileTable;
    const bool has_materials = _validVICEFile && !is_bitmap && (config.charMaterialsRamAddress >= 0);

    _footerCharsetCheck->setText(
        is_bitmap ? tr("Bitmap (1,000 chars / 8 KiB)") : tr("Charset (256 chars)"));
    if (is_tile_table && preview_state != nullptr) {
        const State::TileProperties tile_properties = preview_state->getTileProperties();
        _footerTilesetCheck->setText(
            tr("Tileset (%1 x %2x%3)")
                .arg(preview_state->maxTiles())
                .arg(tile_properties.size.width())
                .arg(tile_properties.size.height()));
    } else {
        _footerTilesetCheck->setText(tr("Tileset"));
    }
    _footerMaterialsCheck->setText(
        has_materials ? tr("Materials (256 chars)") : tr("Materials (none)"));

    const QSize preview_map_size = (_validVICEFile && preview_state != nullptr)
        ? preview_state->getMapSize()
        : QSize(40, 25);
    const std::optional<QRect> active_crop = _session.effectiveMapCropRect();
    const QSize effective_map_size = active_crop.has_value() ? active_crop->size() : preview_map_size;
    const QString map_dimensions_text = active_crop.has_value()
        ? tr("%1x%2 (cropped from %3x%4)")
              .arg(effective_map_size.width())
              .arg(effective_map_size.height())
              .arg(preview_map_size.width())
              .arg(preview_map_size.height())
        : tr("%1x%2").arg(preview_map_size.width()).arg(preview_map_size.height());
    _footerMapCheck->setText(tr("Map (%1)").arg(map_dimensions_text));

    const bool is_current_project = (selectedTarget() == ViceImportTarget::kCurrentProject);

    vchar64::ViceMergeCompatibility compatibility;
    if (_validVICEFile && preview_state != nullptr && is_current_project && _activeState != nullptr) {
        vchar64::ViceMergePayload probe;
        probe.isBitmapSource = preview_state->isBitmapMode();
        probe.mapSize = effective_map_size;
        probe.tileProperties = preview_state->getTileProperties();
        compatibility = vchar64::CheckViceMergeCompatibility(*_activeState, probe);
    }

    if (is_current_project) {
        _footerCharsetCheck->setEnabled(_validVICEFile && compatibility.canMergeCharset);
        const bool tileset_can_merge = _validVICEFile
            && compatibility.canMergeTileset
            && (is_tile_table
                || (!compatibility.canMergeMap && compatibility.canMergeMapIfTilesetImported)
                || (!is_bitmap && config.tileOrCharColorRamAddress >= 0));
        _footerTilesetCheck->setEnabled(tileset_can_merge);
        _footerTilesetCheck->setVisible(tileset_can_merge || is_tile_table);
        if (!is_tile_table && tileset_can_merge) {
            _footerTilesetCheck->setText(tr("Tileset (1x1)"));
        }
        _footerMaterialsCheck->setEnabled(_validVICEFile && has_materials && compatibility.canMergeMaterials);
        _footerMaterialsCheck->setVisible(has_materials);
        const bool tileset_selected = _footerTilesetCheck->isEnabled() && _footerTilesetCheck->isChecked();
        const bool map_can_merge = compatibility.canMergeMap
            || (tileset_selected && compatibility.canMergeTileset && compatibility.canMergeMapIfTilesetImported);
        _footerMapCheck->setEnabled(_validVICEFile && map_can_merge);
        _footerVicColorsCheck->setEnabled(_validVICEFile && compatibility.canMergeVicColors);
        _footerVicColorsCheck->setText(
            compatibility.vicColorsBgOnly
                ? tr("Background Color ($D021)")
                : tr("Colors"));
        const bool hide_resolved_tile_mismatch = !compatibility.canMergeMap
            && map_can_merge
            && compatibility.canMergeCharset;
        _incompatibilityLabel->setText(compatibility.incompatibilityReason);
        _incompatibilityLabel->setVisible(
            _validVICEFile && !compatibility.incompatibilityReason.isEmpty() && !hide_resolved_tile_mismatch);
    } else {
        _footerCharsetCheck->setEnabled(_validVICEFile);
        _footerTilesetCheck->setEnabled(_validVICEFile && is_tile_table);
        _footerTilesetCheck->setVisible(is_tile_table);
        _footerMaterialsCheck->setEnabled(_validVICEFile && has_materials);
        _footerMaterialsCheck->setVisible(has_materials);
        _footerMapCheck->setEnabled(
            _validVICEFile
            && (!is_bitmap || _footerCharsetCheck->isChecked())
            && (!is_tile_table || _footerTilesetCheck->isChecked()));
        _footerVicColorsCheck->setEnabled(_validVICEFile);
        _footerVicColorsCheck->setText(tr("Colors"));
        _incompatibilityLabel->clear();
        _incompatibilityLabel->setVisible(false);
    }

    const bool map_checked = _footerMapCheck->isEnabled() && _footerMapCheck->isChecked();
    _mapAddTabRadio->setEnabled(map_checked);
    _mapReplaceActiveRadio->setEnabled(map_checked);

    _importBtn->setText(
        is_current_project ? tr("Import into Project") : tr("Import as New Project"));

    if (!_validVICEFile || preview_state == nullptr) {
        _actionPlanLabel->setText(tr("Plan: Select a valid VICE snapshot (.vsf) to import."));
        _importBtn->setEnabled(false);
        return;
    }

    const bool want_charset = _footerCharsetCheck->isEnabled() && _footerCharsetCheck->isChecked();
    const bool want_tileset = _footerTilesetCheck->isEnabled() && _footerTilesetCheck->isChecked();
    const bool want_materials = _footerMaterialsCheck->isEnabled() && _footerMaterialsCheck->isChecked();
    const bool want_map = _footerMapCheck->isEnabled() && _footerMapCheck->isChecked();
    const bool want_vic_colors = _footerVicColorsCheck->isEnabled() && _footerVicColorsCheck->isChecked();

    QStringList plan_items;
    QStringList warnings;

    if (!is_current_project) {
        if (want_charset) {
            plan_items.append(is_bitmap ? tr("Bitmap (1,000 chars)") : tr("Charset (256 chars)"));
        }
        if (want_tileset) {
            const State::TileProperties tile_properties = preview_state->getTileProperties();
            plan_items.append(
                tr("Tileset (%1 x %2x%3)")
                    .arg(preview_state->maxTiles())
                    .arg(tile_properties.size.width())
                    .arg(tile_properties.size.height()));
        }
        if (want_materials) {
            plan_items.append(tr("Materials"));
        }
        if (want_map) {
            plan_items.append(tr("Map (%1)").arg(map_dimensions_text));
        }
        if (want_vic_colors) {
            plan_items.append(tr("VIC Colors"));
        }

        if (plan_items.isEmpty()) {
            _actionPlanLabel->setText(tr("Plan: Select at least one asset to create a new project."));
            _importBtn->setEnabled(false);
        } else {
            _actionPlanLabel->setText(
                tr("Plan: Create new project with %1.").arg(plan_items.join(QStringLiteral(", "))));
            _importBtn->setEnabled(true);
        }
        return;
    }

    // Current Project merge plan.
    if (want_charset) {
        plan_items.append(tr("replace Charset (256 chars)"));
    }
    if (want_tileset) {
        const State::TileProperties tile_properties = preview_state->getTileProperties();
        plan_items.append(
            tr("replace Tileset (%1 x %2x%3)")
                .arg(preview_state->maxTiles())
                .arg(tile_properties.size.width())
                .arg(tile_properties.size.height()));
    }
    if (want_materials) {
        plan_items.append(tr("replace Materials"));
    }
    if (want_map) {
        if (_mapReplaceActiveRadio->isChecked()) {
            plan_items.append(tr("replace active map (%1)").arg(map_dimensions_text));
            if (_activeState != nullptr && _activeState->getMapSize() != effective_map_size) {
                const QSize current_size = _activeState->getMapSize();
                warnings.append(
                    tr("Will resize active map from %1x%2 to %3x%4.")
                        .arg(current_size.width())
                        .arg(current_size.height())
                        .arg(effective_map_size.width())
                        .arg(effective_map_size.height()));
            }
        } else {
            plan_items.append(tr("add new %1 map tab").arg(map_dimensions_text));
        }
    }
    if (want_vic_colors) {
        plan_items.append(compatibility.vicColorsBgOnly ? tr("update $D021") : tr("update VIC colors"));
    }

    if (plan_items.isEmpty()) {
        _actionPlanLabel->setText(tr("Plan: Select at least one compatible asset to merge."));
        _importBtn->setEnabled(false);
        return;
    }

    const QString target_name = QStringLiteral("\"%1\"")
                                    .arg(_activeDocumentTitle.isEmpty() ? tr("(untitled)") : _activeDocumentTitle);
    QString summary = tr("Plan: %1 into %2 (1 Undo step).").arg(plan_items.join(QStringLiteral(", ")), target_name);
    if (!warnings.isEmpty()) {
        summary.append(QStringLiteral(" "));
        summary.append(warnings.join(QStringLiteral(" ")));
    }
    _actionPlanLabel->setText(summary);
    _importBtn->setEnabled(true);
}

void ImportVICEDialog::cancelAllAnalysis()
{
    ++_passAGeneration;
    ++_passBGeneration;
    if (_activePassACancel) {
        _activePassACancel->store(true, std::memory_order_relaxed);
    }
    if (_activePassBCancel) {
        _activePassBCancel->store(true, std::memory_order_relaxed);
    }
    _passAInFlight = false;
    _passBInFlight = false;
    _analysisPool.clear();
}

void ImportVICEDialog::cancelPassBAnalysis()
{
    ++_passBGeneration;
    if (_activePassBCancel) {
        _activePassBCancel->store(true, std::memory_order_relaxed);
    }
    _passBInFlight = false;
}

void ImportVICEDialog::restorePassAMapDiscoveries()
{
    const bool had_pass_b = _hasPassBMapResults || _passBInFlight;
    cancelPassBAnalysis();
    _hasPassBMapResults = false;
    _lastPassBMapDiscoveries.clear();
    if (!had_pass_b) {
        return;
    }
    if (_lastAnalysisResult.has_value() && _discoverySidebar != nullptr) {
        const bool is_pass_a = true;
        _discoverySidebar->setMapDiscoveries(_lastAnalysisResult->mapDiscoveries, is_pass_a);
        if (!_passAInFlight) {
            _discoverySidebar->setScanning(false);
        }
        requestSidebarThumbnailRefresh();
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
    _lastPassBMapDiscoveries.clear();
    _lastAnalysisResult.reset();
    _memoryMapBar->clearPageMap();
    _discoverySidebar->clearAnalysis();
    refreshMapDuplicateHalfBanner();

    // Pin live Active VIC-II telemetry immediately before Pass-A finishes.
    const vchar64::vice::ActiveVicSummary active_vic = vchar64::vice::BuildActiveVicSummary(*snapshot);
    _discoverySidebar->setActiveVicSummary(active_vic, snapshot->info().isC128, ram_bank);
    _discoverySidebar->setScanning(true, tr("Scanning 64 KiB RAM..."));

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

void ImportVICEDialog::startPassBMapScan()
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot> snapshot = _session.snapshot();
    if (!_validVICEFile || !snapshot) {
        return;
    }

    cancelPassBAnalysis();
    const uint64_t generation = _passBGeneration;
    const vchar64::vice::ViceRipConfig config = _session.config();
    const int ram_bank = config.ramBank;
    const int max_tile_index = config.useTileTable ? std::max(0, config.tileCount - 1) : 255;
    const vchar64::vice::ViceMapLayout map_layout = config.mapLayout;

    std::vector<std::pair<int, int>> exclude_ranges;
    exclude_ranges.emplace_back(static_cast<int>(config.charsetOrBitmapAddress), config.pictureRipMode ? 8000 : 2048);
    if (config.useTileTable) {
        const int tile_bytes = config.tileCount
            * std::max(1, config.tileSize.width())
            * std::max(1, config.tileSize.height());
        exclude_ranges.emplace_back(static_cast<int>(config.tileTableAddress), tile_bytes);
    }
    if (_lastAnalysisResult.has_value() && _lastAnalysisResult->ramBank == ram_bank) {
        // Mirror Pass A's exclusions so discovered charsets do not masquerade as level maps.
        for (const vchar64::vice::CharsetDiscovery& charset_discovery : _lastAnalysisResult->charsets) {
            exclude_ranges.emplace_back(static_cast<int>(charset_discovery.address), 2048);
        }
    }

    auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
    _activePassBCancel = cancel_flag;
    _passBInFlight = true;
    _discoverySidebar->setScanning(true, tr("Scanning RAM for maps..."));

    QObject* const receiver = this;
    QPointer<ImportVICEDialog> weak_self(this);
    _analysisPool.start([receiver, weak_self, snapshot, ram_bank, max_tile_index, map_layout, exclude_ranges = std::move(exclude_ranges), generation, cancel_flag]() {
        if (cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        vchar64::vice::ViceMapScanResult scan_result = vchar64::vice::ScanViceMapDiscoveries(
            *snapshot,
            ram_bank,
            max_tile_index,
            map_layout,
            exclude_ranges,
            cancel_flag.get());
        if (scan_result.wasCanceled || cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        QMetaObject::invokeMethod(
            receiver,
            [weak_self, generation, scan_result = std::move(scan_result)]() mutable {
                if (weak_self.isNull() || weak_self->_passBGeneration != generation) {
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
    _discoverySidebar->setAnalysisResult(*_lastAnalysisResult);

    // Preserve fresher Pass-B map discoveries if Pass B already completed.
    if (_hasPassBMapResults) {
        const bool is_pass_a = false;
        _discoverySidebar->setMapDiscoveries(_lastPassBMapDiscoveries, is_pass_a);
        if (!_lastPassBMapDiscoveries.empty()) {
            _discoverySidebar->setMapsSectionExpanded(true);
        }
    }
    if (_passBInFlight) {
        _discoverySidebar->setScanning(true, tr("Scanning RAM for maps..."));
    }

    const vchar64::vice::ViceRipConfig& config = _session.config();
    _discoverySidebar->setTileTableActive(!config.pictureRipMode && config.useTileTable);
    requestSidebarThumbnailRefresh();
    refreshMapDuplicateHalfBanner();
}

void ImportVICEDialog::onPassBMapScanFinished(vchar64::vice::ViceMapScanResult scan_result)
{
    _passBInFlight = false;
    if (!_validVICEFile || !_session.snapshot()) {
        return;
    }

    _hasPassBMapResults = true;
    _lastPassBMapDiscoveries = std::move(scan_result.mapDiscoveries);
    const bool is_pass_a = false;
    _discoverySidebar->setMapDiscoveries(_lastPassBMapDiscoveries, is_pass_a);
    if (!_lastPassBMapDiscoveries.empty()) {
        _discoverySidebar->setMapsSectionExpanded(true);
    }
    if (!_passAInFlight) {
        _discoverySidebar->setScanning(false);
    }

    requestSidebarThumbnailRefresh();
    refreshMapDuplicateHalfBanner();
}

ViceMemoryMapBar::PinKind ImportVICEDialog::activePinForCurrentTab() const noexcept
{
    const int tab_index = (_tabWidget != nullptr) ? _tabWidget->currentIndex() : kTabCharsetScreen;
    const vchar64::vice::ViceRipConfig& config = _session.config();
    if (tab_index == kTabCharsetScreen) {
        return _focusedTab1Pin;
    }
    if (tab_index == kTabTilesBitmap) {
        if (config.useTileTable && !config.pictureRipMode) {
            return ViceMemoryMapBar::PinKind::kTileTable;
        }
        return config.pictureRipMode ? ViceMemoryMapBar::PinKind::kCharset : ViceMemoryMapBar::PinKind::kScreenRam;
    }
    return (config.mapRamAddress >= 0) ? ViceMemoryMapBar::PinKind::kMapData : ViceMemoryMapBar::PinKind::kScreenRam;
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
    const std::optional<vchar64::vice::ViceRipRecipe> before_recipe = record_undo
        ? std::optional<vchar64::vice::ViceRipRecipe>(captureCurrentRecipe())
        : std::nullopt;

    const int previous_ram_bank = _session.config().ramBank;
    vchar64::vice::ViceRipConfig config = recipe.config;
    if (!config.pictureRipMode) {
        ExitBitmapModeToText(config);
    }

    if (const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot = _session.snapshot()) {
        config.ramBank = std::clamp(config.ramBank, 0, std::max(0, snapshot->ramBankCount() - 1));
    }

    _allowUnaligned = vchar64::vice::RecipeRequiresUnalignedAddresses(config);

    {
        const QSignalBlocker block_tileset(_footerTilesetCheck);
        const QSignalBlocker block_materials(_footerMaterialsCheck);

        _footerTilesetCheck->setChecked(!config.pictureRipMode && config.useTileTable);
        _footerMaterialsCheck->setChecked(!config.pictureRipMode && (config.charMaterialsRamAddress >= 0));
    }

    // Apply map address/size before mapCropRect because ViceRipSession clears
    // any stale crop whenever mapRamAddress or mapSize changes in setConfig().
    const std::optional<QRect> target_crop = config.mapCropRect;
    config.mapCropRect.reset();
    _session.setPaletteOverrides(recipe.paletteOverrides);
    _session.setConfig(config);
    if (target_crop.has_value()) {
        config.mapCropRect = target_crop;
        _session.setConfig(config);
    }
    _pendingUiRefresh = true;
    flushPendingSync();
    refreshRamBankCombo();
    if (before_recipe.has_value()) {
        commitUndoAutoApplyIfChanged(*before_recipe);
    }

    if (_validVICEFile && _session.snapshot()) {
        const bool bank_changed = (previous_ram_bank != _session.config().ramBank);
        if (bank_changed) {
            startPassAAnalysis();
        }
        if (config.useTileTable && !config.pictureRipMode) {
            startPassBMapScan();
        } else if (!bank_changed) {
            restorePassAMapDiscoveries();
        }
    }
}

void ImportVICEDialog::commitUndoAutoApplyIfChanged(
    const vchar64::vice::ViceRipRecipe& before_recipe)
{
    if (captureCurrentRecipe() == before_recipe) {
        return;
    }
    _undoAutoApplyRecipe = before_recipe;
    if (_discoverySidebar != nullptr) {
        _discoverySidebar->setCanUndoAutoApply(true);
    }
}

void ImportVICEDialog::applyAddressToPin(
    ViceMemoryMapBar::PinKind kind,
    uint16_t address,
    bool from_drag)
{
    if (!_validVICEFile) {
        return;
    }
    vchar64::vice::ViceRipConfig config = _session.config();
    const int raw_address = static_cast<int>(address);

    switch (kind) {
    case ViceMemoryMapBar::PinKind::kCharset: {
        const int aligned_charset = _allowUnaligned
            ? std::clamp(raw_address, 0, 0xFFFF)
            : AlignAddressDown(raw_address, 2048, kMaxCharsetOffset);
        config.charsetOrBitmapAddress = static_cast<uint16_t>(aligned_charset);
        _focusedTab1Pin = ViceMemoryMapBar::PinKind::kCharset;
        break;
    }
    case ViceMemoryMapBar::PinKind::kScreenRam: {
        const int aligned_screen_ram = _allowUnaligned
            ? std::clamp(raw_address, 0, 0xFFFF)
            : AlignAddressDown(raw_address, 1024, kMaxScreenRamOffset);
        config.screenRamAddress = static_cast<uint16_t>(aligned_screen_ram);
        _focusedTab1Pin = ViceMemoryMapBar::PinKind::kScreenRam;
        break;
    }
    case ViceMemoryMapBar::PinKind::kTileTable:
        ExitBitmapModeToText(config);
        config.useTileTable = true;
        config.tileTableAddress = address;
        if (config.mapRamAddress < 0) {
            config.mapSize = LiveScreenMapDimensions(config);
        }
        break;
    case ViceMemoryMapBar::PinKind::kMapData:
        ExitBitmapModeToText(config);
        config.mapRamAddress = raw_address;
        if (_session.config().mapRamAddress < 0) {
            config.mapSize = _mapTab->rememberedCustomMapSize();
        }
        break;
    }

    _session.setConfig(config);
    if (from_drag) {
        _dragInProgress = true;
        scheduleCoalescedSync();
    } else {
        _dragInProgress = false;
        _pendingUiRefresh = true;
        flushPendingSync();
    }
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

    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snapshot = _session.snapshot();
    const QString default_map_name = (snapshot && snapshot->isLiveCapture())
        ? tr("VICE Live")
        : QFileInfo(_filepath).baseName();

    vchar64::ViceMergeSelection selection;
    selection.importCharset = _footerCharsetCheck->isEnabled() && _footerCharsetCheck->isChecked();
    selection.importTileset = _footerTilesetCheck->isEnabled() && _footerTilesetCheck->isChecked();
    selection.importMaterials = _footerMaterialsCheck->isEnabled() && _footerMaterialsCheck->isChecked();
    selection.importMap = _footerMapCheck->isEnabled() && _footerMapCheck->isChecked();
    selection.mapMode = _mapReplaceActiveRadio->isChecked()
        ? vchar64::ViceMapMergeMode::kReplaceActiveMap
        : vchar64::ViceMapMergeMode::kAddNewMapTab;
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

    vchar64::ViceMergePayload payload = _session.buildFinalizedMergePayload(selection);
    _finalizedMergePayload = std::move(payload);
    _finalizedMergeSelection = std::move(selection);
    return vchar64::Result<void>::ok();
}

void ImportVICEDialog::onBrowseClicked()
{
    const QString initial_directory = Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Snapshot);
    const QString picked = QFileDialog::getOpenFileName(
        this,
        tr("Select VICE Snapshot"),
        initial_directory,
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
    _undoAutoApplyRecipe.reset();
    _discoverySidebar->setCanUndoAutoApply(false);
    applyConfigChange(config);
    startPassAAnalysis();
    if (config.useTileTable && !config.pictureRipMode) {
        startPassBMapScan();
    }
}

void ImportVICEDialog::onTabChanged(int index)
{
    if (index == kTabMap && _discoverySidebar != nullptr) {
        _discoverySidebar->setMapsSectionExpanded(true);
    }
    refreshMemoryMapBarPins();
}

void ImportVICEDialog::onAllowUnalignedToggled(bool checked)
{
    _allowUnaligned = checked;
    vchar64::vice::ViceRipConfig config = _session.config();
    if (!checked) {
        config.charsetOrBitmapAddress = static_cast<uint16_t>(
            AlignAddressDown(static_cast<int>(config.charsetOrBitmapAddress), 2048, kMaxCharsetOffset));
        config.screenRamAddress = static_cast<uint16_t>(
            AlignAddressDown(static_cast<int>(config.screenRamAddress), 1024, kMaxScreenRamOffset));
        _session.setConfig(config);
    }
    _pendingUiRefresh = true;
    flushPendingSync();
}

void ImportVICEDialog::onGridToggled(bool checked)
{
    _gridVisible = checked;
    _charsetTab->setGridVisible(checked);
    _tilesTab->setGridVisible(checked);
    _mapTab->setGridVisible(checked);
}

void ImportVICEDialog::onCrtPreviewToggled(bool checked)
{
    _crtPreviewEnabled = checked;
    _charsetTab->setCrtPreviewEnabled(checked);
    _tilesTab->setCrtPreviewEnabled(checked);
    _mapTab->setCrtPreviewEnabled(checked);
}

void ImportVICEDialog::onColorSwatchClicked(int swatch_slot)
{
    if (!_validVICEFile || !_session.snapshot()) {
        return;
    }

    const vchar64::vice::VicePaletteOverrides initial_overrides = _session.paletteOverrides();
    const std::array<uint8_t, 64> current_vic = _session.effectiveVicRegisters();
    uint8_t initial_color = 0U;
    if (swatch_slot >= kSwatchSlotBg && swatch_slot <= kSwatchSlotBg3) {
        initial_color = static_cast<uint8_t>(current_vic[static_cast<size_t>(0x21 + swatch_slot)] & 0x0FU);
    } else if (swatch_slot == kSwatchSlotFg) {
        initial_color = vchar64::vice::EffectiveGlobalForeground(initial_overrides);
    } else {
        return;
    }

    const auto apply_color = [this, swatch_slot, initial_overrides, current_vic](uint8_t color_value) {
        vchar64::vice::VicePaletteOverrides next = initial_overrides;
        const uint8_t masked = static_cast<uint8_t>(color_value & 0x0FU);
        if (swatch_slot >= kSwatchSlotBg && swatch_slot <= kSwatchSlotBg3) {
            std::array<uint8_t, 4> bg_colors = next.vicBgColors.value_or(std::array<uint8_t, 4> {
                static_cast<uint8_t>(current_vic[0x21U] & 0x0FU),
                static_cast<uint8_t>(current_vic[0x22U] & 0x0FU),
                static_cast<uint8_t>(current_vic[0x23U] & 0x0FU),
                static_cast<uint8_t>(current_vic[0x24U] & 0x0FU),
            });
            bg_colors[static_cast<size_t>(swatch_slot)] = masked;
            next.vicBgColors = bg_colors;
        } else if (swatch_slot == kSwatchSlotFg) {
            next.globalForeground = masked;
        }
        _session.setPaletteOverrides(next);
        _pendingUiRefresh = true;
        flushPendingSync();
    };

    const bool mask_to_text_multicolor = false;
    const SelectColorDialog::LivePickResult pick = SelectColorDialog::pickLiveColor(
        this,
        initial_color,
        mask_to_text_multicolor,
        apply_color);

    if (pick.accepted) {
        apply_color(pick.color);
    } else if (pick.previewChanged) {
        _session.setPaletteOverrides(initial_overrides);
        _pendingUiRefresh = true;
        flushPendingSync();
    }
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
    applyDetectedVicDefaults(_session.config().ramBank);
}

void ImportVICEDialog::onTargetRadioChanged()
{
    _pendingUiRefresh = true;
    flushPendingSync();
}

void ImportVICEDialog::onLoadRipPreset()
{
    if (_presetCombo == nullptr || _presetCombo->count() == 0) {
        return;
    }
    const QString name = _presetCombo->currentText();
    const QByteArray payload = Preferences::getInstance().getViceRipPreset(name);
    if (payload.isEmpty()) {
        return;
    }
    const vchar64::Result<vchar64::vice::ViceRipRecipe> parsed = vchar64::vice::DeserializeViceRipRecipeJson(payload);
    if (!parsed.isOk()) {
        return;
    }
    const bool record_undo = false;
    applyRecipe(parsed.value(), record_undo);
}

void ImportVICEDialog::onSaveRipPreset()
{
    flushPendingSync();
    bool ok = false;
    const QString name = QInputDialog::getText(
        this,
        tr("Save VICE Rip Preset"),
        tr("Preset name (e.g. game title):"),
        QLineEdit::Normal,
        _presetCombo != nullptr ? _presetCombo->currentText() : QString(),
        &ok)
                             .trimmed();
    if (!ok || name.isEmpty()) {
        return;
    }

    const vchar64::vice::ViceRipRecipe recipe = captureCurrentRecipe();
    const bool compact_json = true;
    Preferences::getInstance().saveViceRipPreset(
        name,
        vchar64::vice::SerializeViceRipRecipeJson(recipe, compact_json));
    refreshPresetCombo();
    const int found_index = _presetCombo->findText(name);
    if (found_index >= 0) {
        _presetCombo->setCurrentIndex(found_index);
    }
    _pendingUiRefresh = true;
    flushPendingSync();
}

void ImportVICEDialog::onDeleteRipPreset()
{
    if (_presetCombo == nullptr || _presetCombo->count() == 0) {
        return;
    }
    Preferences::getInstance().deleteViceRipPreset(_presetCombo->currentText());
    refreshPresetCombo();
    _pendingUiRefresh = true;
    flushPendingSync();
}

void ImportVICEDialog::onImportRecipeClicked()
{
    if (!_validVICEFile) {
        return;
    }
    const QString initial_directory = Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Snapshot);
    const QString picked = QFileDialog::getOpenFileName(
        this,
        tr("Import VICE Rip Recipe"),
        initial_directory,
        tr("VChar64 VICE Recipe (*.vchar64vice.json *.json);;All files (*)"));
    if (picked.isEmpty()) {
        return;
    }
    QString error_message;
    if (!importRecipeFromFile(picked, &error_message)) {
        const QString detail = error_message.isEmpty()
            ? tr("Could not load a valid VChar64 VICE rip recipe from:\n%1").arg(picked)
            : tr("Could not load a valid VChar64 VICE rip recipe from:\n%1\n\n%2").arg(picked, error_message);
        QMessageBox::warning(this, tr("Import Recipe Failed"), detail);
    }
}

void ImportVICEDialog::onExportRecipeClicked()
{
    if (!_validVICEFile) {
        return;
    }
    const QString initial_directory = Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Snapshot);
    const QString default_stem = _filepath.isEmpty()
        ? QStringLiteral("vice_recipe")
        : QFileInfo(_filepath).baseName();
    const QString picked = QFileDialog::getSaveFileName(
        this,
        tr("Export VICE Rip Recipe"),
        initial_directory + QLatin1Char('/') + default_stem + QStringLiteral(".vchar64vice.json"),
        tr("VChar64 VICE Recipe (*.vchar64vice.json);;JSON files (*.json);;All files (*)"));
    if (picked.isEmpty()) {
        return;
    }
    if (!exportRecipeToFile(picked)) {
        QMessageBox::warning(
            this,
            tr("Export Recipe Failed"),
            tr("Could not write VICE rip recipe to:\n%1").arg(picked));
    }
}

void ImportVICEDialog::onActiveVicDiscoveryActivated()
{
    if (!_validVICEFile || !_session.snapshot()) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before_recipe = captureCurrentRecipe();
    applyDetectedVicDefaults(_session.config().ramBank);
    commitUndoAutoApplyIfChanged(before_recipe);
    _tabWidget->setCurrentIndex(kTabCharsetScreen);
}

void ImportVICEDialog::onCharsetDiscoveryActivated(const vchar64::vice::CharsetDiscovery& discovery)
{
    if (!_validVICEFile) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before_recipe = captureCurrentRecipe();
    if ((discovery.address % 2048U) != 0U) {
        _allowUnaligned = true;
    }
    vchar64::vice::ViceRipConfig config = _session.config();
    config.pictureRipMode = false;
    config.charsetOrBitmapAddress = discovery.address;
    config.characterMode = discovery.suggestedCharacterMode;
    _focusedTab1Pin = ViceMemoryMapBar::PinKind::kCharset;
    applyConfigChange(config);
    commitUndoAutoApplyIfChanged(before_recipe);
    _tabWidget->setCurrentIndex(kTabCharsetScreen);
}

void ImportVICEDialog::onPaletteClusterActivated(const vchar64::vice::VicRegisterCluster& cluster)
{
    if (!_validVICEFile || !_session.snapshot()) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before_recipe = captureCurrentRecipe();

    const std::array<uint8_t, 64> current_vic = _session.effectiveVicRegisters();
    vchar64::vice::VicePaletteOverrides overrides = _session.paletteOverrides();
    bool touched_palette = false;

    if (cluster.hasBgPalette()) {
        std::array<uint8_t, 4> background_colors = overrides.vicBgColors.value_or(std::array<uint8_t, 4> {
            static_cast<uint8_t>(current_vic[0x21U] & 0x0FU),
            static_cast<uint8_t>(current_vic[0x22U] & 0x0FU),
            static_cast<uint8_t>(current_vic[0x23U] & 0x0FU),
            static_cast<uint8_t>(current_vic[0x24U] & 0x0FU),
        });
        if (cluster.d021.has_value()) {
            background_colors[0] = static_cast<uint8_t>(*cluster.d021 & 0x0FU);
        }
        if (cluster.d022.has_value()) {
            background_colors[1] = static_cast<uint8_t>(*cluster.d022 & 0x0FU);
        }
        if (cluster.d023.has_value()) {
            background_colors[2] = static_cast<uint8_t>(*cluster.d023 & 0x0FU);
        }
        if (cluster.d024.has_value()) {
            background_colors[3] = static_cast<uint8_t>(*cluster.d024 & 0x0FU);
        }
        overrides.vicBgColors = background_colors;
        touched_palette = true;
    }

    if (touched_palette) {
        _session.setPaletteOverrides(overrides);
    } else if (cluster.d018.has_value()) {
        const uint8_t fallback_bank = _session.snapshot()->info().vicBank;
        vchar64::vice::ViceRipConfig config = _session.config();
        ExitBitmapModeToText(config);
        if (const std::optional<uint16_t> charset_address = cluster.resolvedCharsetAddress(fallback_bank)) {
            config.charsetOrBitmapAddress = *charset_address;
        }
        if (const std::optional<uint16_t> screen_address = cluster.resolvedScreenAddress(fallback_bank)) {
            config.screenRamAddress = *screen_address;
        }
        _session.setConfig(config);
    }

    _pendingUiRefresh = true;
    flushPendingSync();
    commitUndoAutoApplyIfChanged(before_recipe);
}

void ImportVICEDialog::onMapDiscoveryActivated(const vchar64::vice::MapDiscovery& discovery)
{
    if (!_validVICEFile) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before_recipe = captureCurrentRecipe();
    vchar64::vice::ViceRipConfig config = _session.config();
    ExitBitmapModeToText(config);
    config.mapRamAddress = static_cast<int32_t>(discovery.address);
    config.mapSize = QSize(
        std::clamp(discovery.width, 1, kMaxUiMapDim),
        std::clamp(discovery.height, 1, kMaxUiMapDim));
    config.map16BitLE = false;
    config.mapCropRect.reset();
    applyConfigChange(config);
    commitUndoAutoApplyIfChanged(before_recipe);
    _tabWidget->setCurrentIndex(kTabMap);
}

void ImportVICEDialog::onMapDuplicateHalfCropActivated(
    const vchar64::vice::MapDiscovery& discovery,
    const QRect& crop)
{
    if (!_validVICEFile) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before_recipe = captureCurrentRecipe();
    vchar64::vice::ViceRipConfig config = _session.config();
    ExitBitmapModeToText(config);
    config.mapRamAddress = static_cast<int32_t>(discovery.address);
    config.mapSize = QSize(
        std::clamp(discovery.width, 1, kMaxUiMapDim),
        std::clamp(discovery.height, 1, kMaxUiMapDim));
    config.map16BitLE = false;
    // Commit map address/size before mapCropRect so ViceRipSession preserves the crop.
    config.mapCropRect.reset();
    _session.setConfig(config);
    config.mapCropRect = crop;
    applyConfigChange(config);
    commitUndoAutoApplyIfChanged(before_recipe);
    _tabWidget->setCurrentIndex(kTabMap);
}

void ImportVICEDialog::onUndoAutoApplyRequested()
{
    if (!_undoAutoApplyRecipe.has_value()) {
        return;
    }
    const vchar64::vice::ViceRipRecipe previous_recipe = *_undoAutoApplyRecipe;
    _undoAutoApplyRecipe.reset();
    _discoverySidebar->setCanUndoAutoApply(false);
    const bool record_undo = false;
    applyRecipe(previous_recipe, record_undo);
}

void ImportVICEDialog::onMemoryMapRegionActivated(
    vchar64::vice::MemoryRegionKind kind,
    uint16_t address)
{
    if (!_validVICEFile) {
        return;
    }
    const bool from_drag = false;

    switch (kind) {
    case vchar64::vice::MemoryRegionKind::kCharset: {
        vchar64::vice::ViceRipConfig config = _session.config();
        ExitBitmapModeToText(config);
        config.charsetOrBitmapAddress = static_cast<uint16_t>(
            _allowUnaligned
                ? static_cast<int>(address)
                : AlignAddressDown(static_cast<int>(address), 2048, kMaxCharsetOffset));
        _focusedTab1Pin = ViceMemoryMapBar::PinKind::kCharset;
        applyConfigChange(config);
        _tabWidget->setCurrentIndex(kTabCharsetScreen);
        break;
    }
    case vchar64::vice::MemoryRegionKind::kBitmap: {
        vchar64::vice::ViceRipConfig config = _session.config();
        config.pictureRipMode = true;
        config.useTileTable = false;
        config.characterMode = static_cast<uint8_t>(
            _tilesTab->isBitmapMulticolorChecked()
                ? State::CHARACTER_MODE_BITMAP_MULTICOLOR
                : State::CHARACTER_MODE_BITMAP_HIRES);
        config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);
        config.mapRamAddress = -1;
        config.mapSize = QSize(40, 25);
        config.charsetOrBitmapAddress = static_cast<uint16_t>(
            _allowUnaligned
                ? static_cast<int>(address)
                : AlignAddressDown(static_cast<int>(address), 2048, kMaxCharsetOffset));
        applyConfigChange(config);
        restorePassAMapDiscoveries();
        _tabWidget->setCurrentIndex(kTabTilesBitmap);
        break;
    }
    case vchar64::vice::MemoryRegionKind::kScreenRam:
        applyAddressToPin(ViceMemoryMapBar::PinKind::kScreenRam, address, from_drag);
        _tabWidget->setCurrentIndex(kTabCharsetScreen);
        break;
    case vchar64::vice::MemoryRegionKind::kMapData: {
        // Match clicked page against active Pass-B or Pass-A map discoveries first
        // so discovered map dimensions and non-page-aligned offsets are preserved
        // before falling back to raw pin addressing.
        const std::vector<vchar64::vice::MapDiscovery>* active_maps = nullptr;
        if (_hasPassBMapResults) {
            active_maps = &_lastPassBMapDiscoveries;
        } else if (_lastAnalysisResult.has_value()) {
            active_maps = &_lastAnalysisResult->mapDiscoveries;
        }
        if (active_maps != nullptr) {
            if (const vchar64::vice::MapDiscovery* const matched
                = FindMatchingMapDiscovery(*active_maps, address)) {
                onMapDiscoveryActivated(*matched);
                break;
            }
        }
        applyAddressToPin(ViceMemoryMapBar::PinKind::kMapData, address, from_drag);
        _tabWidget->setCurrentIndex(kTabMap);
        break;
    }
    case vchar64::vice::MemoryRegionKind::kEmpty:
    case vchar64::vice::MemoryRegionKind::kCode6502:
    case vchar64::vice::MemoryRegionKind::kUnknownData:
    default:
        applyAddressToPin(activePinForCurrentTab(), address, from_drag);
        break;
    }
}

void ImportVICEDialog::onMemoryMapPinClicked(ViceMemoryMapBar::PinKind kind, uint16_t)
{
    switch (kind) {
    case ViceMemoryMapBar::PinKind::kCharset:
    case ViceMemoryMapBar::PinKind::kScreenRam:
        _focusedTab1Pin = kind;
        _tabWidget->setCurrentIndex(kTabCharsetScreen);
        break;
    case ViceMemoryMapBar::PinKind::kTileTable:
        _tabWidget->setCurrentIndex(kTabTilesBitmap);
        break;
    case ViceMemoryMapBar::PinKind::kMapData:
        _tabWidget->setCurrentIndex(kTabMap);
        break;
    }
    refreshMemoryMapBarPins();
}

void ImportVICEDialog::onMemoryMapPinDragged(ViceMemoryMapBar::PinKind kind, uint16_t address)
{
    const bool from_drag = true;
    applyAddressToPin(kind, address, from_drag);
}

void ImportVICEDialog::onMemoryMapPinDragFinished(ViceMemoryMapBar::PinKind kind, uint16_t address)
{
    const bool from_drag = false;
    applyAddressToPin(kind, address, from_drag);
    if (kind == ViceMemoryMapBar::PinKind::kTileTable && _validVICEFile && !_session.config().pictureRipMode) {
        startPassBMapScan();
    }
}
