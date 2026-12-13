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

// Interactive modal TrueType/OpenType font-to-C64 importer dialog.
//
// Combines system font discovery (monospaced by default) and external .ttf/.otf
// loading with 40 ms debounced conversion, a <= 64 MiB Stage-1 raster cache for
// instant threshold/color/layout updates, VIC-II swatches, a bounded preview grid,
// and opt-in Force Fit gating.

#include "importfontdialog.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <utility>

#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QImage>
#include <QLabel>
#include <QLatin1Char>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPoint>
#include <QPushButton>
#include <QRect>
#include <QRgb>
#include <QSignalBlocker>
#include <QSize>
#include <QSlider>
#include <QSpinBox>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QWidget>
#include <QtGlobal>

#include "colorrectwidget.h"
#include "core/documentimagerenderer.h"
#include "core/fontkerning.h"
#include "core/result.h"
#include "importimagepreviewwidget.h"
#include "kerningpreviewwidget.h"
#include "palette.h"
#include "preferences.h"
#include "selectcolordialog.h"
#include "state.h"
#include "ui_importfontdialog.h"

namespace {

constexpr int kConversionDebounceMs = 40;
constexpr int kCharPixelDimension = 8;
constexpr int kMinPreviewColumns = 1;
constexpr int kMaxPreviewColumns = 16;
constexpr int kMaxPreviewImageDimension = 32767;
constexpr uint64_t kMaxPreviewImageBytes = 64ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxCachedRasterBytes = 64ULL * 1024ULL * 1024ULL;
constexpr int kGridModeOff = 0;
constexpr int kGridModeTile = 1;
constexpr int kGridModeChar = 2;
constexpr int kMaxCustomSampleCodePoints = 12;

// RAII guard restoring the wait cursor on scope exit so early returns never strand it.
class ScopedWaitCursor {
public:
    explicit ScopedWaitCursor(bool active)
        : is_active(active)
    {
        if (is_active) {
            QApplication::setOverrideCursor(Qt::WaitCursor);
        }
    }

    ~ScopedWaitCursor()
    {
        if (is_active) {
            QApplication::restoreOverrideCursor();
        }
    }

