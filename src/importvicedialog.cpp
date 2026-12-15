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
// ViceMemoryMapBar, collapsible ViceDiscoverySidebar, four modular workspace
// tabs (ViceCharsetTab, ViceTilesTab, ViceMapTab, ViceSpritesTab), C128 RAM
// bank switching, versioned .vchar64vice.json recipes, and the Destination &
// Asset Checklist footer.

#include "importvicedialog.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <QButtonGroup>
#include <QByteArray>
#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIODevice>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QRect>
#include <QResizeEvent>
#include <QScreen>
#include <QSignalBlocker>
#include <QSize>
#include <QSplitter>
#include <QString>
#include <QStringList>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QWidget>

#include "core/entitylayer.h"
#include "core/result.h"
#include "core/spritebank.h"
#include "preferences.h"
#include "selectcolordialog.h"
#include "state.h"
#include "vice/vicememoryanalyzer.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/vicesnapshot.h"
#include "vice_ui/vicecharsettab.h"
#include "vice_ui/vicediscoverysidebar.h"
#include "vice_ui/vicemaptab.h"
#include "vice_ui/vicememorymapbar.h"
#include "vice_ui/vicespritestab.h"
#include "vice_ui/vicetilestab.h"
#include "vice_ui/viceuicommon.h"

namespace {

using vchar64::vice::ui::AlignAddressDown;
using vchar64::vice::ui::FormatHex2;
using vchar64::vice::ui::FormatHex4;

constexpr int kDefaultStudioWidthPx = 1280;
constexpr int kDefaultStudioHeightPx = 860;
constexpr int kDefaultSpritesOnlyWidthPx = 900;
constexpr int kDefaultSpritesOnlyHeightPx = 680;
constexpr int kSidebarDefaultWidthPx = 276;
constexpr int kSidebarAutoOpenThresholdPx = 1000;
constexpr int kSpritesOnlySidebarThresholdPx = 760;
constexpr int kDragCoalesceIntervalMs = 16;

constexpr int kMaxCharsetOffset = 0xF800; // 65536 - 2048
constexpr int kMaxScreenRamOffset = 0xFC00; // 65536 - 1024
constexpr int kMaxUiMapDim = 512;

constexpr int kTabCharsetScreen = 0;
constexpr int kTabTilesBitmap = 1;
constexpr int kTabMap = 2;
constexpr int kTabSprites = 3;

// Unified palette swatch slot indices across Tab 1 (0..4) and Tab 4 (5..6).
constexpr int kSwatchSlotBg = 0;
constexpr int kSwatchSlotBg3 = 3;
constexpr int kSwatchSlotFg = 4;
constexpr int kSwatchSlotSpriteMc0 = 5;
constexpr int kSwatchSlotSpriteMc1 = 6;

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
[[nodiscard]] QSize LiveScreenMapDimensions(const vchar64::vice::ViceRipConfig& cfg) noexcept
{
    if (cfg.pictureRipMode || !cfg.useTileTable) {
        return QSize(40, 25);
    }
    const int tile_w = std::max(1, cfg.tileSize.width());
    const int tile_h = std::max(1, cfg.tileSize.height());
    return QSize(std::max(1, 40 / tile_w), std::max(1, 25 / tile_h));
}

// Normalizes Bitmap character modes (3 or 4) back to the matching Text mode
// (Hi-Res or Multicolor) whenever clearing pictureRipMode.
void ExitBitmapModeToText(vchar64::vice::ViceRipConfig& cfg) noexcept
{
    if (cfg.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR)) {
        cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR);
    } else if (cfg.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_HIRES)) {
        cfg.characterMode = static_cast<uint8_t>(State::CHARACTER_MODE_HIRES);
    }
    cfg.pictureRipMode = false;
}

// Builds the Studio's default ViceRipConfig for `snapshot` on `ram_bank`,
// preserving Active VIC sprite mode and SEUCK/active-sprite-pointer RAM Bank seeding.
[[nodiscard]] vchar64::vice::ViceRipConfig BuildStudioDefaultConfig(
    const vchar64::vice::ViceSnapshot& snapshot,
    int ram_bank) noexcept
{
    vchar64::vice::ViceRipConfig cfg = vchar64::vice::ViceRipSession::makeDefaultConfig(snapshot);
    const int max_bank = std::max(0, snapshot.ramBankCount() - 1);
    cfg.ramBank = std::clamp(ram_bank, 0, max_bank);
    cfg.tileTableAddress = 0x3000U;
    cfg.tileSize = QSize(2, 2);
    cfg.tileCount = 64;
    cfg.spriteMode = vchar64::vice::ViceSpriteRipMode::kActiveVicSprites;
    cfg.placeActiveSpritesAsEntities = true;
    cfg.autoPairSpriteOverlays = true;

    // Seed RAM Bank address from the first active VIC sprite pointer (or bank + $2000),
    // deriving the VIC bank from Screen RAM so SEUCK snapshots seed $E000 accurately.
    const uint8_t* const ram_64k = snapshot.ramBankData(cfg.ramBank);
    const uint8_t sprite_enable_mask = snapshot.rawVicRegisters()[0x15U];
    const uint32_t vic_bank_base = static_cast<uint32_t>(cfg.screenRamAddress) & 0xC000U;
    uint32_t default_sprite_bank_addr = (vic_bank_base + 0x2000U) & 0xFFFFU;
    if (sprite_enable_mask != 0U && ram_64k != nullptr) {
        for (int hw = 0; hw < 8; ++hw) {
            const uint8_t hw_bit = static_cast<uint8_t>(1U << static_cast<unsigned int>(hw));
            if ((sprite_enable_mask & hw_bit) != 0U) {
                const uint32_t ptr_offset = (static_cast<uint32_t>(cfg.screenRamAddress)
                                                + 0x03F8U + static_cast<uint32_t>(hw))
                    & 0xFFFFU;
                const uint8_t ptr = ram_64k[ptr_offset];
                default_sprite_bank_addr = (vic_bank_base + static_cast<uint32_t>(ptr) * 64U) & 0xFFFFU;
                break;
            }
        }
    }
    cfg.spriteBankAddress = static_cast<uint16_t>(default_sprite_bank_addr);
    return cfg;
}

// Counts selected sprites and linked entities from `session` using FilterSelectedSprites.
struct FilteredSpriteCounts {
    size_t selected_sprites = 0U;
    size_t linked_entities = 0U;
};

[[nodiscard]] FilteredSpriteCounts CountFilteredSpritesAndEntities(
    const vchar64::vice::ViceRipSession& session)
{
    FilteredSpriteCounts counts;
    const vchar64::SpriteBank& source_sprites = session.rippedSprites();
    if (source_sprites.sprites.empty()) {
        return counts;
    }

    const std::vector<bool>& session_mask = session.spriteSelectionMask();
    std::vector<bool> mask(source_sprites.sprites.size(), true);
    if (!session_mask.empty()) {
        mask = session_mask;
    }

    vchar64::MapEntityLayer filtered_layer;
    const vchar64::SpriteBank filtered = vchar64::FilterSelectedSprites(
        source_sprites,
        mask,
        &session.rippedSpriteMeta(),
        &session.rippedEntityTypes(),
        &session.rippedEntityLayer(),
        nullptr,
        nullptr,
        &filtered_layer);
    counts.selected_sprites = filtered.sprites.size();
    counts.linked_entities = filtered_layer.entities.size();
    return counts;
}

// Resolves a clicked 256-byte page address to the highest-ranked MapDiscovery
// covering it by exact [start, end) containment first, falling back to 256-byte
// page overlap for non-page-aligned map candidates. Returns nullptr if uncovered.
[[nodiscard]] const vchar64::vice::MapDiscovery* FindMatchingMapDiscovery(
    const std::vector<vchar64::vice::MapDiscovery>& discoveries,
    uint16_t address) noexcept
{
    const uint32_t addr = static_cast<uint32_t>(address);
    const uint32_t page_start = addr & 0xFF00U;
    const uint32_t page_end = std::min<uint32_t>(65536U, page_start + 256U);
    const vchar64::vice::MapDiscovery* page_match = nullptr;

    for (const vchar64::vice::MapDiscovery& discovery : discoveries) {
        const uint32_t start = static_cast<uint32_t>(discovery.address);
        const int raw_len = (discovery.byteLength > 0)
            ? discovery.byteLength
            : (discovery.width * discovery.height);
        const uint32_t end = std::min<uint32_t>(
            65536U,
            start + static_cast<uint32_t>(std::max(1, raw_len)));
        if (addr >= start && addr < end) {
            return &discovery;
        }
        if (page_match == nullptr && start < page_end && end > page_start) {
            page_match = &discovery;
        }
    }
    return page_match;
}

// Resolves a clicked page or 64-byte-aligned address to the highest-ranked
// SpriteBankDiscovery covering it by [start, end) containment first, falling
// back to 256-byte page overlap when `address` is page-aligned.
[[nodiscard]] const vchar64::vice::SpriteBankDiscovery* FindMatchingSpriteBankDiscovery(
    const std::vector<vchar64::vice::SpriteBankDiscovery>& banks,
    uint16_t address) noexcept
{
    const uint32_t addr = static_cast<uint32_t>(address);
    const bool allow_page_overlap = ((addr & 0xFFU) == 0U);
    const uint32_t page_end = std::min<uint32_t>(65536U, addr + 256U);
    const vchar64::vice::SpriteBankDiscovery* page_match = nullptr;

    for (const vchar64::vice::SpriteBankDiscovery& bank : banks) {
        const uint32_t start = static_cast<uint32_t>(bank.startAddress);
        const uint32_t end = std::max(start + 64U, bank.endAddress);
        if (addr >= start && addr < end) {
            return &bank;
        }
        if (allow_page_overlap && page_match == nullptr && start < page_end && end > addr) {
            page_match = &bank;
        }
    }
    return page_match;
}

} // namespace

ImportVICEDialog::ImportVICEDialog(
    QWidget* parent,
    const State* active_state,
    const QString& active_document_title,
    ViceImportLaunchMode launch_mode,
    const vchar64::SpriteBank* override_sprite_bank,
    const QString& preselected_path)
    : QDialog(parent)
    , _activeState(active_state)
    , _activeDocumentTitle(active_document_title)
    , _launchMode(launch_mode)
    , _sidebarPrefVisible(Preferences::getInstance().getViceSidebarVisible())
{
    if (override_sprite_bank != nullptr) {
        _overrideSpriteBank = *override_sprite_bank;
    }

    _analysisPool.setMaxThreadCount(1);
    _dragCoalesceTimer.setSingleShot(true);
    _dragCoalesceTimer.setInterval(kDragCoalesceIntervalMs);

    setWindowTitle(
        (_launchMode == ViceImportLaunchMode::kSpritesOnly)
            ? tr("Import Hardware Sprites from VICE Snapshot")
            : tr("Import VICE Snapshot (.vsf)"));

    buildUi();
    connectSignals();
    refreshPresetCombo();
    syncSharedSpriteColorsDefault();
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
    if (_launchMode == ViceImportLaunchMode::kSpritesOnly) {
        return ViceImportTarget::kCurrentProject;
    }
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
    QFile file(filepath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    const qint64 written = file.write(payload);
    file.close();
    return written == payload.size();
}

bool ImportVICEDialog::importRecipeFromFile(const QString& filepath)
{
    if (filepath.isEmpty()) {
        return false;
    }
    QFile file(filepath);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray payload = file.readAll();
    file.close();

    const vchar64::Result<vchar64::vice::ViceRipRecipe> parsed = vchar64::vice::DeserializeViceRipRecipeJson(payload);
    if (!parsed.isOk()) {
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

    finalizeAcceptedResult();

    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snap = _session.snapshot();
    if (!_filepath.isEmpty() && (!snap || !snap->isLiveCapture())) {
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
    if (_launchMode == ViceImportLaunchMode::kStandard) {
        Preferences::getInstance().setViceDialogGeometry(saveGeometry());
    }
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
    root_layout->setContentsMargins(8, 8, 8, 8);
    root_layout->setSpacing(6);

    // 1. Top File, C128 Bank, Discovery Toggle, Recipe & Reset Bar.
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
    _toggleSidebarBtn->setToolTip(tr("Show or hide the Smart Discovery sidebar"));
    file_row->addWidget(_toggleSidebarBtn);
    root_layout->addLayout(file_row);

    _labelError = new QLabel(this);
    _labelError->setObjectName(QStringLiteral("errorLabel"));
    _labelError->setStyleSheet(QStringLiteral("QLabel { color: #ff5555; font-weight: bold; }"));
    _labelError->setWordWrap(true);
    _labelError->setVisible(false);
    root_layout->addWidget(_labelError);

    // 2. Compact Hardware Telemetry + Presets / Recipes Bar.
    auto* const telemetry_frame = new QFrame(this);
    telemetry_frame->setFrameShape(QFrame::StyledPanel);
    auto* const telemetry_layout = new QVBoxLayout(telemetry_frame);
    telemetry_layout->setContentsMargins(8, 4, 8, 4);
    telemetry_layout->setSpacing(3);

    _telemetryLine1 = new QLabel(
        tr("No VICE snapshot loaded. Browse for a .vsf file to inspect RAM, tiles, bitmaps, and sprites."),
        telemetry_frame);
    _telemetryLine1->setObjectName(QStringLiteral("telemetryLine1"));
    _telemetryLine1->setTextInteractionFlags(Qt::TextSelectableByMouse);
    _telemetryLine1->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    telemetry_layout->addWidget(_telemetryLine1);

    auto* const telemetry_row2 = new QHBoxLayout();
    telemetry_row2->setSpacing(5);
    _telemetryLine2 = new QLabel(tr("Active Sprites: 0 ($D015=$00)"), telemetry_frame);
    _telemetryLine2->setObjectName(QStringLiteral("telemetryLine2"));
    _telemetryLine2->setTextInteractionFlags(Qt::TextSelectableByMouse);
    _telemetryLine2->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    telemetry_row2->addWidget(_telemetryLine2, 1);

    telemetry_row2->addWidget(new QLabel(tr("Preset:"), telemetry_frame));
    _presetCombo = new QComboBox(telemetry_frame);
    _presetCombo->setObjectName(QStringLiteral("presetCombo"));
    _presetCombo->setMinimumWidth(90);
    const QString compact_bar_btn_style = QStringLiteral("QPushButton { min-width: 0px; padding: 2px 7px; }");
    _loadPresetBtn = new QPushButton(tr("Load"), telemetry_frame);
    _loadPresetBtn->setObjectName(QStringLiteral("loadPresetButton"));
    _loadPresetBtn->setStyleSheet(compact_bar_btn_style);
    _savePresetBtn = new QPushButton(tr("Save..."), telemetry_frame);
    _savePresetBtn->setObjectName(QStringLiteral("savePresetButton"));
    _savePresetBtn->setStyleSheet(compact_bar_btn_style);
    _delPresetBtn = new QPushButton(tr("Delete"), telemetry_frame);
    _delPresetBtn->setObjectName(QStringLiteral("deletePresetButton"));
    _delPresetBtn->setStyleSheet(compact_bar_btn_style);
    _importRecipeBtn = new QPushButton(tr("Import JSON..."), telemetry_frame);
    _importRecipeBtn->setObjectName(QStringLiteral("importRecipeButton"));
    _importRecipeBtn->setStyleSheet(compact_bar_btn_style);
    _importRecipeBtn->setToolTip(tr("Import a shareable .vchar64vice.json rip recipe"));
    _exportRecipeBtn = new QPushButton(tr("Export JSON..."), telemetry_frame);
    _exportRecipeBtn->setObjectName(QStringLiteral("exportRecipeButton"));
    _exportRecipeBtn->setStyleSheet(compact_bar_btn_style);
    _exportRecipeBtn->setToolTip(tr("Export the active configuration as a .vchar64vice.json rip recipe"));
    _resetVicBtn = new QPushButton(tr("Reset to VIC-II"), telemetry_frame);
    _resetVicBtn->setObjectName(QStringLiteral("resetVicButton"));
    _resetVicBtn->setStyleSheet(compact_bar_btn_style);

    telemetry_row2->addWidget(_presetCombo);
    telemetry_row2->addWidget(_loadPresetBtn);
    telemetry_row2->addWidget(_savePresetBtn);
    telemetry_row2->addWidget(_delPresetBtn);
    telemetry_row2->addWidget(_importRecipeBtn);
    telemetry_row2->addWidget(_exportRecipeBtn);
    telemetry_row2->addWidget(_resetVicBtn);
    telemetry_layout->addLayout(telemetry_row2);
    root_layout->addWidget(telemetry_frame);

    // 3. Interactive 64 KiB Visual Memory Map Bar ($0000-$FFFF).
    _memoryMapBar = new ViceMemoryMapBar(this);
    _memoryMapBar->setObjectName(QStringLiteral("viceMemoryMapBar"));
    _memoryMapBar->setSpritesOnlyMode(_launchMode == ViceImportLaunchMode::kSpritesOnly);
    root_layout->addWidget(_memoryMapBar);

    // 4. 2-Column Studio Splitter (Smart Discovery Sidebar + 4 Workspace Tabs).
    _studioSplitter = new QSplitter(Qt::Horizontal, this);
    _studioSplitter->setObjectName(QStringLiteral("studioSplitter"));
    _studioSplitter->setChildrenCollapsible(false);

    _discoverySidebar = new ViceDiscoverySidebar(_studioSplitter);
    _discoverySidebar->setObjectName(QStringLiteral("viceDiscoverySidebar"));
    _discoverySidebar->setSpritesOnlyMode(_launchMode == ViceImportLaunchMode::kSpritesOnly);

    _tabWidget = new QTabWidget(_studioSplitter);
    _tabWidget->setObjectName(QStringLiteral("viceTabWidget"));

    _charsetTab = new ViceCharsetTab(_tabWidget);
    _charsetTab->setObjectName(QStringLiteral("viceCharsetTab"));
    _tilesTab = new ViceTilesTab(_tabWidget);
    _tilesTab->setObjectName(QStringLiteral("viceTilesTab"));
    _mapTab = new ViceMapTab(_tabWidget);
    _mapTab->setObjectName(QStringLiteral("viceMapTab"));
    _spritesTab = new ViceSpritesTab(_launchMode == ViceImportLaunchMode::kSpritesOnly, _tabWidget);
    _spritesTab->setObjectName(QStringLiteral("viceSpritesTab"));

    _tabWidget->addTab(_charsetTab, tr("Charset && Screen"));
    _tabWidget->addTab(_tilesTab, tr("Tiles && Bitmap"));
    _tabWidget->addTab(_mapTab, tr("Map"));
    _tabWidget->addTab(_spritesTab, tr("Hardware Sprites (0)"));

    if (_launchMode == ViceImportLaunchMode::kSpritesOnly) {
        _tabWidget->setTabVisible(kTabCharsetScreen, false);
        _tabWidget->setTabVisible(kTabTilesBitmap, false);
        _tabWidget->setTabVisible(kTabMap, false);
        _tabWidget->setCurrentIndex(kTabSprites);
    } else {
        _tabWidget->setCurrentIndex(kTabCharsetScreen);
    }

    _studioSplitter->addWidget(_discoverySidebar);
    _studioSplitter->addWidget(_tabWidget);
    _studioSplitter->setStretchFactor(0, 0);
    _studioSplitter->setStretchFactor(1, 1);
    _studioSplitter->setSizes({ kSidebarDefaultWidthPx, kDefaultStudioWidthPx - kSidebarDefaultWidthPx });
    root_layout->addWidget(_studioSplitter, 1);

    // 5. Persistent Destination & Asset Checklist Footer.
    root_layout->addWidget(buildDestinationFooter());
}

QWidget* ImportVICEDialog::buildDestinationFooter()
{
    auto* const footer_box = new QGroupBox(tr("Import Destination && Assets"), this);
    footer_box->setObjectName(QStringLiteral("destinationFooterBox"));
    auto* const footer_layout = new QVBoxLayout(footer_box);
    footer_layout->setContentsMargins(8, 5, 8, 5);
    footer_layout->setSpacing(4);

    // Target radios (hidden in kSpritesOnly mode).
    _targetRowWidget = new QWidget(footer_box);
    auto* const target_row = new QHBoxLayout(_targetRowWidget);
    target_row->setContentsMargins(0, 0, 0, 0);
    target_row->setSpacing(12);
    target_row->addWidget(new QLabel(tr("Target:"), _targetRowWidget));

    auto* const target_group = new QButtonGroup(_targetRowWidget);
    _targetNewProjectRadio = new QRadioButton(tr("Create New Project"), _targetRowWidget);
    _targetNewProjectRadio->setObjectName(QStringLiteral("targetNewProjectRadio"));

    const QString project_label = (_activeState != nullptr)
        ? tr("Import into Current Project (\"%1\")")
              .arg(_activeDocumentTitle.isEmpty() ? tr("(untitled)") : _activeDocumentTitle)
        : tr("Import into Current Project (no open project)");
    _targetCurrentProjectRadio = new QRadioButton(project_label, _targetRowWidget);
    _targetCurrentProjectRadio->setObjectName(QStringLiteral("targetCurrentProjectRadio"));
    _targetCurrentProjectRadio->setEnabled(_activeState != nullptr);

    target_group->addButton(_targetNewProjectRadio, 0);
    target_group->addButton(_targetCurrentProjectRadio, 1);

    if (_launchMode == ViceImportLaunchMode::kSpritesOnly) {
        _targetCurrentProjectRadio->setChecked(true);
        _targetRowWidget->setVisible(false);
    } else {
        _targetNewProjectRadio->setChecked(true);
    }

    target_row->addWidget(_targetNewProjectRadio);
    target_row->addWidget(_targetCurrentProjectRadio);
    target_row->addStretch(1);
    footer_layout->addWidget(_targetRowWidget);

    // Asset checklist grid.
    auto* const grid = new QGridLayout();
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(3);

    _footerCharsetCheck = new QCheckBox(tr("Charset (256 chars)"), footer_box);
    _footerCharsetCheck->setObjectName(QStringLiteral("footerCharsetCheck"));
    _footerCharsetCheck->setChecked(_launchMode == ViceImportLaunchMode::kStandard);

    _footerTilesetCheck = new QCheckBox(tr("Tileset"), footer_box);
    _footerTilesetCheck->setObjectName(QStringLiteral("footerTilesetCheck"));
    _footerTilesetCheck->setChecked(false);

    _footerMaterialsCheck = new QCheckBox(tr("Materials (256 chars)"), footer_box);
    _footerMaterialsCheck->setObjectName(QStringLiteral("footerMaterialsCheck"));
    _footerMaterialsCheck->setChecked(false);

    _footerMapCheck = new QCheckBox(tr("Map (40x25)"), footer_box);
    _footerMapCheck->setObjectName(QStringLiteral("footerMapCheck"));
    _footerMapCheck->setChecked(_launchMode == ViceImportLaunchMode::kStandard);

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

    _footerVicColorsCheck = new QCheckBox(tr("VIC Colors ($D021-$D024)"), footer_box);
    _footerVicColorsCheck->setObjectName(QStringLiteral("footerVicColorsCheck"));
    _footerVicColorsCheck->setChecked(_launchMode == ViceImportLaunchMode::kStandard);

    _footerSpritesCheck = new QCheckBox(tr("Sprites (0 selected)"), footer_box);
    _footerSpritesCheck->setObjectName(QStringLiteral("footerSpritesCheck"));
    _footerSpritesCheck->setChecked(_launchMode == ViceImportLaunchMode::kSpritesOnly);

    _spriteMergeModeWidget = new QWidget(footer_box);
    auto* const sprite_mode_layout = new QHBoxLayout(_spriteMergeModeWidget);
    sprite_mode_layout->setContentsMargins(0, 0, 0, 0);
    sprite_mode_layout->setSpacing(8);
    auto* const sprite_mode_group = new QButtonGroup(_spriteMergeModeWidget);
    _spriteAppendRadio = new QRadioButton(tr("Append"), _spriteMergeModeWidget);
    _spriteAppendRadio->setObjectName(QStringLiteral("spriteAppendRadio"));
    _spriteReplaceRadio = new QRadioButton(tr("Replace"), _spriteMergeModeWidget);
    _spriteReplaceRadio->setObjectName(QStringLiteral("spriteReplaceRadio"));
    _spriteAppendRadio->setChecked(true);
    sprite_mode_group->addButton(_spriteAppendRadio, 0);
    sprite_mode_group->addButton(_spriteReplaceRadio, 1);
    sprite_mode_layout->addWidget(_spriteAppendRadio);
    sprite_mode_layout->addWidget(_spriteReplaceRadio);

    _footerEntitiesCheck = new QCheckBox(tr("Entities (0 linked)"), footer_box);
    _footerEntitiesCheck->setObjectName(QStringLiteral("footerEntitiesCheck"));
    _footerEntitiesCheck->setChecked(false);

    _updateSharedSpriteColorsCheck = new QCheckBox(tr("Update shared $D025/$D026"), footer_box);
    _updateSharedSpriteColorsCheck->setObjectName(QStringLiteral("updateSharedSpriteColorsCheck"));

    grid->addWidget(_footerCharsetCheck, 0, 0);
    grid->addWidget(_footerTilesetCheck, 0, 1);
    grid->addWidget(_footerMaterialsCheck, 0, 2);
    grid->addWidget(_footerVicColorsCheck, 1, 0);
    grid->addWidget(_footerMapCheck, 1, 1);
    grid->addWidget(_mapMergeModeWidget, 1, 2);
    grid->addWidget(_footerSpritesCheck, 2, 0);
    grid->addWidget(_spriteMergeModeWidget, 2, 1);
    grid->addWidget(_updateSharedSpriteColorsCheck, 2, 2);
    grid->addWidget(_footerEntitiesCheck, 3, 0);
    grid->setColumnStretch(3, 1);
    footer_layout->addLayout(grid);

    if (_launchMode == ViceImportLaunchMode::kSpritesOnly) {
        _footerCharsetCheck->setVisible(false);
        _footerTilesetCheck->setVisible(false);
        _footerMaterialsCheck->setVisible(false);
        _footerMapCheck->setVisible(false);
        _mapMergeModeWidget->setVisible(false);
        _footerVicColorsCheck->setVisible(false);
        _footerEntitiesCheck->setVisible(false);
        _footerSpritesCheck->setEnabled(false);
    }

    _incompatibilityLabel = new QLabel(footer_box);
    _incompatibilityLabel->setObjectName(QStringLiteral("incompatibilityLabel"));
    _incompatibilityLabel->setStyleSheet(QStringLiteral("QLabel { color: #e5a54b; }"));
    _incompatibilityLabel->setWordWrap(true);
    _incompatibilityLabel->setVisible(false);
    footer_layout->addWidget(_incompatibilityLabel);

    auto* const action_row = new QHBoxLayout();
    action_row->setSpacing(8);
    _actionPlanLabel = new QLabel(tr("Plan: Select a VICE snapshot (.vsf) to import."), footer_box);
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
        const bool persist_preference = (_launchMode == ViceImportLaunchMode::kStandard);
        setSidebarVisibleExplicit(checked, persist_preference);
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
    connect(_discoverySidebar, &ViceDiscoverySidebar::spriteBankDiscoveryActivated, this, &ImportVICEDialog::onSpriteBankDiscoveryActivated);
    connect(_discoverySidebar, &ViceDiscoverySidebar::undoAutoApplyRequested, this, &ImportVICEDialog::onUndoAutoApplyRequested);
    connect(_discoverySidebar, &ViceDiscoverySidebar::becameVisible, this, &ImportVICEDialog::flushDeferredSidebarThumbnails);
}

void ImportVICEDialog::connectWorkspaceSignals()
{
    // Tab 1: Charset & Screen.
    connect(_charsetTab, &ViceCharsetTab::charsetAddressChanged, this, [this](int address) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        const int cs_max = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
        cfg.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(address, 0, cs_max));
        applyConfigChange(cfg);
    });
    connect(_charsetTab, &ViceCharsetTab::charsetAddressDragged, this, [this](int address) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        const int cs_max = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
        cfg.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(address, 0, cs_max));
        applyConfigChange(cfg, true);
    });
    connect(_charsetTab, &ViceCharsetTab::screenAddressChanged, this, [this](int address) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        const int sr_max = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        cfg.screenRamAddress = static_cast<uint16_t>(std::clamp(address, 0, sr_max));
        applyConfigChange(cfg);
    });
    connect(_charsetTab, &ViceCharsetTab::screenAddressDragged, this, [this](int address) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        const int sr_max = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        cfg.screenRamAddress = static_cast<uint16_t>(std::clamp(address, 0, sr_max));
        applyConfigChange(cfg, true);
    });
    connect(_charsetTab, &ViceCharsetTab::addressDragFinished, this, &ImportVICEDialog::flushPendingSync);
    connect(_charsetTab, &ViceCharsetTab::allowUnalignedToggled, this, &ImportVICEDialog::onAllowUnalignedToggled);
    connect(_charsetTab, &ViceCharsetTab::vicBankSelected, this, [this](int bank_index) {
        const int clamped_bank = std::clamp(bank_index, 0, 3);
        const int bank_base = clamped_bank * 0x4000;
        vchar64::vice::ViceRipConfig cfg = _session.config();
        const int cs_max = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
        const int sr_max = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        cfg.charsetOrBitmapAddress = static_cast<uint16_t>(
            std::clamp(bank_base + (static_cast<int>(cfg.charsetOrBitmapAddress) & 0x3FFF), 0, cs_max));
        cfg.screenRamAddress = static_cast<uint16_t>(
            std::clamp(bank_base + (static_cast<int>(cfg.screenRamAddress) & 0x3FFF), 0, sr_max));
        applyConfigChange(cfg);
    });
    connect(_charsetTab, &ViceCharsetTab::charModeChanged, this, [this](int combo_index) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        if (!cfg.pictureRipMode) {
            cfg.characterMode = static_cast<uint8_t>(std::clamp(combo_index, 0, 2));
            applyConfigChange(cfg);
        }
    });
    connect(_charsetTab, &ViceCharsetTab::fgModeChanged, this, [this](int combo_index) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        if (!cfg.pictureRipMode) {
            cfg.foregroundColorMode = static_cast<uint8_t>(
                vchar64::vice::ForegroundModeForLegacyComboIndex(combo_index));
            applyConfigChange(cfg);
        }
    });
    connect(_charsetTab, &ViceCharsetTab::customColorRamChanged, this, [this](bool enabled, int address) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.colorRamAddress = enabled ? std::clamp(address, 0, 0xFFFF) : -1;
        applyConfigChange(cfg);
    });
    connect(_charsetTab, &ViceCharsetTab::gridToggled, this, &ImportVICEDialog::onGridToggled);
    connect(_charsetTab, &ViceCharsetTab::crtPreviewToggled, this, &ImportVICEDialog::onCrtPreviewToggled);
    connect(_charsetTab, &ViceCharsetTab::showSpritesOverlayToggled, this, [this](bool) {
        refreshTab1SpriteOverlay();
    });
    connect(_charsetTab, &ViceCharsetTab::swatchClicked, this, &ImportVICEDialog::onColorSwatchClicked);
    connect(_charsetTab, &ViceCharsetTab::resetColorsRequested, this, &ImportVICEDialog::onResetColorsClicked);
    connect(_charsetTab, &ViceCharsetTab::focusedPointerChanged, this, [this](ViceMemoryMapBar::PinKind kind) {
        _focusedTab1Pin = kind;
        refreshMemoryMapBarPins();
    });

    // Tab 2: Tiles & Bitmap.
    connect(_tilesTab, &ViceTilesTab::layoutModeChanged, this, [this](ViceTilesTab::LayoutMode mode) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        if (mode == ViceTilesTab::LayoutMode::kBitmap) {
            cfg.pictureRipMode = true;
            cfg.useTileTable = false;
            cfg.characterMode = static_cast<uint8_t>(
                _tilesTab->isBitmapMulticolorChecked()
                    ? State::CHARACTER_MODE_BITMAP_MULTICOLOR
                    : State::CHARACTER_MODE_BITMAP_HIRES);
            cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);
            cfg.mapRamAddress = -1;
            cfg.mapSize = QSize(40, 25);
        } else if (mode == ViceTilesTab::LayoutMode::kTileTable) {
            ExitBitmapModeToText(cfg);
            cfg.useTileTable = true;
            cfg.tileTableAddress = static_cast<uint16_t>(std::clamp(_tilesTab->rememberedTileTableAddress(), 0, 0xFFFF));
            cfg.tileSize = _tilesTab->rememberedTileSize();
            cfg.tileCount = _tilesTab->rememberedTileCount();
            cfg.tileLayout = _tilesTab->rememberedTileLayout();
            if (cfg.mapRamAddress < 0) {
                cfg.mapSize = LiveScreenMapDimensions(cfg);
            }
            if (_launchMode == ViceImportLaunchMode::kStandard) {
                const QSignalBlocker b_ts(_footerTilesetCheck);
                _footerTilesetCheck->setChecked(true);
            }
        } else {
            ExitBitmapModeToText(cfg);
            cfg.useTileTable = false;
            if (cfg.mapRamAddress < 0) {
                cfg.mapSize = QSize(40, 25);
            }
        }
        applyConfigChange(cfg);
        if (_validVICEFile && cfg.useTileTable && !cfg.pictureRipMode) {
            startPassBMapScan();
        } else {
            restorePassAMapDiscoveries();
        }
    });
    connect(_tilesTab, &ViceTilesTab::tileTableAddressChanged, this, [this](int address) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.tileTableAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        applyConfigChange(cfg);
        if (_validVICEFile && cfg.useTileTable && !cfg.pictureRipMode) {
            startPassBMapScan();
        }
    });
    connect(_tilesTab, &ViceTilesTab::tileTableAddressDragged, this, [this](int address) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.tileTableAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        applyConfigChange(cfg, true);
    });
    connect(_tilesTab, &ViceTilesTab::addressDragFinished, this, [this]() {
        flushPendingSync();
        const vchar64::vice::ViceRipConfig& cfg = _session.config();
        if (_validVICEFile && cfg.useTileTable && !cfg.pictureRipMode) {
            startPassBMapScan();
        }
    });
    connect(_tilesTab, &ViceTilesTab::tileGeometryChanged, this, [this](QSize tile_size, int tile_count, vchar64::vice::ViceTileLayout layout) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.tileSize = tile_size;
        cfg.tileCount = tile_count;
        cfg.tileLayout = layout;
        if (!cfg.pictureRipMode && cfg.useTileTable && cfg.mapRamAddress < 0) {
            cfg.mapSize = LiveScreenMapDimensions(cfg);
        }
        applyConfigChange(cfg);
        if (_validVICEFile && cfg.useTileTable && !cfg.pictureRipMode) {
            startPassBMapScan();
        }
    });
    connect(_tilesTab, &ViceTilesTab::bitmapAddressChanged, this, [this](int address) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        const int cs_max = _allowUnaligned ? 0xFFFF : kMaxCharsetOffset;
        cfg.charsetOrBitmapAddress = static_cast<uint16_t>(std::clamp(address, 0, cs_max));
        applyConfigChange(cfg);
    });
    connect(_tilesTab, &ViceTilesTab::bitmapScreenAddressChanged, this, [this](int address) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        const int sr_max = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        cfg.screenRamAddress = static_cast<uint16_t>(std::clamp(address, 0, sr_max));
        applyConfigChange(cfg);
    });
    connect(_tilesTab, &ViceTilesTab::bitmapModeChanged, this, [this](bool multicolor) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        if (cfg.pictureRipMode) {
            cfg.characterMode = static_cast<uint8_t>(
                multicolor
                    ? State::CHARACTER_MODE_BITMAP_MULTICOLOR
                    : State::CHARACTER_MODE_BITMAP_HIRES);
            applyConfigChange(cfg);
        }
    });
    connect(_tilesTab, &ViceTilesTab::standardScreenScrubStepped, this, [this](int delta_steps) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        const int sr_max = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        const int step = _allowUnaligned ? 256 : 1024;
        const int next_sr = std::clamp(static_cast<int>(cfg.screenRamAddress) + (delta_steps * step), 0, sr_max);
        cfg.screenRamAddress = static_cast<uint16_t>(next_sr);
        applyConfigChange(cfg);
    });
    connect(_tilesTab, &ViceTilesTab::tileColorRamChanged, this, [this](bool enabled, int address) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        if (enabled && cfg.foregroundColorMode == static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR)) {
            cfg.foregroundColorMode = static_cast<uint8_t>(
                cfg.useTileTable ? State::FOREGROUND_COLOR_PER_TILE : State::FOREGROUND_COLOR_PER_CHAR_DEF);
        }
        cfg.tileOrCharColorRamAddress = enabled ? std::clamp(address, 0, 0xFFFF) : -1;
        applyConfigChange(cfg);
    });
    connect(_tilesTab, &ViceTilesTab::materialsRamChanged, this, [this](bool enabled, int address, bool high_nibble) {
        if (enabled && _launchMode == ViceImportLaunchMode::kStandard) {
            const QSignalBlocker b_mat(_footerMaterialsCheck);
            _footerMaterialsCheck->setChecked(true);
        }
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.charMaterialsRamAddress = enabled ? std::clamp(address, 0, 0xFFFF) : -1;
        cfg.charMaterialsHighNibble = high_nibble;
        applyConfigChange(cfg);
    });

    // Tab 3: World Map.
    connect(_mapTab, &ViceMapTab::mapSourceChanged, this, [this](bool custom_map) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        if (custom_map) {
            cfg.mapRamAddress = std::clamp(_mapTab->rememberedCustomMapAddress(), 0, 0xFFFF);
            cfg.mapSize = _mapTab->rememberedCustomMapSize();
            cfg.mapLayout = _mapTab->rememberedMapLayout();
            cfg.map16BitLE = _mapTab->isMap16BitChecked();
        } else {
            cfg.mapRamAddress = -1;
            cfg.mapSize = LiveScreenMapDimensions(cfg);
        }
        applyConfigChange(cfg);
    });
    connect(_mapTab, &ViceMapTab::mapAddressChanged, this, [this](int address) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        if (cfg.mapRamAddress >= 0) {
            cfg.mapRamAddress = std::clamp(address, 0, 0xFFFF);
            applyConfigChange(cfg);
        }
    });
    connect(_mapTab, &ViceMapTab::mapAddressDragged, this, [this](int address) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        if (cfg.mapRamAddress >= 0) {
            cfg.mapRamAddress = std::clamp(address, 0, 0xFFFF);
            applyConfigChange(cfg, true);
        }
    });
    connect(_mapTab, &ViceMapTab::addressDragFinished, this, &ImportVICEDialog::flushPendingSync);
    connect(_mapTab, &ViceMapTab::mapGeometryChanged, this, [this](QSize map_size, vchar64::vice::ViceMapLayout layout, bool map_16bit) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        const bool layout_changed = (cfg.mapLayout != layout);
        if (cfg.mapRamAddress >= 0) {
            cfg.mapSize = map_size;
            cfg.mapLayout = layout;
            cfg.map16BitLE = map_16bit;
            applyConfigChange(cfg);
            if (_validVICEFile && layout_changed && !cfg.pictureRipMode) {
                startPassBMapScan();
            }
        }
    });
    connect(_mapTab, &ViceMapTab::autoHeightRequested, this, [this]() {
        const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snap = _session.snapshot();
        if (!_validVICEFile || !snap) {
            return;
        }
        vchar64::vice::ViceRipConfig cfg = _session.config();
        if (cfg.mapRamAddress < 0) {
            return;
        }
        const int max_tile_index = cfg.useTileTable ? std::max(0, cfg.tileCount - 1) : 255;
        const int estimated_h = vchar64::EstimateViceMapHeight(
            snap->ramBankData(cfg.ramBank),
            static_cast<uint16_t>(std::clamp(cfg.mapRamAddress, 0, 0xFFFF)),
            std::clamp(cfg.mapSize.width(), 1, kMaxUiMapDim),
            max_tile_index,
            cfg.map16BitLE);
        cfg.mapSize.setHeight(std::clamp(estimated_h, 1, kMaxUiMapDim));
        applyConfigChange(cfg);
    });
    connect(_mapTab, &ViceMapTab::scanMapsRequested, this, [this]() {
        if (_validVICEFile && !_session.config().pictureRipMode) {
            startPassBMapScan();
        }
    });
    connect(_mapTab, &ViceMapTab::showDiscoveredMapsRequested, this, [this]() {
        const bool persist_preference = (_launchMode == ViceImportLaunchMode::kStandard);
        setSidebarVisibleExplicit(true, persist_preference);
    });
    connect(_mapTab, &ViceMapTab::screenScrubStepped, this, [this](int delta_steps) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        const int sr_max = _allowUnaligned ? 0xFFFF : kMaxScreenRamOffset;
        const int step = _allowUnaligned ? 256 : 1024;
        cfg.screenRamAddress = static_cast<uint16_t>(
            std::clamp(static_cast<int>(cfg.screenRamAddress) + (delta_steps * step), 0, sr_max));
        applyConfigChange(cfg);
    });
    connect(_mapTab, &ViceMapTab::cropRectChanged, this, [this](std::optional<QRect> crop_rect) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.mapCropRect = crop_rect;
        applyConfigChange(cfg);
    });
    connect(_mapTab, &ViceMapTab::applySuggestedCropRequested, this, [this](const QRect& suggested_crop) {
        const vchar64::vice::ViceRipRecipe before_recipe = captureCurrentRecipe();
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.mapCropRect = suggested_crop;
        applyConfigChange(cfg);
        commitUndoAutoApplyIfChanged(before_recipe);
    });
    connect(_mapTab, &ViceMapTab::inspectTileRequested, this, [this](int tile_index) {
        const vchar64::vice::ViceRipConfig& cfg = _session.config();
        if (cfg.useTileTable && !cfg.pictureRipMode) {
            _tabWidget->setCurrentIndex(kTabTilesBitmap);
            _tilesTab->highlightTileIndex(tile_index);
        } else if (!cfg.pictureRipMode) {
            _tabWidget->setCurrentIndex(kTabCharsetScreen);
            _charsetTab->highlightCharIndex(tile_index);
        }
    });
    connect(_mapTab, &ViceMapTab::gridToggled, this, &ImportVICEDialog::onGridToggled);
    connect(_mapTab, &ViceMapTab::crtPreviewToggled, this, &ImportVICEDialog::onCrtPreviewToggled);

    // Tab 4: Hardware Sprites.
    connect(_spritesTab, &ViceSpritesTab::spriteSourceChanged, this, [this](vchar64::vice::ViceSpriteRipMode mode) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.spriteMode = mode;
        cfg.placeActiveSpritesAsEntities = (mode == vchar64::vice::ViceSpriteRipMode::kActiveVicSprites);
        applyConfigChange(cfg);
    });
    connect(_spritesTab, &ViceSpritesTab::spriteBankAddressChanged, this, [this](int address) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.spriteBankAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        applyConfigChange(cfg);
    });
    connect(_spritesTab, &ViceSpritesTab::spriteBankAddressDragged, this, [this](int address) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.spriteBankAddress = static_cast<uint16_t>(std::clamp(address, 0, 0xFFFF));
        applyConfigChange(cfg, true);
    });
    connect(_spritesTab, &ViceSpritesTab::addressDragFinished, this, &ImportVICEDialog::flushPendingSync);
    connect(_spritesTab, &ViceSpritesTab::spriteCountChanged, this, [this](int count) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.spriteCount = std::clamp(count, 1, 256);
        applyConfigChange(cfg);
    });
    connect(_spritesTab, &ViceSpritesTab::spriteMulticolorToggled, this, [this](bool multicolor) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.spriteBankMulticolor = multicolor;
        applyConfigChange(cfg);
    });
    connect(_spritesTab, &ViceSpritesTab::autoPairOverlaysToggled, this, [this](bool enabled) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.autoPairSpriteOverlays = enabled;
        applyConfigChange(cfg);
    });
    connect(_spritesTab, &ViceSpritesTab::entitiesCheckToggled, this, &ImportVICEDialog::onEntitiesCheckToggled);
    connect(_spritesTab, &ViceSpritesTab::spriteSelectionMaskChanged, this, [this](const std::vector<bool>& mask) {
        _session.setSpriteSelectionMask(mask);
        _pendingUiRefresh = true;
        flushPendingSync();
    });
    connect(_spritesTab, &ViceSpritesTab::spriteSwatchClicked, this, [this](int mc_slot) {
        onColorSwatchClicked((mc_slot == 0) ? kSwatchSlotSpriteMc0 : kSwatchSlotSpriteMc1);
    });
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
    connect(_footerSpritesCheck, &QCheckBox::toggled, this, [this](bool) {
        syncPreviewEntities();
        updateFooterSummaryAndButtons();
    });
    connect(_spriteAppendRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            onSpriteMergeModeChanged();
        }
    });
    connect(_spriteReplaceRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked) {
            onSpriteMergeModeChanged();
        }
    });
    connect(_footerEntitiesCheck, &QCheckBox::toggled, this, &ImportVICEDialog::onEntitiesCheckToggled);
    connect(_updateSharedSpriteColorsCheck, &QCheckBox::clicked, this, [this](bool) {
        _userToggledSharedSpriteColors = true;
        updateFooterSummaryAndButtons();
    });

    connect(_cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(_importBtn, &QPushButton::clicked, this, &ImportVICEDialog::accept);
}