    ScopedWaitCursor(const ScopedWaitCursor&) = delete;
    ScopedWaitCursor& operator=(const ScopedWaitCursor&) = delete;

private:
    bool is_active = false;
};

// Maps the Preset combo box index onto vchar64::FontCharacterPreset.
[[nodiscard]] vchar64::FontCharacterPreset PresetForIndex(int index) noexcept
{
    switch (index) {
    case 0:
        return vchar64::FontCharacterPreset::kUppercaseAZ;
    case 1:
        return vchar64::FontCharacterPreset::kAlphanumeric;
    case 2:
        return vchar64::FontCharacterPreset::kC64ScreenCodes;
    case 3:
        return vchar64::FontCharacterPreset::kPrintableAscii;
    default:
        return vchar64::FontCharacterPreset::kCustom;
    }
}

// Maps the Alignment combo box index onto vchar64::FontHorizontalAlignment.
[[nodiscard]] vchar64::FontHorizontalAlignment AlignmentForIndex(int index) noexcept
{
    switch (index) {
    case 1:
        return vchar64::FontHorizontalAlignment::kLeft;
    case 2:
        return vchar64::FontHorizontalAlignment::kRight;
    default:
        return vchar64::FontHorizontalAlignment::kCenter;
    }
}

// Maps the Map Layout combo box index onto vchar64::FontMapLayout.
[[nodiscard]] vchar64::FontMapLayout MapLayoutForIndex(int index) noexcept
{
    return (index == 1)
        ? vchar64::FontMapLayout::kSingleScrollerRow
        : vchar64::FontMapLayout::kSpecimenGrid;
}

// Maps the Kerning combo box index onto vchar64::FontKerningAlgorithm.
[[nodiscard]] vchar64::FontKerningAlgorithm KerningAlgorithmForIndex(int index) noexcept
{
    return (index == 1)
        ? vchar64::FontKerningAlgorithm::kTrueType
        : vchar64::FontKerningAlgorithm::kOptical;
}

// Returns a representative kerned preview sample whose characters exist in `preset`.
[[nodiscard]] QString DefaultKerningSampleForPreset(
    vchar64::FontCharacterPreset preset,
    const QString& custom_characters)
{
    switch (preset) {
    case vchar64::FontCharacterPreset::kUppercaseAZ:
        return QStringLiteral("AVATAR WAVE");
    case vchar64::FontCharacterPreset::kAlphanumeric:
        return QStringLiteral("AVATAR WAVE!");
    case vchar64::FontCharacterPreset::kC64ScreenCodes:
        return QStringLiteral("AVATAR WAVE");
    case vchar64::FontCharacterPreset::kPrintableAscii:
        return QStringLiteral("AVATAR To WAVE!");
    case vchar64::FontCharacterPreset::kCustom:
        return KerningPreviewWidget::clampSampleText(custom_characters, kMaxCustomSampleCodePoints);
    }
    return QStringLiteral("AVATAR WAVE");
}

// Maps the Mode combo box index onto State::CharacterMode.
[[nodiscard]] State::CharacterMode CharacterModeForIndex(int index) noexcept
{
    switch (index) {
    case 1:
        return State::CHARACTER_MODE_BITMAP_HIRES;
    case 2:
        return State::CHARACTER_MODE_MULTICOLOR;
    case 3:
        return State::CHARACTER_MODE_BITMAP_MULTICOLOR;
    default:
        return State::CHARACTER_MODE_HIRES;
    }
}

// Returns the maximum physical glyph count for a supported font import VIC-II mode.
[[nodiscard]] int CharLimitForMode(State::CharacterMode mode) noexcept
{
    return State::isBitmapMode(mode) ? State::kMaxBitmapChars : 256;
}

// Computes the total coverage-bitmap byte footprint of `rasterized` so the dialog's
// Stage-1 raster cache stays strictly bounded by `kMaxCachedRasterBytes`.
[[nodiscard]] uint64_t ComputeRasterizedFontBytes(const vchar64::RasterizedFontSet& rasterized) noexcept
{
    uint64_t total_bytes = 0ULL;
    for (const vchar64::RasterizedGlyphBitmap& glyph : rasterized.glyphs) {
        const qsizetype bytes = glyph.coverage.sizeInBytes();
        if (bytes > 0) {
            total_bytes += static_cast<uint64_t>(bytes);
        }
    }
    return total_bytes;
}

// Renders all active tiles of `state` into a compact near-square preview grid capped at
// 64 MiB and 32,767 px per axis, ensuring Single Scroller Row maps and huge 32x32 fonts
// always remain crisp and readable inside the live preview widget.
[[nodiscard]] QImage RenderFontPreviewGrid(const State& state)
{
    const int tile_count = state.maxTiles();
    const State::TileProperties props = state.getTileProperties();
    const int tile_w = props.size.width();
    const int tile_h = props.size.height();
    if (tile_count <= 0 || tile_w <= 0 || tile_h <= 0) {
        return QImage { };
    }

    const int tile_px_w = tile_w * kCharPixelDimension;
    const int tile_px_h = tile_h * kCharPixelDimension;
    const int desired_cols = std::clamp(
        static_cast<int>(std::ceil(std::sqrt(static_cast<double>(tile_count)))),
        kMinPreviewColumns,
        kMaxPreviewColumns);
    const int max_cols_by_dim = std::max(1, kMaxPreviewImageDimension / tile_px_w);
    const int cols = std::clamp(desired_cols, 1, max_cols_by_dim);
    const int total_rows = (tile_count + cols - 1) / cols;

    const uint64_t img_w_u64 = static_cast<uint64_t>(cols) * static_cast<uint64_t>(tile_px_w);
    if (img_w_u64 == 0ULL || img_w_u64 > static_cast<uint64_t>(kMaxPreviewImageDimension)) {
        return QImage { };
    }

    const uint64_t bytes_per_pixel_row = img_w_u64 * 4ULL;
    const uint64_t max_img_h = std::min<uint64_t>(
        static_cast<uint64_t>(kMaxPreviewImageDimension),
        kMaxPreviewImageBytes / bytes_per_pixel_row);
    const int max_rows = static_cast<int>(max_img_h / static_cast<uint64_t>(tile_px_h));
    const int rendered_rows = std::clamp(total_rows, 0, max_rows);
    if (rendered_rows <= 0) {
        return QImage { };
    }

    const int img_w = static_cast<int>(img_w_u64);
    const int img_h = rendered_rows * tile_px_h;
    QImage image(img_w, img_h, QImage::Format_ARGB32);
    if (image.isNull()) {
        return QImage { };
    }

    const QRgb bg_rgb = Palette::getColor(state.getGlobalColorForPen(State::PEN_BACKGROUND)).rgba();
    image.fill(bg_rgb);

    const int rendered_tiles = std::min(tile_count, cols * rendered_rows);
    for (int tile_idx = 0; tile_idx < rendered_tiles; ++tile_idx) {
        const int col = tile_idx % cols;
        const int row = tile_idx / cols;
        DocumentImageRenderer::drawTileToImage(
            state,
            image,
            col * tile_px_w,
            row * tile_px_h,
            tile_idx,
            tile_w,
            tile_h,
            false);
    }

    return image;
}

} // namespace