void ImportVICEDialog::applyInitialGeometry()
{
    if (_launchMode == ViceImportLaunchMode::kStandard) {
        const QByteArray saved_geom = Preferences::getInstance().getViceDialogGeometry();
        if (!saved_geom.isEmpty() && restoreGeometry(saved_geom)) {
            return;
        }
    }

    int target_w = (_launchMode == ViceImportLaunchMode::kSpritesOnly)
        ? kDefaultSpritesOnlyWidthPx
        : kDefaultStudioWidthPx;
    int target_h = (_launchMode == ViceImportLaunchMode::kSpritesOnly)
        ? kDefaultSpritesOnlyHeightPx
        : kDefaultStudioHeightPx;

    QScreen* const active_screen = (screen() != nullptr) ? screen() : QGuiApplication::primaryScreen();
    if (active_screen != nullptr) {
        const QRect avail = active_screen->availableGeometry();
        if (avail.width() > 0 && avail.height() > 0) {
            target_w = std::min(target_w, avail.width());
            target_h = std::min(target_h, avail.height());
        }
    }

    resize(target_w, target_h);
}

void ImportVICEDialog::applyResponsiveSidebarState()
{
    if (_userToggledSidebarInSession || _discoverySidebar == nullptr) {
        return;
    }
    const int threshold = (_launchMode == ViceImportLaunchMode::kSpritesOnly)
        ? kSpritesOnlySidebarThresholdPx
        : kSidebarAutoOpenThresholdPx;
    const bool should_show = _sidebarPrefVisible && (width() >= threshold);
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
        const int total_w = std::max(width(), kSidebarDefaultWidthPx + 400);
        _studioSplitter->setSizes({ kSidebarDefaultWidthPx, std::max(320, total_w - kSidebarDefaultWidthPx) });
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
    _spritesTab->clearSprites();
    refreshRamBankCombo();

    if (_tabWidget != nullptr) {
        _tabWidget->setTabText(kTabSprites, tr("Hardware Sprites (0)"));
    }
    if (_labelError != nullptr) {
        _labelError->setText(message);
        _labelError->setVisible(!message.isEmpty());
    }
    syncAllUiFromSession(0U);
}

void ImportVICEDialog::applyDetectedVicDefaults(int ram_bank)
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snap = _session.snapshot();
    if (!snap) {
        return;
    }

    _allowUnaligned = false;
    const vchar64::vice::ViceRipConfig default_cfg = BuildStudioDefaultConfig(*snap, ram_bank);
    const bool has_active_sprites = (snap->rawVicRegisters()[0x15U] != 0U);

    _charsetTab->setShowSpritesOverlay(has_active_sprites);
    {
        const QSignalBlocker b_f_cs(_footerCharsetCheck);
        const QSignalBlocker b_f_ts(_footerTilesetCheck);
        const QSignalBlocker b_f_mat(_footerMaterialsCheck);
        const QSignalBlocker b_f_map(_footerMapCheck);
        const QSignalBlocker b_f_vic(_footerVicColorsCheck);
        const QSignalBlocker b_f_spr(_footerSpritesCheck);
        const QSignalBlocker b_f_ent(_footerEntitiesCheck);

        if (_launchMode == ViceImportLaunchMode::kSpritesOnly) {
            _footerSpritesCheck->setChecked(true);
            _footerEntitiesCheck->setChecked(false);
        } else {
            _footerCharsetCheck->setChecked(true);
            _footerTilesetCheck->setChecked(false);
            _footerMaterialsCheck->setChecked(false);
            _footerMapCheck->setChecked(true);
            _footerVicColorsCheck->setChecked(true);
            _footerSpritesCheck->setChecked(has_active_sprites);
            _footerEntitiesCheck->setChecked(false);
        }
    }

    _userToggledSharedSpriteColors = false;
    restorePassAMapDiscoveries();
    _session.setPaletteOverrides(vchar64::vice::VicePaletteOverrides { });
    _session.setConfig(default_cfg);
    syncPreviewEntities();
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
    const vchar64::vice::ViceRipConfig& cfg = _session.config();
    _discoverySidebar->refreshThumbnails(
        _session.previewState(),
        _session.snapshot().get(),
        cfg.ramBank,
        cfg.mapLayout,
        cfg.map16BitLE);
}

void ImportVICEDialog::flushDeferredSidebarThumbnails()
{
    if (_sidebarThumbnailsDirty) {
        requestSidebarThumbnailRefresh();
    }
}

void ImportVICEDialog::applyConfigChange(const vchar64::vice::ViceRipConfig& cfg, bool from_drag)
{
    _session.setConfig(cfg);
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

    const bool sprites_tab_visible = (_tabWidget != nullptr) && (_tabWidget->currentIndex() == kTabSprites);
    _spritesTab->syncFromSession(_session, _snapshotLoadRevision, valid, sprites_tab_visible);

    if (_tabWidget != nullptr) {
        _tabWidget->setTabText(kTabSprites, tr("Hardware Sprites (%1)").arg(_session.rippedSprites().sprites.size()));
    }

    refreshTab1SpriteOverlay();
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
    if (_launchMode == ViceImportLaunchMode::kStandard) {
        _mapMergeModeWidget->setVisible(show_merge_modes);
    }
    _spriteMergeModeWidget->setVisible(show_merge_modes);
    _updateSharedSpriteColorsCheck->setVisible(show_merge_modes);

    updateFooterSummaryAndButtons();
}