ImportFontDialog::ImportFontDialog(QWidget* parent)
    : QDialog(parent)
    , ui(std::make_unique<Ui::ImportFontDialog>())
    , _debounceTimer(new QTimer(this))
{
    ui->setupUi(this);

    ui->spinTileWidth->setMaximum(State::MAX_TILE_WIDTH);
    ui->spinTileHeight->setMaximum(State::MAX_TILE_HEIGHT);

    ui->widgetPreview->setDoubleWideMulticolor(false);
    ui->widgetPreview->setSelectionEnabled(false);

    ui->widgetKerningPreview->setAutoFit(true);
    ui->widgetKerningPreview->setInteractive(false);
    ui->widgetKerningPreview->setShowGuides(false);
    ui->widgetKerningPreview->setScrolling(false);
    ui->lineEditKerningSample->setMaxLength(KerningPreviewWidget::kMaxSampleLength);
    ui->comboKerningAlgorithm->setToolTip(
        tr("Optical computes proportional widths and pair deltas from quantized C64 tile silhouettes. "
           "TrueType Native extracts HarfBuzz shaping metrics directly from the font file."));

    ui->widgetBg->setInteractive(true);
    ui->widgetFg->setInteractive(true);
    ui->widgetMc1->setInteractive(true);
    ui->widgetMc2->setInteractive(true);

    ui->widgetBg->setToolTip(tr("Background color ($D021). Click to choose C64 color 0..15."));
    ui->widgetMc1->setToolTip(
        tr("Multicolor 1 (2bpp shade 1: $D022 in Text Multicolor, Screen RAM high nibble in Bitmap Multicolor)."));
    ui->widgetMc2->setToolTip(
        tr("Multicolor 2 (2bpp shade 2: $D023 in Text Multicolor, Screen RAM low nibble in Bitmap Multicolor)."));

    {
        const QSignalBlocker block_preset(ui->comboPreset);
        const QSignalBlocker block_chars(ui->lineEditCharacters);
        const QSignalBlocker block_grid(ui->comboGridMode);
        const QSignalBlocker block_kerning(ui->comboKerningAlgorithm);
        const QSignalBlocker block_sample(ui->lineEditKerningSample);
        ui->comboPreset->setCurrentIndex(static_cast<int>(vchar64::FontCharacterPreset::kUppercaseAZ));
        ui->lineEditCharacters->setText(vchar64::fontPresetCharacters(vchar64::FontCharacterPreset::kUppercaseAZ));
        ui->comboGridMode->setCurrentIndex(kGridModeTile);
        ui->comboKerningAlgorithm->setCurrentIndex(0);
        const QString initial_sample = DefaultKerningSampleForPreset(
            vchar64::FontCharacterPreset::kUppercaseAZ,
            ui->lineEditCharacters->text());
        ui->lineEditKerningSample->setText(initial_sample);
        ui->widgetKerningPreview->setSampleText(initial_sample);
    }

    populateSystemFonts();

    _debounceTimer->setSingleShot(true);
    _debounceTimer->setInterval(kConversionDebounceMs);

    setupConnections();
    updateControlStates();
    updateSwatchDisplay();
    runConversionNow();
}

ImportFontDialog::~ImportFontDialog()
{
    releaseLoadedFont();
}

void ImportFontDialog::setFontFilepath(const QString& path)
{
    if (path.isEmpty()) {
        return;
    }
    loadExternalFontFile(path);
}

QString ImportFontDialog::documentTitle() const
{
    if (!_externalFontPath.isEmpty()) {
        const QFileInfo info(_externalFontPath);
        const QString base_name = info.completeBaseName();
        if (!base_name.isEmpty()) {
            return base_name;
        }
        if (!info.baseName().isEmpty()) {
            return info.baseName();
        }
        if (!_externalFontFamily.isEmpty()) {
            return _externalFontFamily;
        }
    }

    const QString family = ui->comboSystemFont->currentText().trimmed();
    return family.isEmpty() ? tr("Imported Font") : family;
}

std::unique_ptr<State> ImportFontDialog::takeImportedState() noexcept
{
    return std::move(_importedState);
}

void ImportFontDialog::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) {
        QDialog::mousePressEvent(event);
        return;
    }

    struct SwatchBinding {
        ColorRectWidget* widget;
        uint8_t* target_color;
        bool restrict_text_mc_fg;
    };

    const bool is_text_mc = (CharacterModeForIndex(ui->comboCharacterMode->currentIndex())
        == State::CHARACTER_MODE_MULTICOLOR);
    const std::array<SwatchBinding, 4> swatches = { {
        { ui->widgetBg, &_backgroundColor, false },
        { ui->widgetFg, &_foregroundColor, is_text_mc },
        { ui->widgetMc1, &_multicolor1Color, false },
        { ui->widgetMc2, &_multicolor2Color, false },
    } };

    for (const SwatchBinding& binding : swatches) {
        ColorRectWidget* const widget = binding.widget;
        if (widget == nullptr || !widget->isVisible() || !widget->isEnabled()) {
            continue;
        }
        const QPoint local_pos = widget->mapFrom(this, event->pos());
        if (!widget->rect().contains(local_pos)) {
            continue;
        }

        const unsigned int mask = binding.restrict_text_mc_fg ? 0x07U : 0x0FU;
        const uint8_t previous_color = *binding.target_color;
        // Declare `applied_color` before `color_dialog` so LIFO destruction keeps the
        // `[&applied_color]` signal capture valid. Tracking the masked applied color skips
        // redundant conversions on cancel-without-pick, OK-after-preview, and 0..7 wraps.
        uint8_t applied_color = static_cast<uint8_t>(static_cast<unsigned int>(previous_color) & mask);
        SelectColorDialog color_dialog(this);
        color_dialog.setCurrentColor(static_cast<int>(applied_color));

        uint8_t* const target_color = binding.target_color;
        connect(
            &color_dialog,
            &SelectColorDialog::colorSelected,
            this,
            [this, target_color, mask, &applied_color](int color_index) {
                const uint8_t next_color = static_cast<uint8_t>(static_cast<unsigned int>(color_index) & mask);
                if (next_color == applied_color) {
                    return;
                }
                *target_color = next_color;
                applied_color = next_color;
                updateSwatchDisplay();
                runConversionNow();
            });

        if (color_dialog.exec() == QDialog::Accepted) {
            const int chosen = color_dialog.getSelectedColor();
            if (chosen >= 0) {
                *target_color = static_cast<uint8_t>(static_cast<unsigned int>(chosen) & mask);
            }
        } else {
            *target_color = previous_color;
        }

        const uint8_t final_effective_color = static_cast<uint8_t>(static_cast<unsigned int>(*target_color) & mask);
        if (final_effective_color != applied_color) {
            updateSwatchDisplay();
            runConversionNow();
        }
        event->accept();
        return;
    }

    QDialog::mousePressEvent(event);
}