void ImportVICEDialog::syncPreviewEntities()
{
    const bool entities_enabled = (_launchMode == ViceImportLaunchMode::kStandard)
        && _footerSpritesCheck->isChecked()
        && _footerEntitiesCheck->isChecked()
        && (_session.config().spriteMode == vchar64::vice::ViceSpriteRipMode::kActiveVicSprites);
    _session.setPreviewEntitiesEnabled(entities_enabled);
}

void ImportVICEDialog::refreshTab1SpriteOverlay()
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snap = _session.snapshot();
    const vchar64::vice::ViceRipConfig& cfg = _session.config();
    if (!_validVICEFile || !snap || !_charsetTab->isShowSpritesOverlayChecked() || cfg.mapRamAddress >= 0) {
        _charsetTab->clearActiveVicOverlaySprites();
        return;
    }

    if (cfg.spriteMode == vchar64::vice::ViceSpriteRipMode::kActiveVicSprites) {
        _charsetTab->setActiveVicOverlaySprites(_session.rippedSprites(), _session.rippedSpriteMeta());
        return;
    }

    vchar64::vice::ViceRipConfig overlay_cfg = cfg;
    overlay_cfg.spriteMode = vchar64::vice::ViceSpriteRipMode::kActiveVicSprites;
    overlay_cfg.autoPairSpriteOverlays = false;
    overlay_cfg.placeActiveSpritesAsEntities = false;

    std::vector<vchar64::vice::ViceSpriteMeta> overlay_meta;
    const std::array<uint8_t, 64> effective_vic = _session.effectiveVicRegisters();
    const vchar64::SpriteBank overlay_sprites = vchar64::vice::RipSpritesFromViceSnapshot(
        snap->ramBankData(cfg.ramBank),
        effective_vic.data(),
        overlay_cfg,
        nullptr,
        nullptr,
        &overlay_meta);
    _charsetTab->setActiveVicOverlaySprites(overlay_sprites, overlay_meta);
}

void ImportVICEDialog::refreshTelemetryBar()
{
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snap = _session.snapshot();
    if (!_validVICEFile || !snap) {
        _telemetryLine1->setText(
            tr("No VICE snapshot loaded. Browse for a .vsf file to inspect RAM, tiles, bitmaps, and sprites."));
        _telemetryLine2->setText(tr("Active Sprites: 0 ($D015=$00)"));
        return;
    }

    const vchar64::vice::ViceSnapshotInfo& info = snap->info();
    const std::array<uint8_t, 64>& raw_regs = snap->rawVicRegisters();
    const QString machine_tag = info.isC128
        ? tr("[C128 B%1]").arg(_session.config().ramBank)
        : QStringLiteral("[C64]");
    const QString seuck_tag = info.isSeuck ? QStringLiteral(" [SEUCK]") : QString();
    const unsigned int bank_start = static_cast<unsigned int>(info.vicBank) * 0x4000U;
    const unsigned int bank_end = bank_start + 0x3FFFU;

    _telemetryLine1->setText(
        tr("%1%2 VIC Bank %3 (%4-%5) | $D011=%6 $D016=%7 $D018=%8 (%9)")
            .arg(machine_tag, seuck_tag)
            .arg(static_cast<int>(info.vicBank))
            .arg(FormatHex4(bank_start), FormatHex4(bank_end))
            .arg(FormatHex2(raw_regs[0x11U]))
            .arg(FormatHex2(raw_regs[0x16U]))
            .arg(FormatHex2(raw_regs[0x18U]))
            .arg(VideoModeDisplayName(info.detectedVideoMode)));

    const int active_sprite_count = std::popcount(raw_regs[0x15U]);
    _telemetryLine2->setText(
        tr("BG:%1 MC1:%2 MC2:%3 | Active Sprites: %4 ($D015=%5)")
            .arg(FormatHex2(raw_regs[0x21U] & 0x0FU))
            .arg(FormatHex2(raw_regs[0x22U] & 0x0FU))
            .arg(FormatHex2(raw_regs[0x23U] & 0x0FU))
            .arg(active_sprite_count)
            .arg(FormatHex2(raw_regs[0x15U])));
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
    const ViceMemoryMapBar::PinKind active_pin = activePinForCurrentTab();
    const int tile_bytes = cfg.tileCount * std::max(1, cfg.tileSize.width()) * std::max(1, cfg.tileSize.height());
    const int map_bytes = std::max(1, cfg.mapSize.width())
        * std::max(1, cfg.mapSize.height())
        * ((cfg.mapRamAddress >= 0 && cfg.map16BitLE) ? 2 : 1);
    const uint16_t map_addr = (cfg.mapRamAddress >= 0)
        ? static_cast<uint16_t>(std::clamp(cfg.mapRamAddress, 0, 0xFFFF))
        : cfg.screenRamAddress;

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
    pins.push_back(ViceMemoryMapBar::MemoryPin {
        ViceMemoryMapBar::PinKind::kTileTable,
        cfg.tileTableAddress,
        tile_bytes,
        !cfg.pictureRipMode && cfg.useTileTable,
        active_pin == ViceMemoryMapBar::PinKind::kTileTable,
    });
    pins.push_back(ViceMemoryMapBar::MemoryPin {
        ViceMemoryMapBar::PinKind::kMapData,
        map_addr,
        map_bytes,
        !cfg.pictureRipMode,
        active_pin == ViceMemoryMapBar::PinKind::kMapData,
    });
    pins.push_back(ViceMemoryMapBar::MemoryPin {
        ViceMemoryMapBar::PinKind::kSpriteBank,
        cfg.spriteBankAddress,
        std::clamp(cfg.spriteCount, 1, 256) * 64,
        true,
        active_pin == ViceMemoryMapBar::PinKind::kSpriteBank,
    });

    _memoryMapBar->setPins(pins);
    _memoryMapBar->setActivePin(active_pin);
}