void ImportFontDialog::setupConnections()
{
    connect(_debounceTimer, &QTimer::timeout, this, &ImportFontDialog::runConversionNow);

    connect(ui->pushButtonLoadFontFile, &QPushButton::clicked, this, &ImportFontDialog::onLoadFontFileClicked);
    connect(ui->pushButtonUseSystemFont, &QPushButton::clicked, this, &ImportFontDialog::clearExternalFont);
    connect(ui->pushButtonCancel, &QPushButton::clicked, this, &ImportFontDialog::reject);
    connect(ui->pushButtonImport, &QPushButton::clicked, this, &ImportFontDialog::onImportClicked);

    connect(ui->comboSystemFont, &QComboBox::currentIndexChanged, this, [this](int) {
        runConversionNow();
    });
    connect(ui->checkBoxMonospacedOnly, &QCheckBox::toggled, this, [this](bool) {
        populateSystemFonts();
        runConversionNow();
    });
    connect(ui->checkBoxBold, &QCheckBox::toggled, this, [this](bool) {
        runConversionNow();
    });
    connect(ui->checkBoxItalic, &QCheckBox::toggled, this, [this](bool) {
        runConversionNow();
    });
    connect(ui->checkBoxAntialias, &QCheckBox::toggled, this, [this](bool) {
        runConversionNow();
    });

    connect(ui->comboPreset, &QComboBox::currentIndexChanged, this, [this](int index) {
        applyPreset(PresetForIndex(index));
    });
    connect(ui->lineEditCharacters, &QLineEdit::textEdited, this, [this](const QString&) {
        {
            const QSignalBlocker block_preset(ui->comboPreset);
            ui->comboPreset->setCurrentIndex(static_cast<int>(vchar64::FontCharacterPreset::kCustom));
        }
        updateDefaultKerningSample(vchar64::FontCharacterPreset::kCustom);
        scheduleConversion();
    });

    connect(ui->spinTileHeight, &QSpinBox::valueChanged, this, [this](int value) {
        ui->labelTileHeightPx->setText(tr("%1 px").arg(value * kCharPixelDimension));
        scheduleConversion();
    });
    connect(ui->checkBoxAutoWidth, &QCheckBox::toggled, this, [this](bool) {
        updateControlStates();
        runConversionNow();
    });
    connect(ui->spinTileWidth, &QSpinBox::valueChanged, this, [this](int value) {
        ui->labelTileWidthPx->setText(tr("%1 px").arg(value * kCharPixelDimension));
        scheduleConversion();
    });
    connect(ui->spinScalePercent, &QSpinBox::valueChanged, this, [this](int) {
        scheduleConversion();
    });
    connect(ui->spinPaddingPx, &QSpinBox::valueChanged, this, [this](int) {
        scheduleConversion();
    });
    connect(ui->comboAlignment, &QComboBox::currentIndexChanged, this, [this](int) {
        runConversionNow();
    });
    connect(ui->comboMapLayout, &QComboBox::currentIndexChanged, this, [this](int) {
        runConversionNow();
    });
    connect(ui->comboKerningAlgorithm, &QComboBox::currentIndexChanged, this, [this](int) {
        runConversionNow();
    });

    connect(ui->comboCharacterMode, &QComboBox::currentIndexChanged, this, [this](int) {
        updateControlStates();
        runConversionNow();
    });
    connect(ui->sliderThreshold, &QSlider::valueChanged, this, [this](int value) {
        ui->labelThresholdValue->setText(QString::number(value));
        scheduleConversion();
    });
    connect(ui->checkBoxForceFit, &QCheckBox::toggled, this, [this](bool) {
        runConversionNow();
    });
    connect(ui->comboGridMode, &QComboBox::currentIndexChanged, this, [this](int) {
        updatePreviewGrid();
    });
    connect(ui->lineEditKerningSample, &QLineEdit::textEdited, this, [this](const QString&) {
        _kerningSampleUserEdited = true;
    });
    connect(ui->lineEditKerningSample, &QLineEdit::textChanged, this, [this](const QString& text) {
        ui->widgetKerningPreview->setSampleText(text);
    });
}

void ImportFontDialog::populateSystemFonts()
{
    const QString previous_family = ui->comboSystemFont->currentText();
    const QStringList all_families = QFontDatabase::families();
    QStringList filtered_families;

    if (ui->checkBoxMonospacedOnly->isChecked()) {
        filtered_families.reserve(all_families.size());
        for (const QString& family : all_families) {
            if (QFontDatabase::isFixedPitch(family)) {
                filtered_families.append(family);
            }
        }
    }
    if (filtered_families.isEmpty()) {
        filtered_families = all_families;
    }

    const QSignalBlocker block_combo(ui->comboSystemFont);
    ui->comboSystemFont->clear();
    ui->comboSystemFont->addItems(filtered_families);

    if (!previous_family.isEmpty()) {
        const int previous_index = ui->comboSystemFont->findText(previous_family);
        if (previous_index >= 0) {
            ui->comboSystemFont->setCurrentIndex(previous_index);
            return;
        }
    }

    const QString default_fixed_family = QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
    const int default_index = ui->comboSystemFont->findText(default_fixed_family);
    if (default_index >= 0) {
        ui->comboSystemFont->setCurrentIndex(default_index);
    } else if (ui->comboSystemFont->count() > 0) {
        ui->comboSystemFont->setCurrentIndex(0);
    }
}

void ImportFontDialog::releaseLoadedFont()
{
    if (_loadedFontId >= 0) {
        QFontDatabase::removeApplicationFont(_loadedFontId);
        _loadedFontId = -1;
    }
}

void ImportFontDialog::clearRasterCache() noexcept
{
    _hasCachedRasterSet = false;
    _cachedRasterKey = { };
    _cachedRasterSet = { };
}

bool ImportFontDialog::loadExternalFontFile(const QString& filepath)
{
    if (filepath.isEmpty()) {
        return false;
    }

    const QFileInfo info(filepath);
    if (!info.exists() || !info.isFile()) {
        _fontLoadError = tr("Font file does not exist: %1").arg(filepath);
        updateStatsDisplay();
        return false;
    }

    const int new_font_id = QFontDatabase::addApplicationFont(filepath);
    if (new_font_id < 0) {
        _fontLoadError = tr("Failed to load font file: %1").arg(info.fileName());
        updateStatsDisplay();
        return false;
    }

    const QStringList families = QFontDatabase::applicationFontFamilies(new_font_id);
    if (families.isEmpty()) {
        QFontDatabase::removeApplicationFont(new_font_id);
        _fontLoadError = tr("No usable font families found in: %1").arg(info.fileName());
        updateStatsDisplay();
        return false;
    }

    releaseLoadedFont();
    clearRasterCache();
    _loadedFontId = new_font_id;
    _externalFontPath = info.absoluteFilePath();
    _externalFontFamily = families.first();
    _fontLoadError.clear();

    ui->labelExternalFontFile->setText(tr("File: %1 (%2)").arg(info.fileName(), _externalFontFamily));
    ui->labelExternalFontFile->setToolTip(_externalFontPath);

    updateControlStates();
    runConversionNow();
    return true;
}

void ImportFontDialog::clearExternalFont()
{
    releaseLoadedFont();
    clearRasterCache();
    _externalFontPath.clear();
    _externalFontFamily.clear();
    _fontLoadError.clear();
    ui->labelExternalFontFile->clear();
    ui->labelExternalFontFile->setToolTip(QString());

    updateControlStates();
    runConversionNow();
}

void ImportFontDialog::applyPreset(vchar64::FontCharacterPreset preset)
{
    if (preset == vchar64::FontCharacterPreset::kCustom) {
        updateDefaultKerningSample(preset);
        return;
    }

    {
        const QSignalBlocker block_chars(ui->lineEditCharacters);
        ui->lineEditCharacters->setText(vchar64::fontPresetCharacters(preset));
    }
    updateDefaultKerningSample(preset);
    runConversionNow();
}

void ImportFontDialog::updateDefaultKerningSample(vchar64::FontCharacterPreset preset)
{
    if (_kerningSampleUserEdited) {
        return;
    }

    const QString default_sample = DefaultKerningSampleForPreset(preset, ui->lineEditCharacters->text());
    {
        const QSignalBlocker block_sample(ui->lineEditKerningSample);
        ui->lineEditKerningSample->setText(default_sample);
    }
    ui->widgetKerningPreview->setSampleText(default_sample);
}

void ImportFontDialog::scheduleConversion()
{
    _debounceTimer->start();
}

void ImportFontDialog::runConversionNow()
{
    _debounceTimer->stop();
    // Clear any prior external font-load error once the user adjusts a control.
    // Failed loadExternalFontFile() calls updateStatsDisplay() directly without entering here.
    _fontLoadError.clear();
    _conversionError.clear();

    const vchar64::FontImportOptions options = buildImportOptions();
    if (options.characters.isEmpty()) {
        clearRasterCache();
        _output = { };
        ui->widgetPreview->clearImage();
        ui->widgetKerningPreview->setState(nullptr);
        updatePreviewGrid();
        updateStatsDisplay();
        return;
    }

    const RasterCacheKey cache_key = buildRasterCacheKey(options);
    const bool cache_hit = _hasCachedRasterSet && (_cachedRasterKey == cache_key);
    vchar64::Result<vchar64::FontImportOutput> conversion = [&]() -> vchar64::Result<vchar64::FontImportOutput> {
        // Show a wait cursor during Force Fit or uncached Stage-1 TrueType shaping.
        const ScopedWaitCursor wait_cursor(
            options.forceFitCharLimit
            || (!cache_hit && options.kerningAlgorithm == vchar64::FontKerningAlgorithm::kTrueType));
        // Reuse Stage 1 bitmaps when only Stage 2 controls (threshold, colors, layout,
        // or Force Fit) changed, and cache new sets only while <= 64 MiB.
        if (cache_hit) {
            return vchar64::convertRasterizedFontToState(_cachedRasterSet, options);
        }

        const QFont active_font = buildActiveFont();
        vchar64::Result<vchar64::RasterizedFontSet> rasterized = vchar64::rasterizeFontGlyphs(active_font, options);
        if (!rasterized.isOk()) {
            clearRasterCache();
            return vchar64::Result<vchar64::FontImportOutput>::err(
                rasterized.error().code,
                rasterized.error().detail);
        }

        vchar64::RasterizedFontSet raster_set = std::move(rasterized).value();
        if (ComputeRasterizedFontBytes(raster_set) <= kMaxCachedRasterBytes) {
            _cachedRasterKey = cache_key;
            _cachedRasterSet = std::move(raster_set);
            _hasCachedRasterSet = true;
            return vchar64::convertRasterizedFontToState(_cachedRasterSet, options);
        }

        clearRasterCache();
        return vchar64::convertRasterizedFontToState(raster_set, options);
    }();

    if (!conversion.isOk()) {
        _output = { };
        _conversionError = conversion.errorMessage();
        ui->widgetPreview->clearImage();
        ui->widgetKerningPreview->setState(nullptr);
        updatePreviewGrid();
        updateStatsDisplay();
        return;
    }

    _output = std::move(conversion).value();

    if (ui->checkBoxAutoWidth->isChecked()) {
        const QSignalBlocker block_width(ui->spinTileWidth);
        const int resolved_width = std::clamp(_output.stats.autoTileWidthChars, 1, State::MAX_TILE_WIDTH);
        ui->spinTileWidth->setValue(resolved_width);
        ui->labelTileWidthPx->setText(tr("%1 px").arg(resolved_width * kCharPixelDimension));
    }

    const QImage preview_image = (_output.state != nullptr)
        ? RenderFontPreviewGrid(*_output.state)
        : QImage { };
    ui->widgetPreview->setDoubleWideMulticolor(false);
    ui->widgetPreview->setSelectionEnabled(false);
    ui->widgetPreview->setImage(preview_image);
    ui->widgetKerningPreview->setSampleText(ui->lineEditKerningSample->text());
    ui->widgetKerningPreview->setState(_output.state.get());
    updatePreviewGrid();
    updateStatsDisplay();
}