void ImportVICEDialog::refreshRamBankCombo()
{
    if (_ramBankCombo == nullptr || _ramBankLabel == nullptr) {
        return;
    }
    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snap = _session.snapshot();
    const bool show_banks = _validVICEFile && snap && (snap->ramBankCount() > 1);
    _ramBankLabel->setVisible(show_banks);
    _ramBankCombo->setVisible(show_banks);

    const QSignalBlocker blocker(_ramBankCombo);
    _ramBankCombo->clear();
    if (!show_banks) {
        return;
    }
    const int bank_count = snap->ramBankCount();
    for (int bank_index = 0; bank_index < bank_count; ++bank_index) {
        const QString label = snap->isRamBankNonEmpty(bank_index)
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
    const vchar64::vice::ViceRipConfig& cfg = _session.config();
    const bool has_crop = _session.effectiveMapCropRect().has_value();
    if (!_validVICEFile || cfg.pictureRipMode || cfg.mapRamAddress < 0) {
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

    for (const vchar64::vice::MapDiscovery& disc : *source_list) {
        if (disc.isDuplicateHalf
            && disc.suggestedUniqueCrop.has_value()
            && static_cast<int>(disc.address) == cfg.mapRamAddress
            && QSize(disc.width, disc.height) == cfg.mapSize) {
            _mapTab->setSuggestedDuplicateHalfDiscovery(disc, has_crop);
            return;
        }
    }
    _mapTab->setSuggestedDuplicateHalfDiscovery(std::nullopt, has_crop);
}

void ImportVICEDialog::syncSharedSpriteColorsDefault()
{
    const vchar64::SpriteBank* const target_bank = effectiveTargetSpriteBank();
    const bool target_bank_empty = (target_bank == nullptr) || target_bank->sprites.empty();
    const bool is_replace = _spriteReplaceRadio->isChecked();

    const QSignalBlocker blocker(_updateSharedSpriteColorsCheck);
    if (is_replace) {
        _updateSharedSpriteColorsCheck->setChecked(true);
        _updateSharedSpriteColorsCheck->setEnabled(false);
        _updateSharedSpriteColorsCheck->setToolTip(
            tr("Replace mode always updates shared sprite multicolor registers ($D025/$D026)."));
    } else {
        const bool can_toggle = _validVICEFile
            && (_launchMode == ViceImportLaunchMode::kSpritesOnly || _footerSpritesCheck->isChecked());
        _updateSharedSpriteColorsCheck->setEnabled(can_toggle);
        _updateSharedSpriteColorsCheck->setToolTip(
            tr("Adopt snapshot $D025/$D026 multicolor registers when appending sprites."));
        if (!_userToggledSharedSpriteColors) {
            _updateSharedSpriteColorsCheck->setChecked(target_bank_empty);
        }
    }
}

void ImportVICEDialog::updateFooterSummaryAndButtons()
{
    const size_t total_sprites = _session.rippedSprites().sprites.size();
    const FilteredSpriteCounts counts = CountFilteredSpritesAndEntities(_session);
    const size_t selected_sprites = counts.selected_sprites;
    const size_t linked_entities = counts.linked_entities;

    _spritesTab->setSelectionCount(selected_sprites, total_sprites);
    _footerSpritesCheck->setText(tr("Sprites (%1 selected)").arg(selected_sprites));
    _footerEntitiesCheck->setText(tr("Entities (%1 linked)").arg(linked_entities));

    const State* const preview_state = _session.previewState();
    const vchar64::vice::ViceRipConfig& cfg = _session.config();
    const bool is_bitmap = _validVICEFile && (preview_state != nullptr) && preview_state->isBitmapMode();
    const bool is_tile_table = _validVICEFile && !is_bitmap && cfg.useTileTable;
    const bool has_materials = _validVICEFile && !is_bitmap && (cfg.charMaterialsRamAddress >= 0);

    _footerCharsetCheck->setText(
        is_bitmap ? tr("Bitmap (1,000 chars / 8 KiB)") : tr("Charset (256 chars)"));
    if (is_tile_table && preview_state != nullptr) {
        const State::TileProperties tile_props = preview_state->getTileProperties();
        _footerTilesetCheck->setText(
            tr("Tileset (%1 x %2x%3)")
                .arg(preview_state->maxTiles())
                .arg(tile_props.size.width())
                .arg(tile_props.size.height()));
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
    const QString map_dim_text = active_crop.has_value()
        ? tr("%1x%2 (cropped from %3x%4)")
              .arg(effective_map_size.width())
              .arg(effective_map_size.height())
              .arg(preview_map_size.width())
              .arg(preview_map_size.height())
        : tr("%1x%2").arg(preview_map_size.width()).arg(preview_map_size.height());
    _footerMapCheck->setText(tr("Map (%1)").arg(map_dim_text));

    const bool is_current_project = (selectedTarget() == ViceImportTarget::kCurrentProject);
    const bool is_sprites_only = (_launchMode == ViceImportLaunchMode::kSpritesOnly);

    vchar64::ViceMergeCompatibility compat;
    if (_validVICEFile && preview_state != nullptr && is_current_project && _activeState != nullptr && !is_sprites_only) {
        vchar64::ViceMergePayload probe;
        probe.isBitmapSource = preview_state->isBitmapMode();
        probe.mapSize = effective_map_size;
        probe.tileProperties = preview_state->getTileProperties();
        compat = vchar64::CheckViceMergeCompatibility(*_activeState, probe);
    }

    if (!is_sprites_only) {
        if (is_current_project) {
            _footerCharsetCheck->setEnabled(_validVICEFile && compat.canMergeCharset);
            _footerTilesetCheck->setEnabled(_validVICEFile && is_tile_table && compat.canMergeTileset);
            _footerMaterialsCheck->setEnabled(_validVICEFile && has_materials && compat.canMergeMaterials);
            const bool tileset_selected = _footerTilesetCheck->isEnabled() && _footerTilesetCheck->isChecked();
            const bool map_can_merge = compat.canMergeMap
                || (tileset_selected && compat.canMergeTileset && compat.canMergeMapIfTilesetImported);
            _footerMapCheck->setEnabled(_validVICEFile && map_can_merge);
            _footerVicColorsCheck->setEnabled(_validVICEFile && compat.canMergeVicColors);
            _footerVicColorsCheck->setText(
                compat.vicColorsBgOnly
                    ? tr("VIC Color ($D021 only)")
                    : tr("VIC Colors ($D021-$D024)"));
            const bool hide_resolved_tile_mismatch = !compat.canMergeMap
                && map_can_merge
                && compat.canMergeCharset;
            _incompatibilityLabel->setText(compat.incompatibilityReason);
            _incompatibilityLabel->setVisible(
                _validVICEFile && !compat.incompatibilityReason.isEmpty() && !hide_resolved_tile_mismatch);
        } else {
            _footerCharsetCheck->setEnabled(_validVICEFile);
            _footerTilesetCheck->setEnabled(_validVICEFile && is_tile_table);
            _footerMaterialsCheck->setEnabled(_validVICEFile && has_materials);
            _footerMapCheck->setEnabled(
                _validVICEFile
                && (!is_bitmap || _footerCharsetCheck->isChecked())
                && (!is_tile_table || _footerTilesetCheck->isChecked()));
            _footerVicColorsCheck->setEnabled(_validVICEFile);
            _footerVicColorsCheck->setText(tr("VIC Colors ($D021-$D024)"));
            _incompatibilityLabel->clear();
            _incompatibilityLabel->setVisible(false);
        }

        _footerSpritesCheck->setEnabled(_validVICEFile);
        const bool can_entities = _validVICEFile
            && _footerSpritesCheck->isChecked()
            && (cfg.spriteMode == vchar64::vice::ViceSpriteRipMode::kActiveVicSprites)
            && (linked_entities > 0U);
        _footerEntitiesCheck->setEnabled(can_entities);
        _spritesTab->setEntitiesCheckState(_footerEntitiesCheck->isChecked(), can_entities);

        const bool map_checked = _footerMapCheck->isEnabled() && _footerMapCheck->isChecked();
        _mapAddTabRadio->setEnabled(map_checked);
        _mapReplaceActiveRadio->setEnabled(map_checked);
    } else {
        _incompatibilityLabel->clear();
        _incompatibilityLabel->setVisible(false);
    }

    const bool sprites_active = is_sprites_only
        ? _validVICEFile
        : (_validVICEFile && _footerSpritesCheck->isChecked());
    _spriteAppendRadio->setEnabled(sprites_active);
    _spriteReplaceRadio->setEnabled(sprites_active);
    syncSharedSpriteColorsDefault();

    if (!_validVICEFile || preview_state == nullptr) {
        _actionPlanLabel->setText(tr("Plan: Select a valid VICE snapshot (.vsf) to import."));
        _importBtn->setEnabled(false);
        if (is_sprites_only) {
            _importBtn->setText(tr("Import 0 Sprites"));
        } else {
            _importBtn->setText(
                is_current_project ? tr("Import into Project") : tr("Import as New Project"));
        }
        return;
    }

    const bool want_charset = !is_sprites_only && _footerCharsetCheck->isEnabled() && _footerCharsetCheck->isChecked();
    const bool want_tileset = !is_sprites_only && _footerTilesetCheck->isEnabled() && _footerTilesetCheck->isChecked();
    const bool want_materials = !is_sprites_only && _footerMaterialsCheck->isEnabled() && _footerMaterialsCheck->isChecked();
    const bool want_map = !is_sprites_only && _footerMapCheck->isEnabled() && _footerMapCheck->isChecked();
    const bool want_vic_colors = !is_sprites_only && _footerVicColorsCheck->isEnabled() && _footerVicColorsCheck->isChecked();
    const bool want_sprites = (is_sprites_only || _footerSpritesCheck->isChecked()) && (selected_sprites > 0U);

    const vchar64::SpriteBank* const target_bank = effectiveTargetSpriteBank();
    const size_t existing_count = (target_bank != nullptr) ? target_bank->sprites.size() : 0U;
    const bool is_sprite_replace = _spriteReplaceRadio->isChecked();
    const size_t sprite_base_offset = is_sprite_replace ? 0U : existing_count;
    const size_t sprite_remaining_capacity = (sprite_base_offset < vchar64::SpriteBank::kMaxSprites)
        ? (vchar64::SpriteBank::kMaxSprites - sprite_base_offset)
        : 0U;
    const size_t imported_sprite_count = want_sprites
        ? std::min(selected_sprites, sprite_remaining_capacity)
        : 0U;
    const size_t truncated_sprite_count = want_sprites
        ? (selected_sprites - imported_sprite_count)
        : 0U;

    const bool want_entities = !is_sprites_only
        && want_sprites
        && (!is_current_project || imported_sprite_count > 0U)
        && _footerEntitiesCheck->isEnabled()
        && _footerEntitiesCheck->isChecked();

    if (is_sprites_only) {
        _importBtn->setText(
            (imported_sprite_count == 1U)
                ? tr("Import 1 Sprite")
                : tr("Import %1 Sprites").arg(imported_sprite_count));
    } else {
        _importBtn->setText(
            is_current_project ? tr("Import into Project") : tr("Import as New Project"));
    }

    QStringList plan_items;
    QStringList warnings;

    if (!is_current_project) {
        if (want_charset) {
            plan_items.append(is_bitmap ? tr("Bitmap (1,000 chars)") : tr("Charset (256 chars)"));
        }
        if (want_tileset) {
            const State::TileProperties tile_props = preview_state->getTileProperties();
            plan_items.append(
                tr("Tileset (%1 x %2x%3)")
                    .arg(preview_state->maxTiles())
                    .arg(tile_props.size.width())
                    .arg(tile_props.size.height()));
        }
        if (want_materials) {
            plan_items.append(tr("Materials"));
        }
        if (want_map) {
            plan_items.append(tr("Map (%1)").arg(map_dim_text));
        }
        if (want_vic_colors) {
            plan_items.append(tr("VIC Colors"));
        }
        if (want_sprites) {
            plan_items.append(tr("%1 sprite(s)").arg(selected_sprites));
        }
        if (want_entities) {
            plan_items.append(tr("%1 entity/entities").arg(linked_entities));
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

    // Current Project or Sprite Editor merge plan.
    if (want_charset) {
        plan_items.append(tr("replace Charset (256 chars)"));
    }
    if (want_tileset) {
        const State::TileProperties tile_props = preview_state->getTileProperties();
        plan_items.append(
            tr("replace Tileset (%1 x %2x%3)")
                .arg(preview_state->maxTiles())
                .arg(tile_props.size.width())
                .arg(tile_props.size.height()));
    }
    if (want_materials) {
        plan_items.append(tr("replace Materials"));
    }
    if (want_map) {
        if (_mapReplaceActiveRadio->isChecked()) {
            plan_items.append(tr("replace active map (%1)").arg(map_dim_text));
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
            plan_items.append(tr("add new %1 map tab").arg(map_dim_text));
        }
    }
    if (want_vic_colors) {
        plan_items.append(compat.vicColorsBgOnly ? tr("update $D021") : tr("update VIC colors"));
    }
    if (want_sprites) {
        const QString verb = is_sprite_replace ? tr("replace with") : tr("append");
        if (imported_sprite_count > 0U) {
            const size_t end_index = sprite_base_offset + imported_sprite_count - 1U;
            const QString range_text = (imported_sprite_count == 1U)
                ? QStringLiteral("#%1").arg(sprite_base_offset)
                : QStringLiteral("#%1..#%2").arg(sprite_base_offset).arg(end_index);
            plan_items.append(tr("%1 %2 sprite(s) (%3)").arg(verb).arg(imported_sprite_count).arg(range_text));
        }
        if (truncated_sprite_count > 0U) {
            warnings.append(
                tr("Sprite bank limit (256) will truncate %1 sprite(s).").arg(truncated_sprite_count));
        }
    }
    if (want_entities) {
        plan_items.append(tr("append %1 linked entity/entities").arg(linked_entities));
    }

    if (plan_items.isEmpty()) {
        if (want_sprites && imported_sprite_count == 0U) {
            _actionPlanLabel->setText(
                tr("Plan: Sprite bank is full (256/256 sprites); switch to Replace or free slots to import."));
        } else {
            _actionPlanLabel->setText(
                is_sprites_only
                    ? tr("Plan: Check at least one sprite to import.")
                    : tr("Plan: Select at least one compatible asset to merge."));
        }
        _importBtn->setEnabled(false);
        return;
    }

    const QString target_name = is_sprites_only
        ? tr("sprite bank")
        : QStringLiteral("\"%1\"")
              .arg(_activeDocumentTitle.isEmpty() ? tr("(untitled)") : _activeDocumentTitle);
    QString summary = is_sprites_only
        ? tr("Plan: %1 into %2.").arg(plan_items.join(QStringLiteral(", ")), target_name)
        : tr("Plan: %1 into %2 (1 Undo step).").arg(plan_items.join(QStringLiteral(", ")), target_name);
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
    const std::shared_ptr<const vchar64::vice::ViceSnapshot> snap = _session.snapshot();
    if (!_validVICEFile || !snap) {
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
    const vchar64::vice::ActiveVicSummary active_vic = vchar64::vice::BuildActiveVicSummary(*snap);
    _discoverySidebar->setActiveVicSummary(active_vic, snap->info().isC128, ram_bank);
    _discoverySidebar->setScanning(true, tr("Scanning 64 KiB RAM..."));

    QObject* const receiver = this;
    QPointer<ImportVICEDialog> weak_self(this);
    _analysisPool.start([receiver, weak_self, snap, ram_bank, generation, cancel_flag]() {
        if (cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        vchar64::vice::ViceAnalysisResult analysis = vchar64::vice::AnalyzeViceSnapshot(
            *snap,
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
    const std::shared_ptr<const vchar64::vice::ViceSnapshot> snap = _session.snapshot();
    if (!_validVICEFile || !snap || _launchMode == ViceImportLaunchMode::kSpritesOnly) {
        return;
    }

    cancelPassBAnalysis();
    const uint64_t generation = _passBGeneration;
    const vchar64::vice::ViceRipConfig cfg = _session.config();
    const int ram_bank = cfg.ramBank;
    const int max_tile_index = cfg.useTileTable ? std::max(0, cfg.tileCount - 1) : 255;
    const vchar64::vice::ViceMapLayout map_layout = cfg.mapLayout;

    std::vector<std::pair<int, int>> exclude_ranges;
    exclude_ranges.emplace_back(static_cast<int>(cfg.charsetOrBitmapAddress), cfg.pictureRipMode ? 8000 : 2048);
    if (cfg.useTileTable) {
        const int tile_bytes = cfg.tileCount
            * std::max(1, cfg.tileSize.width())
            * std::max(1, cfg.tileSize.height());
        exclude_ranges.emplace_back(static_cast<int>(cfg.tileTableAddress), tile_bytes);
    }
    if (_lastAnalysisResult.has_value() && _lastAnalysisResult->ramBank == ram_bank) {
        // Mirror Pass A's exclusions so discovered charsets and high-confidence
        // sprite banks do not masquerade as level maps on Pass-B rescans.
        for (const vchar64::vice::CharsetDiscovery& charset_disc : _lastAnalysisResult->charsets) {
            exclude_ranges.emplace_back(static_cast<int>(charset_disc.address), 2048);
        }
        for (const vchar64::vice::SpriteBankDiscovery& bank : _lastAnalysisResult->spriteBanks) {
            if (bank.padZeroRatio >= 0.25 || bank.spriteCount >= 16) {
                const uint32_t span = (bank.endAddress > static_cast<uint32_t>(bank.startAddress))
                    ? (bank.endAddress - static_cast<uint32_t>(bank.startAddress))
                    : 0U;
                if (span > 0U) {
                    exclude_ranges.emplace_back(
                        static_cast<int>(bank.startAddress),
                        static_cast<int>(span));
                }
            }
        }
    }

    auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
    _activePassBCancel = cancel_flag;
    _passBInFlight = true;
    _discoverySidebar->setScanning(true, tr("Scanning RAM for maps..."));

    QObject* const receiver = this;
    QPointer<ImportVICEDialog> weak_self(this);
    _analysisPool.start([receiver, weak_self, snap, ram_bank, max_tile_index, map_layout, exclude_ranges = std::move(exclude_ranges), generation, cancel_flag]() {
        if (cancel_flag->load(std::memory_order_relaxed)) {
            return;
        }
        vchar64::vice::ViceMapScanResult scan_result = vchar64::vice::ScanViceMapDiscoveries(
            *snap,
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
    }
    if (_passBInFlight) {
        _discoverySidebar->setScanning(true, tr("Scanning RAM for maps..."));
    }

    const vchar64::vice::ViceRipConfig& cfg = _session.config();
    _discoverySidebar->setTileTableActive(!cfg.pictureRipMode && cfg.useTileTable);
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
    if (!_passAInFlight) {
        _discoverySidebar->setScanning(false);
    }

    requestSidebarThumbnailRefresh();
    refreshMapDuplicateHalfBanner();
}

const vchar64::SpriteBank* ImportVICEDialog::effectiveTargetSpriteBank() const noexcept
{
    if (_overrideSpriteBank.has_value()) {
        return &(*_overrideSpriteBank);
    }
    if (_activeState != nullptr) {
        return &_activeState->spriteBank();
    }
    return nullptr;
}

ViceMemoryMapBar::PinKind ImportVICEDialog::activePinForCurrentTab() const noexcept
{
    if (_launchMode == ViceImportLaunchMode::kSpritesOnly) {
        return ViceMemoryMapBar::PinKind::kSpriteBank;
    }
    const int tab_index = (_tabWidget != nullptr) ? _tabWidget->currentIndex() : kTabCharsetScreen;
    const vchar64::vice::ViceRipConfig& cfg = _session.config();
    if (tab_index == kTabCharsetScreen) {
        return _focusedTab1Pin;
    }
    if (tab_index == kTabTilesBitmap) {
        if (cfg.useTileTable && !cfg.pictureRipMode) {
            return ViceMemoryMapBar::PinKind::kTileTable;
        }
        return cfg.pictureRipMode ? ViceMemoryMapBar::PinKind::kCharset : ViceMemoryMapBar::PinKind::kScreenRam;
    }
    if (tab_index == kTabMap) {
        return (cfg.mapRamAddress >= 0) ? ViceMemoryMapBar::PinKind::kMapData : ViceMemoryMapBar::PinKind::kScreenRam;
    }
    return ViceMemoryMapBar::PinKind::kSpriteBank;
}

vchar64::vice::ViceRipRecipe ImportVICEDialog::captureCurrentRecipe() const
{
    vchar64::vice::ViceRipRecipe recipe;
    recipe.config = _session.config();
    recipe.paletteOverrides = _session.paletteOverrides();
    recipe.importSprites = (_launchMode == ViceImportLaunchMode::kSpritesOnly)
        || (_footerSpritesCheck != nullptr && _footerSpritesCheck->isChecked());
    recipe.importEntities = (_launchMode == ViceImportLaunchMode::kStandard)
        && (_footerEntitiesCheck != nullptr && _footerEntitiesCheck->isChecked());
    recipe.autoPairOverlays = recipe.config.autoPairSpriteOverlays;
    return recipe;
}

void ImportVICEDialog::applyRecipe(const vchar64::vice::ViceRipRecipe& recipe, bool record_undo)
{
    const std::optional<vchar64::vice::ViceRipRecipe> before_recipe = record_undo
        ? std::optional<vchar64::vice::ViceRipRecipe>(captureCurrentRecipe())
        : std::nullopt;

    const int prev_ram_bank = _session.config().ramBank;
    vchar64::vice::ViceRipConfig cfg = recipe.config;
    if (!cfg.pictureRipMode) {
        ExitBitmapModeToText(cfg);
    }

    // Normalize legacy spriteMode == kNone to kActiveVicSprites for Tab 4 preview
    // while honoring recipe.importSprites on the footer checkbox.
    if (cfg.spriteMode == vchar64::vice::ViceSpriteRipMode::kNone) {
        cfg.spriteMode = vchar64::vice::ViceSpriteRipMode::kActiveVicSprites;
    }
    cfg.placeActiveSpritesAsEntities = (cfg.spriteMode == vchar64::vice::ViceSpriteRipMode::kActiveVicSprites);
    cfg.autoPairSpriteOverlays = recipe.autoPairOverlays;

    if (const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snap = _session.snapshot()) {
        cfg.ramBank = std::clamp(cfg.ramBank, 0, std::max(0, snap->ramBankCount() - 1));
    }

    _allowUnaligned = vchar64::vice::RecipeRequiresUnalignedAddresses(cfg);

    {
        const QSignalBlocker b_f_ts(_footerTilesetCheck);
        const QSignalBlocker b_f_mat(_footerMaterialsCheck);
        const QSignalBlocker b_f_spr(_footerSpritesCheck);
        const QSignalBlocker b_f_ent(_footerEntitiesCheck);

        if (_launchMode == ViceImportLaunchMode::kStandard) {
            _footerTilesetCheck->setChecked(!cfg.pictureRipMode && cfg.useTileTable);
            _footerMaterialsCheck->setChecked(!cfg.pictureRipMode && (cfg.charMaterialsRamAddress >= 0));
            _footerSpritesCheck->setChecked(recipe.importSprites);
            _footerEntitiesCheck->setChecked(recipe.importEntities);
        } else {
            _footerSpritesCheck->setChecked(true);
            _footerEntitiesCheck->setChecked(false);
        }
    }

    // Apply map address/size before mapCropRect because ViceRipSession clears
    // any stale crop whenever mapRamAddress or mapSize changes in setConfig().
    const std::optional<QRect> target_crop = cfg.mapCropRect;
    cfg.mapCropRect.reset();
    _session.setPaletteOverrides(recipe.paletteOverrides);
    _session.setConfig(cfg);
    if (target_crop.has_value()) {
        cfg.mapCropRect = target_crop;
        _session.setConfig(cfg);
    }
    syncPreviewEntities();
    _pendingUiRefresh = true;
    flushPendingSync();
    refreshRamBankCombo();
    if (before_recipe.has_value()) {
        commitUndoAutoApplyIfChanged(*before_recipe);
    }

    if (_validVICEFile && _session.snapshot()) {
        const bool bank_changed = (prev_ram_bank != _session.config().ramBank);
        if (bank_changed) {
            startPassAAnalysis();
        }
        if (cfg.useTileTable && !cfg.pictureRipMode) {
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
    vchar64::vice::ViceRipConfig cfg = _session.config();
    const int raw_addr = static_cast<int>(address);

    if (_launchMode == ViceImportLaunchMode::kSpritesOnly) {
        cfg.spriteMode = vchar64::vice::ViceSpriteRipMode::kRamBank;
        cfg.placeActiveSpritesAsEntities = false;
        cfg.spriteBankAddress = static_cast<uint16_t>(AlignAddressDown(raw_addr, 64, 0xFFFF));
        _session.setConfig(cfg);
        if (from_drag) {
            _dragInProgress = true;
            scheduleCoalescedSync();
        } else {
            _dragInProgress = false;
            _pendingUiRefresh = true;
            flushPendingSync();
        }
        return;
    }

    switch (kind) {
    case ViceMemoryMapBar::PinKind::kCharset: {
        const int aligned_cs = _allowUnaligned
            ? std::clamp(raw_addr, 0, 0xFFFF)
            : AlignAddressDown(raw_addr, 2048, kMaxCharsetOffset);
        cfg.charsetOrBitmapAddress = static_cast<uint16_t>(aligned_cs);
        _focusedTab1Pin = ViceMemoryMapBar::PinKind::kCharset;
        break;
    }
    case ViceMemoryMapBar::PinKind::kScreenRam: {
        const int aligned_sr = _allowUnaligned
            ? std::clamp(raw_addr, 0, 0xFFFF)
            : AlignAddressDown(raw_addr, 1024, kMaxScreenRamOffset);
        cfg.screenRamAddress = static_cast<uint16_t>(aligned_sr);
        _focusedTab1Pin = ViceMemoryMapBar::PinKind::kScreenRam;
        break;
    }
    case ViceMemoryMapBar::PinKind::kTileTable:
        ExitBitmapModeToText(cfg);
        cfg.useTileTable = true;
        cfg.tileTableAddress = address;
        if (cfg.mapRamAddress < 0) {
            cfg.mapSize = LiveScreenMapDimensions(cfg);
        }
        break;
    case ViceMemoryMapBar::PinKind::kMapData:
        ExitBitmapModeToText(cfg);
        cfg.mapRamAddress = raw_addr;
        if (_session.config().mapRamAddress < 0) {
            cfg.mapSize = _mapTab->rememberedCustomMapSize();
        }
        break;
    case ViceMemoryMapBar::PinKind::kSpriteBank:
        cfg.spriteMode = vchar64::vice::ViceSpriteRipMode::kRamBank;
        cfg.placeActiveSpritesAsEntities = false;
        cfg.spriteBankAddress = static_cast<uint16_t>(AlignAddressDown(raw_addr, 64, 0xFFFF));
        break;
    }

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

void ImportVICEDialog::finalizeAcceptedResult()
{
    _finalizedImportedState.reset();
    _finalizedMergePayload = vchar64::ViceMergePayload { };
    _finalizedMergeSelection = vchar64::ViceMergeSelection { };

    if (!_validVICEFile || _session.previewState() == nullptr) {
        return;
    }

    const std::shared_ptr<const vchar64::vice::ViceSnapshot>& snap = _session.snapshot();
    const QString default_map_name = (snap && snap->isLiveCapture())
        ? tr("VICE Live")
        : QFileInfo(_filepath).baseName();

    vchar64::ViceMergeSelection selection;
    if (_launchMode == ViceImportLaunchMode::kSpritesOnly) {
        selection.importSprites = true;
        selection.spriteMode = _spriteReplaceRadio->isChecked()
            ? vchar64::ViceSpriteMergeMode::kReplace
            : vchar64::ViceSpriteMergeMode::kAppend;
        selection.updateSharedSpriteColors = _updateSharedSpriteColorsCheck->isChecked();
    } else {
        selection.importCharset = _footerCharsetCheck->isEnabled() && _footerCharsetCheck->isChecked();
        selection.importTileset = _footerTilesetCheck->isEnabled() && _footerTilesetCheck->isChecked();
        selection.importMaterials = _footerMaterialsCheck->isEnabled() && _footerMaterialsCheck->isChecked();
        selection.importMap = _footerMapCheck->isEnabled() && _footerMapCheck->isChecked();
        selection.mapMode = _mapReplaceActiveRadio->isChecked()
            ? vchar64::ViceMapMergeMode::kReplaceActiveMap
            : vchar64::ViceMapMergeMode::kAddNewMapTab;
        selection.newMapName = default_map_name;
        selection.importVicColors = _footerVicColorsCheck->isEnabled() && _footerVicColorsCheck->isChecked();
        selection.importSprites = _footerSpritesCheck->isEnabled() && _footerSpritesCheck->isChecked();
        selection.spriteMode = _spriteReplaceRadio->isChecked()
            ? vchar64::ViceSpriteMergeMode::kReplace
            : vchar64::ViceSpriteMergeMode::kAppend;
        selection.updateSharedSpriteColors = _updateSharedSpriteColorsCheck->isChecked();
        selection.importEntities = selection.importSprites
            && _footerEntitiesCheck->isEnabled()
            && _footerEntitiesCheck->isChecked();
    }

    if (selectedTarget() == ViceImportTarget::kNewProject) {
        vchar64::Result<std::unique_ptr<State>> finalized = _session.buildFinalizedNewProjectState(selection);
        if (finalized.isOk()) {
            _finalizedImportedState = std::move(finalized.value());
        }
        return;
    }

    vchar64::ViceMergePayload payload = _session.buildFinalizedMergePayload(selection);
    // Require at least one selected sprite so unchecking all sprites cannot silently
    // wipe an existing bank on Replace or alter $D025/$D026.
    selection.importSprites = selection.importSprites && !payload.sprites.sprites.empty();
    selection.importEntities = selection.importSprites && selection.importEntities;

    _finalizedMergePayload = std::move(payload);
    _finalizedMergeSelection = std::move(selection);
}

void ImportVICEDialog::onBrowseClicked()
{
    const QString initial_dir = Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Snapshot);
    const QString picked = QFileDialog::getOpenFileName(
        this,
        tr("Select VICE Snapshot"),
        initial_dir,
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
    _discoverySidebar->setCanUndoAutoApply(false);
    applyConfigChange(cfg);
    startPassAAnalysis();
    if (cfg.useTileTable && !cfg.pictureRipMode) {
        startPassBMapScan();
    }
}

void ImportVICEDialog::onTabChanged(int index)
{
    refreshMemoryMapBarPins();
    if (index == kTabSprites && _validVICEFile) {
        _spritesTab->flushDeferredVisualRefresh(_session, _snapshotLoadRevision);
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
    } else if (swatch_slot == kSwatchSlotSpriteMc0) {
        initial_color = static_cast<uint8_t>(current_vic[0x25U] & 0x0FU);
    } else if (swatch_slot == kSwatchSlotSpriteMc1) {
        initial_color = static_cast<uint8_t>(current_vic[0x26U] & 0x0FU);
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
        } else if (swatch_slot == kSwatchSlotSpriteMc0 || swatch_slot == kSwatchSlotSpriteMc1) {
            std::array<uint8_t, 2> sp_colors = next.spriteMulticolors.value_or(std::array<uint8_t, 2> {
                static_cast<uint8_t>(current_vic[0x25U] & 0x0FU),
                static_cast<uint8_t>(current_vic[0x26U] & 0x0FU),
            });
            sp_colors[static_cast<size_t>(swatch_slot - kSwatchSlotSpriteMc0)] = masked;
            next.spriteMulticolors = sp_colors;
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

void ImportVICEDialog::onEntitiesCheckToggled(bool checked)
{
    {
        const QSignalBlocker b_footer(_footerEntitiesCheck);
        _footerEntitiesCheck->setChecked(checked);
    }
    _spritesTab->setEntitiesCheckState(checked, _footerEntitiesCheck->isEnabled());
    syncPreviewEntities();
    updateFooterSummaryAndButtons();
}

void ImportVICEDialog::onTargetRadioChanged()
{
    _userToggledSharedSpriteColors = false;
    _pendingUiRefresh = true;
    flushPendingSync();
}

void ImportVICEDialog::onSpriteMergeModeChanged()
{
    _userToggledSharedSpriteColors = false;
    syncSharedSpriteColorsDefault();
    updateFooterSummaryAndButtons();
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
    const QString initial_dir = Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Snapshot);
    const QString picked = QFileDialog::getOpenFileName(
        this,
        tr("Import VICE Rip Recipe"),
        initial_dir,
        tr("VChar64 VICE Recipe (*.vchar64vice.json *.json);;All files (*)"));
    if (picked.isEmpty()) {
        return;
    }
    if (!importRecipeFromFile(picked)) {
        QMessageBox::warning(
            this,
            tr("Import Recipe Failed"),
            tr("Could not load a valid VChar64 VICE rip recipe from:\n%1").arg(picked));
    }
}

void ImportVICEDialog::onExportRecipeClicked()
{
    if (!_validVICEFile) {
        return;
    }
    const QString initial_dir = Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Snapshot);
    const QString default_stem = _filepath.isEmpty()
        ? QStringLiteral("vice_recipe")
        : QFileInfo(_filepath).baseName();
    const QString picked = QFileDialog::getSaveFileName(
        this,
        tr("Export VICE Rip Recipe"),
        initial_dir + QLatin1Char('/') + default_stem + QStringLiteral(".vchar64vice.json"),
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
    if (_launchMode == ViceImportLaunchMode::kSpritesOnly) {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.spriteMode = vchar64::vice::ViceSpriteRipMode::kActiveVicSprites;
        cfg.placeActiveSpritesAsEntities = true;
        _session.setConfig(cfg);
        _pendingUiRefresh = true;
        flushPendingSync();
        commitUndoAutoApplyIfChanged(before_recipe);
        _tabWidget->setCurrentIndex(kTabSprites);
        return;
    }
    applyDetectedVicDefaults(_session.config().ramBank);
    commitUndoAutoApplyIfChanged(before_recipe);
    _tabWidget->setCurrentIndex(kTabCharsetScreen);
}

void ImportVICEDialog::onCharsetDiscoveryActivated(const vchar64::vice::CharsetDiscovery& discovery)
{
    if (!_validVICEFile || _launchMode == ViceImportLaunchMode::kSpritesOnly) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before_recipe = captureCurrentRecipe();
    if ((discovery.address % 2048U) != 0U) {
        _allowUnaligned = true;
    }
    vchar64::vice::ViceRipConfig cfg = _session.config();
    cfg.pictureRipMode = false;
    cfg.charsetOrBitmapAddress = discovery.address;
    cfg.characterMode = discovery.suggestedCharacterMode;
    _focusedTab1Pin = ViceMemoryMapBar::PinKind::kCharset;
    applyConfigChange(cfg);
    commitUndoAutoApplyIfChanged(before_recipe);
    _tabWidget->setCurrentIndex(kTabCharsetScreen);
}

void ImportVICEDialog::onPaletteClusterActivated(const vchar64::vice::VicRegisterCluster& cluster)
{
    if (!_validVICEFile || !_session.snapshot() || _launchMode == ViceImportLaunchMode::kSpritesOnly) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before_recipe = captureCurrentRecipe();

    const std::array<uint8_t, 64> current_vic = _session.effectiveVicRegisters();
    vchar64::vice::VicePaletteOverrides overrides = _session.paletteOverrides();
    bool touched_palette = false;

    if (cluster.hasBgPalette()) {
        std::array<uint8_t, 4> bg_colors = overrides.vicBgColors.value_or(std::array<uint8_t, 4> {
            static_cast<uint8_t>(current_vic[0x21U] & 0x0FU),
            static_cast<uint8_t>(current_vic[0x22U] & 0x0FU),
            static_cast<uint8_t>(current_vic[0x23U] & 0x0FU),
            static_cast<uint8_t>(current_vic[0x24U] & 0x0FU),
        });
        if (cluster.d021.has_value()) {
            bg_colors[0] = static_cast<uint8_t>(*cluster.d021 & 0x0FU);
        }
        if (cluster.d022.has_value()) {
            bg_colors[1] = static_cast<uint8_t>(*cluster.d022 & 0x0FU);
        }
        if (cluster.d023.has_value()) {
            bg_colors[2] = static_cast<uint8_t>(*cluster.d023 & 0x0FU);
        }
        if (cluster.d024.has_value()) {
            bg_colors[3] = static_cast<uint8_t>(*cluster.d024 & 0x0FU);
        }
        overrides.vicBgColors = bg_colors;
        touched_palette = true;
    }
    if (cluster.hasSpriteMulticolors()) {
        std::array<uint8_t, 2> sp_colors = overrides.spriteMulticolors.value_or(std::array<uint8_t, 2> {
            static_cast<uint8_t>(current_vic[0x25U] & 0x0FU),
            static_cast<uint8_t>(current_vic[0x26U] & 0x0FU),
        });
        if (cluster.d025.has_value()) {
            sp_colors[0] = static_cast<uint8_t>(*cluster.d025 & 0x0FU);
        }
        if (cluster.d026.has_value()) {
            sp_colors[1] = static_cast<uint8_t>(*cluster.d026 & 0x0FU);
        }
        overrides.spriteMulticolors = sp_colors;
        touched_palette = true;
    }

    if (touched_palette) {
        _session.setPaletteOverrides(overrides);
    } else if (cluster.d018.has_value()) {
        const uint8_t fallback_bank = _session.snapshot()->info().vicBank;
        vchar64::vice::ViceRipConfig cfg = _session.config();
        ExitBitmapModeToText(cfg);
        if (const std::optional<uint16_t> cs_addr = cluster.resolvedCharsetAddress(fallback_bank)) {
            cfg.charsetOrBitmapAddress = *cs_addr;
        }
        if (const std::optional<uint16_t> sr_addr = cluster.resolvedScreenAddress(fallback_bank)) {
            cfg.screenRamAddress = *sr_addr;
        }
        _session.setConfig(cfg);
    }

    _pendingUiRefresh = true;
    flushPendingSync();
    commitUndoAutoApplyIfChanged(before_recipe);
}

void ImportVICEDialog::onMapDiscoveryActivated(const vchar64::vice::MapDiscovery& discovery)
{
    if (!_validVICEFile || _launchMode == ViceImportLaunchMode::kSpritesOnly) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before_recipe = captureCurrentRecipe();
    vchar64::vice::ViceRipConfig cfg = _session.config();
    ExitBitmapModeToText(cfg);
    cfg.mapRamAddress = static_cast<int32_t>(discovery.address);
    cfg.mapSize = QSize(
        std::clamp(discovery.width, 1, kMaxUiMapDim),
        std::clamp(discovery.height, 1, kMaxUiMapDim));
    cfg.map16BitLE = false;
    cfg.mapCropRect.reset();
    applyConfigChange(cfg);
    commitUndoAutoApplyIfChanged(before_recipe);
    _tabWidget->setCurrentIndex(kTabMap);
}

void ImportVICEDialog::onMapDuplicateHalfCropActivated(
    const vchar64::vice::MapDiscovery& discovery,
    const QRect& crop)
{
    if (!_validVICEFile || _launchMode == ViceImportLaunchMode::kSpritesOnly) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before_recipe = captureCurrentRecipe();
    vchar64::vice::ViceRipConfig cfg = _session.config();
    ExitBitmapModeToText(cfg);
    cfg.mapRamAddress = static_cast<int32_t>(discovery.address);
    cfg.mapSize = QSize(
        std::clamp(discovery.width, 1, kMaxUiMapDim),
        std::clamp(discovery.height, 1, kMaxUiMapDim));
    cfg.map16BitLE = false;
    // Commit map address/size before mapCropRect so ViceRipSession preserves the crop.
    cfg.mapCropRect.reset();
    _session.setConfig(cfg);
    cfg.mapCropRect = crop;
    applyConfigChange(cfg);
    commitUndoAutoApplyIfChanged(before_recipe);
    _tabWidget->setCurrentIndex(kTabMap);
}

void ImportVICEDialog::onSpriteBankDiscoveryActivated(const vchar64::vice::SpriteBankDiscovery& discovery)
{
    if (!_validVICEFile) {
        return;
    }
    const vchar64::vice::ViceRipRecipe before_recipe = captureCurrentRecipe();
    vchar64::vice::ViceRipConfig cfg = _session.config();
    cfg.spriteMode = vchar64::vice::ViceSpriteRipMode::kRamBank;
    cfg.placeActiveSpritesAsEntities = false;
    cfg.spriteBankAddress = discovery.startAddress;
    cfg.spriteCount = std::clamp(discovery.spriteCount, 1, 256);
    if (_launchMode == ViceImportLaunchMode::kStandard) {
        const QSignalBlocker b_spr(_footerSpritesCheck);
        _footerSpritesCheck->setChecked(true);
    }
    _session.setConfig(cfg);
    syncPreviewEntities();
    _pendingUiRefresh = true;
    flushPendingSync();
    commitUndoAutoApplyIfChanged(before_recipe);
    _tabWidget->setCurrentIndex(kTabSprites);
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
    if (_launchMode == ViceImportLaunchMode::kSpritesOnly) {
        if (_lastAnalysisResult.has_value()) {
            if (const vchar64::vice::SpriteBankDiscovery* const matched
                = FindMatchingSpriteBankDiscovery(_lastAnalysisResult->spriteBanks, address)) {
                onSpriteBankDiscoveryActivated(*matched);
                return;
            }
        }
        applyAddressToPin(ViceMemoryMapBar::PinKind::kSpriteBank, address, from_drag);
        _tabWidget->setCurrentIndex(kTabSprites);
        return;
    }

    switch (kind) {
    case vchar64::vice::MemoryRegionKind::kCharset: {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        ExitBitmapModeToText(cfg);
        cfg.charsetOrBitmapAddress = static_cast<uint16_t>(
            _allowUnaligned
                ? static_cast<int>(address)
                : AlignAddressDown(static_cast<int>(address), 2048, kMaxCharsetOffset));
        _focusedTab1Pin = ViceMemoryMapBar::PinKind::kCharset;
        applyConfigChange(cfg);
        _tabWidget->setCurrentIndex(kTabCharsetScreen);
        break;
    }
    case vchar64::vice::MemoryRegionKind::kBitmap: {
        vchar64::vice::ViceRipConfig cfg = _session.config();
        cfg.pictureRipMode = true;
        cfg.useTileTable = false;
        cfg.characterMode = static_cast<uint8_t>(
            _tilesTab->isBitmapMulticolorChecked()
                ? State::CHARACTER_MODE_BITMAP_MULTICOLOR
                : State::CHARACTER_MODE_BITMAP_HIRES);
        cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);
        cfg.mapRamAddress = -1;
        cfg.mapSize = QSize(40, 25);
        cfg.charsetOrBitmapAddress = static_cast<uint16_t>(
            _allowUnaligned
                ? static_cast<int>(address)
                : AlignAddressDown(static_cast<int>(address), 2048, kMaxCharsetOffset));
        applyConfigChange(cfg);
        restorePassAMapDiscoveries();
        _tabWidget->setCurrentIndex(kTabTilesBitmap);
        break;
    }
    case vchar64::vice::MemoryRegionKind::kScreenRam:
        applyAddressToPin(ViceMemoryMapBar::PinKind::kScreenRam, address, from_drag);
        _tabWidget->setCurrentIndex(kTabCharsetScreen);
        break;
    case vchar64::vice::MemoryRegionKind::kTileTable:
        if (_launchMode == ViceImportLaunchMode::kStandard) {
            const QSignalBlocker b_ts(_footerTilesetCheck);
            _footerTilesetCheck->setChecked(true);
        }
        applyAddressToPin(ViceMemoryMapBar::PinKind::kTileTable, address, from_drag);
        _tabWidget->setCurrentIndex(kTabTilesBitmap);
        startPassBMapScan();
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
    case vchar64::vice::MemoryRegionKind::kSpriteBank: {
        // Match clicked page against discovered sprite banks so exact start
        // address and discovered spriteCount are adopted instead of default 16.
        if (_lastAnalysisResult.has_value()) {
            if (const vchar64::vice::SpriteBankDiscovery* const matched
                = FindMatchingSpriteBankDiscovery(_lastAnalysisResult->spriteBanks, address)) {
                onSpriteBankDiscoveryActivated(*matched);
                break;
            }
        }
        applyAddressToPin(ViceMemoryMapBar::PinKind::kSpriteBank, address, from_drag);
        _tabWidget->setCurrentIndex(kTabSprites);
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
    if (_launchMode == ViceImportLaunchMode::kSpritesOnly) {
        _tabWidget->setCurrentIndex(kTabSprites);
        return;
    }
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
    case ViceMemoryMapBar::PinKind::kSpriteBank:
        _tabWidget->setCurrentIndex(kTabSprites);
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