void ImportFontDialog::updateControlStates()
{
    const bool has_external_font = !_externalFontPath.isEmpty();
    ui->comboSystemFont->setEnabled(!has_external_font);
    ui->checkBoxMonospacedOnly->setEnabled(!has_external_font);
    ui->widgetExternalFontRow->setVisible(has_external_font);

    const bool auto_width = ui->checkBoxAutoWidth->isChecked();
    ui->spinTileWidth->setEnabled(!auto_width);

    ui->labelTileHeightPx->setText(tr("%1 px").arg(ui->spinTileHeight->value() * kCharPixelDimension));
    ui->labelTileWidthPx->setText(tr("%1 px").arg(ui->spinTileWidth->value() * kCharPixelDimension));
    ui->labelThresholdValue->setText(QString::number(ui->sliderThreshold->value()));

    const State::CharacterMode mode = CharacterModeForIndex(ui->comboCharacterMode->currentIndex());
    const bool is_multicolor = (mode == State::CHARACTER_MODE_MULTICOLOR
        || mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);

    ui->labelMc1->setVisible(is_multicolor);
    ui->labelMc2->setVisible(is_multicolor);
    ui->widgetMc1->setVisible(is_multicolor);
    ui->widgetMc2->setVisible(is_multicolor);
    ui->widgetMc1->setEnabled(is_multicolor);
    ui->widgetMc2->setEnabled(is_multicolor);

    updateSwatchDisplay();
}

void ImportFontDialog::updateSwatchDisplay()
{
    const bool is_text_mc = (CharacterModeForIndex(ui->comboCharacterMode->currentIndex())
        == State::CHARACTER_MODE_MULTICOLOR);
    const uint8_t display_fg = is_text_mc
        ? static_cast<uint8_t>(_foregroundColor & 0x07U)
        : static_cast<uint8_t>(_foregroundColor & 0x0FU);

    ui->widgetBg->setColorIndex(static_cast<int>(_backgroundColor & 0x0FU));
    ui->widgetFg->setColorIndex(static_cast<int>(display_fg));
    ui->widgetMc1->setColorIndex(static_cast<int>(_multicolor1Color & 0x0FU));
    ui->widgetMc2->setColorIndex(static_cast<int>(_multicolor2Color & 0x0FU));

    const QString fg_tooltip = is_text_mc
        ? tr("Foreground color ($D800 Color RAM). Text Multicolor limits foreground colors to 0..7 (colors 8..15 wrap to 0..7).")
        : tr("Foreground color. Click to choose C64 color 0..15.");
    ui->widgetFg->setToolTip(fg_tooltip);
    ui->labelFg->setToolTip(fg_tooltip);
}

void ImportFontDialog::updatePreviewGrid()
{
    const int grid_mode = ui->comboGridMode->currentIndex();
    if (grid_mode == kGridModeOff || _output.state == nullptr) {
        ui->widgetPreview->enableGrid(false);
        return;
    }

    if (grid_mode == kGridModeChar) {
        ui->widgetPreview->setCellPixelSize(QSize(kCharPixelDimension, kCharPixelDimension));
        ui->widgetPreview->enableGrid(true);
        return;
    }

    const QSize tile_chars = _output.stats.tileSizeChars;
    const int tile_w = std::max(1, tile_chars.width());
    const int tile_h = std::max(1, tile_chars.height());
    ui->widgetPreview->setCellPixelSize(QSize(tile_w * kCharPixelDimension, tile_h * kCharPixelDimension));
    ui->widgetPreview->enableGrid(true);
}

void ImportFontDialog::updateStatsDisplay()
{
    const State::CharacterMode mode = CharacterModeForIndex(ui->comboCharacterMode->currentIndex());
    const int char_limit = CharLimitForMode(mode);
    const vchar64::FontKerningAlgorithm kerning_algo = KerningAlgorithmForIndex(
        ui->comboKerningAlgorithm->currentIndex());
    const QString kerning_mode_label = (kerning_algo == vchar64::FontKerningAlgorithm::kTrueType)
        ? tr("TrueType")
        : tr("Optical");

    if (ui->lineEditCharacters->text().isEmpty()) {
        ui->labelTileStats->setText(tr("Tile: - | 0 tiles"));
        ui->labelCharStats->setText(tr("Chars: 0 / %1 (0 merged)").arg(char_limit));
        ui->labelKerningStats->setText(tr("Kerning: 0 glyphs, 0 pairs (%1)").arg(kerning_mode_label));
        if (!_fontLoadError.isEmpty()) {
            ui->labelWarning->setStyleSheet(QStringLiteral("QLabel { color: red; }"));
            ui->labelWarning->setText(_fontLoadError);
        } else {
            ui->labelWarning->setStyleSheet(QStringLiteral("QLabel { color: #b45309; }"));
            ui->labelWarning->setText(tr("Enter at least one character to import."));
        }
        ui->pushButtonImport->setEnabled(false);
        return;
    }

    if (_output.state == nullptr) {
        ui->labelTileStats->setText(tr("Tile: - | 0 tiles"));
        ui->labelCharStats->setText(tr("Chars: 0 / %1 (0 merged)").arg(char_limit));
        ui->labelKerningStats->setText(tr("Kerning: 0 glyphs, 0 pairs (%1)").arg(kerning_mode_label));
        const QString error_text = !_fontLoadError.isEmpty() ? _fontLoadError : _conversionError;
        if (!error_text.isEmpty()) {
            ui->labelWarning->setStyleSheet(QStringLiteral("QLabel { color: red; }"));
            ui->labelWarning->setText(error_text);
        } else {
            ui->labelWarning->setStyleSheet(QString());
            ui->labelWarning->clear();
        }
        ui->pushButtonImport->setEnabled(false);
        return;
    }

    const vchar64::FontImportStats& stats = _output.stats;
    const int tile_w = stats.tileSizeChars.width();
    const int tile_h = stats.tileSizeChars.height();
    ui->labelTileStats->setText(
        tr("Tile: %1x%2 chars (%3x%4 px) | %5 tiles")
            .arg(tile_w)
            .arg(tile_h)
            .arg(tile_w * kCharPixelDimension)
            .arg(tile_h * kCharPixelDimension)
            .arg(stats.glyphCount));

    const int displayed_chars = stats.exceededCharLimit
        ? stats.uniqueCharsBeforeMerge
        : stats.finalCharCount;
    ui->labelCharStats->setText(
        tr("Chars: %1 / %2 (%3 merged)")
            .arg(displayed_chars)
            .arg(stats.charLimit)
            .arg(stats.mergedCharsCount));
    ui->labelKerningStats->setText(
        tr("Kerning: %1 glyphs, %2 pairs (%3)")
            .arg(stats.kerningGlyphCount)
            .arg(stats.kerningPairCount)
            .arg(kerning_mode_label));

    QStringList messages;
    const bool has_error = !_fontLoadError.isEmpty();
    const bool has_warning = stats.exceededCharLimit || (stats.clippedGlyphCount > 0);
    if (has_error) {
        messages.append(_fontLoadError);
    }
    if (stats.exceededCharLimit) {
        messages.append(
            tr("Character limit exceeded (%1 / %2 unique chars). Switch to a Bitmap mode (4,096 chars) or enable Force fit to char limit.")
                .arg(stats.uniqueCharsBeforeMerge)
                .arg(stats.charLimit));
    }
    if (stats.clippedGlyphCount > 0) {
        messages.append(
            tr("%1 glyph(s) clipped at current tile size/scale. Increase Width, reduce Scale, or enable Auto Width.")
                .arg(stats.clippedGlyphCount));
    }
    if (kerning_algo == vchar64::FontKerningAlgorithm::kTrueType && stats.kerningPairCount == 0) {
        messages.append(
            tr("Info: TrueType Native found 0 kerning pairs (this font may lack native kern tables). Switch to Optical (Pixel Silhouette) for automatic contour kerning."));
    }
    if (stats.kerningPairSearchTruncated) {
        const int max_pair_glyphs = (kerning_algo == vchar64::FontKerningAlgorithm::kTrueType)
            ? vchar64::FontKerningTable::kMaxTrueTypePairGlyphs
            : vchar64::FontKerningTable::kMaxOpticalPairGlyphs;
        messages.append(
            tr("Info: Pairwise kerning search was capped at the first %1 non-blank glyphs (all per-glyph widths were computed).")
                .arg(max_pair_glyphs));
    }

    if (!messages.isEmpty()) {
        if (has_error) {
            ui->labelWarning->setStyleSheet(QStringLiteral("QLabel { color: red; }"));
        } else if (has_warning) {
            ui->labelWarning->setStyleSheet(QStringLiteral("QLabel { color: #b45309; }"));
        } else {
            ui->labelWarning->setStyleSheet(QString());
        }
        ui->labelWarning->setText(messages.join(QLatin1Char('\n')));
    } else {
        ui->labelWarning->setStyleSheet(QString());
        ui->labelWarning->clear();
    }

    const bool can_import = !ui->lineEditCharacters->text().isEmpty()
        && _output.state != nullptr
        && !stats.exceededCharLimit;
    ui->pushButtonImport->setEnabled(can_import);
}

void ImportFontDialog::onLoadFontFileClicked()
{
    QString filter = tr("Font files (*.ttf *.otf)");
    const QString initial_dir = !_externalFontPath.isEmpty()
        ? QFileInfo(_externalFontPath).absolutePath()
        : Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Font);

    const QString selected_file = QFileDialog::getOpenFileName(
        this,
        tr("Select Font File"),
        initial_dir,
        tr("Font files (*.ttf *.otf);;All files (*)"),
        &filter);

    if (selected_file.isEmpty()) {
        return;
    }

    if (loadExternalFontFile(selected_file)) {
        const QFileInfo info(selected_file);
        if (!info.absolutePath().isEmpty()) {
            Preferences::getInstance().setLastDirectory(Preferences::FileDialogKind::Font, info.absolutePath());
        }
    }
}

void ImportFontDialog::onImportClicked()
{
    // Flush any pending debounced edit so _output reflects the latest controls.
    if (_debounceTimer->isActive()) {
        runConversionNow();
    }

    if (ui->lineEditCharacters->text().isEmpty()
        || _output.state == nullptr
        || _output.stats.exceededCharLimit) {
        return;
    }

    if (!_externalFontPath.isEmpty()) {
        const QFileInfo info(_externalFontPath);
        if (!info.absolutePath().isEmpty()) {
            Preferences::getInstance().setLastDirectory(Preferences::FileDialogKind::Font, info.absolutePath());
        }
    }

    // Detach the preview widget before transferring ownership of _output.state.
    ui->widgetKerningPreview->setState(nullptr);
    _importedState = std::move(_output.state);
    clearRasterCache();
    accept();
}

QFont ImportFontDialog::buildActiveFont() const
{
    const QString family = !_externalFontFamily.isEmpty()
        ? _externalFontFamily
        : ui->comboSystemFont->currentText();
    QFont font = family.isEmpty() ? QFont() : QFont(family);
    font.setBold(ui->checkBoxBold->isChecked());
    font.setItalic(ui->checkBoxItalic->isChecked());
    return font;
}

vchar64::FontImportOptions ImportFontDialog::buildImportOptions() const
{
    vchar64::FontImportOptions options;
    options.characterMode = CharacterModeForIndex(ui->comboCharacterMode->currentIndex());
    options.characters = ui->lineEditCharacters->text();
    options.tileHeightChars = ui->spinTileHeight->value();
    options.autoTileWidth = ui->checkBoxAutoWidth->isChecked();
    options.manualTileWidthChars = ui->spinTileWidth->value();
    options.fontScalePercent = ui->spinScalePercent->value();
    options.paddingPx = ui->spinPaddingPx->value();
    options.alignment = AlignmentForIndex(ui->comboAlignment->currentIndex());
    options.mapLayout = MapLayoutForIndex(ui->comboMapLayout->currentIndex());
    options.kerningAlgorithm = KerningAlgorithmForIndex(ui->comboKerningAlgorithm->currentIndex());
    options.antialias = ui->checkBoxAntialias->isChecked();
    options.threshold = ui->sliderThreshold->value();
    options.forceFitCharLimit = ui->checkBoxForceFit->isChecked();
    options.backgroundColor = static_cast<uint8_t>(_backgroundColor & 0x0FU);
    options.foregroundColor = (options.characterMode == State::CHARACTER_MODE_MULTICOLOR)
        ? static_cast<uint8_t>(_foregroundColor & 0x07U)
        : static_cast<uint8_t>(_foregroundColor & 0x0FU);
    options.multicolor1Color = static_cast<uint8_t>(_multicolor1Color & 0x0FU);
    options.multicolor2Color = static_cast<uint8_t>(_multicolor2Color & 0x0FU);
    return options;
}

ImportFontDialog::RasterCacheKey ImportFontDialog::buildRasterCacheKey(
    const vchar64::FontImportOptions& options) const
{
    RasterCacheKey key;
    key.fontFamily = !_externalFontFamily.isEmpty()
        ? _externalFontFamily
        : ui->comboSystemFont->currentText();
    key.externalFontPath = _externalFontPath;
    key.loadedFontId = _loadedFontId;
    key.bold = ui->checkBoxBold->isChecked();
    key.italic = ui->checkBoxItalic->isChecked();
    key.antialias = options.antialias;
    key.isMulticolor = (options.characterMode == State::CHARACTER_MODE_MULTICOLOR
        || options.characterMode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    // Stage 1 caps glyph count at State::maxAllowedTiles(characterMode) (1,024 Text
    // vs 4,096 Bitmap). Differentiate on that limit only when characters exceed 1,024.
    key.glyphLimitBucket = (options.characters.size() > State::kMaxArbitraryTiles)
        ? State::maxAllowedTiles(options.characterMode)
        : 0;
    key.tileHeightChars = options.tileHeightChars;
    key.autoTileWidth = options.autoTileWidth;
    key.manualTileWidthChars = options.autoTileWidth ? 0 : options.manualTileWidthChars;
    key.fontScalePercent = options.fontScalePercent;
    key.paddingPx = options.paddingPx;
    key.alignment = options.alignment;
    key.kerningAlgorithm = options.kerningAlgorithm;
    key.characters = options.characters;
    return key;
}
