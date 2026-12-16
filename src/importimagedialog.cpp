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

// Interactive modal PNG/BMP/JPG/GIF/WEBP image-to-charset/tilemap converter dialog.
//
// Hosts synchronized dual ImportImagePreviewWidget panes (Pass 0 adjusted source
// vs. DocumentImageRenderer::renderMap()), 40ms debounced slider controls,
// VIC-II/foreground/tile/scale/dither/register selectors, and gated lossy
// deduplication limits backed by headless vchar64::ImageConverter.

#include "importimagedialog.h"
#include "ui_importimagedialog.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

#include <QBoxLayout>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImage>
#include <QImageReader>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMouseEvent>
#include <QObject>
#include <QPoint>
#include <QPushButton>
#include <QRect>
#include <QSignalBlocker>
#include <QSize>
#include <QSlider>
#include <QSpinBox>
#include <QString>
#include <QTimer>
#include <QWidget>

#include "colorrectwidget.h"
#include "core/documentimagerenderer.h"
#include "core/imageconverter.h"
#include "core/result.h"
#include "importimagepreviewwidget.h"
#include "preferences.h"
#include "selectcolordialog.h"
#include "state.h"

namespace {

constexpr int kConversionDebounceMs = 40;
constexpr int kCharPixelDimension = 8;
constexpr int kDefaultBitmapMaxChars = 1000;

// Maps UI combo box indices onto domain enums.
[[nodiscard]] State::CharacterMode CharacterModeForIndex(int index) noexcept
{
    switch (index) {
    case 0:
        return State::CHARACTER_MODE_HIRES;
    case 2:
        return State::CHARACTER_MODE_EXTENDED_COLOR;
    case 3:
        return State::CHARACTER_MODE_BITMAP_HIRES;
    case 4:
        return State::CHARACTER_MODE_BITMAP_MULTICOLOR;
    default:
        return State::CHARACTER_MODE_MULTICOLOR;
    }
}

[[nodiscard]] State::ForegroundColorMode ForegroundModeForIndex(int index) noexcept
{
    switch (index) {
    case 1:
        return State::FOREGROUND_COLOR_PER_TILE;
    case 2:
        return State::FOREGROUND_COLOR_GLOBAL;
    default:
        return State::FOREGROUND_COLOR_PER_CHAR;
    }
}

[[nodiscard]] vchar64::ImageScaleMode ScaleModeForIndex(int index) noexcept
{
    switch (index) {
    case 0:
        return vchar64::ImageScaleMode::kOriginal;
    case 2:
        return vchar64::ImageScaleMode::kCustomChars;
    default:
        return vchar64::ImageScaleMode::kFitC64Screen;
    }
}

[[nodiscard]] vchar64::ImageDitherMode DitherModeForIndex(int index) noexcept
{
    switch (index) {
    case 1:
        return vchar64::ImageDitherMode::kFloydSteinberg;
    case 2:
        return vchar64::ImageDitherMode::kBayer2x2;
    case 3:
        return vchar64::ImageDitherMode::kBayer4x4;
    default:
        return vchar64::ImageDitherMode::kNone;
    }
}

[[nodiscard]] vchar64::ColorDistanceMetric ColorMetricForIndex(int index) noexcept
{
    switch (index) {
    case 1:
        return vchar64::ColorDistanceMetric::kWeightedRgb;
    case 2:
        return vchar64::ColorDistanceMetric::kLuminance;
    default:
        return vchar64::ColorDistanceMetric::kPerceptualLab;
    }
}

[[nodiscard]] vchar64::RegisterSelectionMode RegisterModeForIndex(int index) noexcept
{
    switch (index) {
    case 1:
        return vchar64::RegisterSelectionMode::kAutoMostUsedHigh;
    case 2:
        return vchar64::RegisterSelectionMode::kManual;
    default:
        return vchar64::RegisterSelectionMode::kAutoMostUsed;
    }
}

// Returns the maximum physical glyph budget for a VIC-II character mode
// (64 in ECM, 4,096 in Bitmap modes, 256 in Text Hi-Res/Multicolor).
[[nodiscard]] int MaxCharsForMode(State::CharacterMode char_mode) noexcept
{
    if (char_mode == State::CHARACTER_MODE_EXTENDED_COLOR) {
        return State::ECM_CHAR_COUNT;
    }
    if (State::isBitmapMode(char_mode)) {
        return State::kMaxBitmapChars;
    }
    return 256;
}

// Links an integer QSlider and QSpinBox bidirectionally with signal blockers and
// invokes `on_changed()` whenever either control is edited by the user.
template <typename Callback>
void BindIntSliderAndSpinBox(
    QObject* context,
    QSlider* slider,
    QSpinBox* spin_box,
    Callback on_changed)
{
    QObject::connect(slider, &QSlider::valueChanged, context, [spin_box, on_changed](int value) {
        {
            const QSignalBlocker block_spin(spin_box);
            spin_box->setValue(value);
        }
        on_changed();
    });
    QObject::connect(spin_box, &QSpinBox::valueChanged, context, [slider, on_changed](int value) {
        {
            const QSignalBlocker block_slider(slider);
            slider->setValue(value);
        }
        on_changed();
    });
}

} // namespace

ImportImageDialog::ImportImageDialog(QWidget* parent)
    : QDialog(parent)
    , ui(std::make_unique<Ui::ImportImageDialog>())
    , _debounceTimer(new QTimer(this))
{
    ui->setupUi(this);

    ui->spinTileWidth->setMaximum(State::MAX_TILE_WIDTH);
    ui->spinTileHeight->setMaximum(State::MAX_TILE_HEIGHT);

    {
        // Set initial combo defaults without triggering redundant conversions before connections exist.
        const QSignalBlocker block_char_mode(ui->comboCharacterMode);
        const QSignalBlocker block_fg_mode(ui->comboForegroundMode);
        const QSignalBlocker block_scale_mode(ui->comboScaleMode);
        ui->comboCharacterMode->setCurrentIndex(1);
        ui->comboForegroundMode->setCurrentIndex(0);
        ui->comboScaleMode->setCurrentIndex(1);
    }

    ui->widgetSource->setSelectionEnabled(true);
    ui->widgetConverted->setSelectionEnabled(false);

    ui->widgetAlphaMatte->setInteractive(true);
    ui->widgetD021->setInteractive(true);
    ui->widgetD022->setInteractive(true);
    ui->widgetD023->setInteractive(true);
    ui->widgetD024->setInteractive(true);
    ui->widgetGlobalFg->setInteractive(true);

    const QString last_directory = Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Image);
    ui->lineEditFilename->setText(last_directory);

    _debounceTimer->setSingleShot(true);
    _debounceTimer->setInterval(kConversionDebounceMs);

    if (QLayout* const mode_layout = ui->comboCharacterMode->parentWidget() != nullptr
            ? ui->comboCharacterMode->parentWidget()->layout()
            : nullptr) {
        QHBoxLayout* const petscii_row = new QHBoxLayout();
        _petsciiCheck = new QCheckBox(tr("PETSCII ROM Mode (fixed C64 charset)"), this);
        _petsciiCaseCombo = new QComboBox(this);
        _petsciiCaseCombo->addItem(tr("Upper / Graphics"), false);
        _petsciiCaseCombo->addItem(tr("Lower / Upper"), true);
        _petsciiCaseCombo->setEnabled(false);
        petscii_row->addWidget(_petsciiCheck);
        petscii_row->addWidget(_petsciiCaseCombo);
        if (QBoxLayout* const box = qobject_cast<QBoxLayout*>(mode_layout)) {
            box->addLayout(petscii_row);
        } else {
            QWidget* const holder = new QWidget(this);
            holder->setLayout(petscii_row);
            mode_layout->addWidget(holder);
        }
        connect(_petsciiCheck, &QCheckBox::toggled, this, [this](bool checked) {
            _petsciiCaseCombo->setEnabled(checked);
            runConversionNow();
        });
        connect(_petsciiCaseCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
            runConversionNow();
        });
    }

    setupConnections();
    updateControlStates();
    updateSwatchDisplay();
    updateSelectionLabel();
    updateStatsDisplay();
}

ImportImageDialog::~ImportImageDialog() = default;

const QString& ImportImageDialog::getFilepath() const noexcept
{
    return _filepath;
}

void ImportImageDialog::setFilepath(const QString& filepath)
{
    if (filepath.isEmpty() || filepath == _filepath) {
        return;
    }
    loadImageFile(filepath);
}

std::unique_ptr<State> ImportImageDialog::takeImportedState() noexcept
{
    return std::move(_importedState);
}

void ImportImageDialog::done(int result)
{
    if (_debounceTimer != nullptr) {
        _debounceTimer->stop();
    }
    QDialog::done(result);
}

void ImportImageDialog::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) {
        QDialog::mousePressEvent(event);
        return;
    }

    if (ui->widgetAlphaMatte->isEnabled()) {
        const QPoint local_pos = ui->widgetAlphaMatte->mapFrom(this, event->pos());
        if (ui->widgetAlphaMatte->rect().contains(local_pos)) {
            const uint8_t previous_color = _alphaMatteColor;
            const SelectColorDialog::LivePickResult pick = SelectColorDialog::pickLiveColor(
                this,
                previous_color,
                false,
                [this](uint8_t color_index) {
                    _alphaMatteColor = color_index;
                    updateSwatchDisplay();
                    runConversionNow();
                });

            if (pick.accepted) {
                _alphaMatteColor = pick.color;
            } else {
                _alphaMatteColor = previous_color;
                if (pick.previewChanged) {
                    updateSwatchDisplay();
                    runConversionNow();
                }
            }
            event->accept();
            return;
        }
    }

    const bool is_text_multicolor = (CharacterModeForIndex(ui->comboCharacterMode->currentIndex())
        == State::CHARACTER_MODE_MULTICOLOR);
    const std::array<ColorRectWidget*, 5> register_swatches = {
        ui->widgetD021,
        ui->widgetD022,
        ui->widgetD023,
        ui->widgetD024,
        ui->widgetGlobalFg,
    };

    for (size_t swatch_index = 0U; swatch_index < register_swatches.size(); ++swatch_index) {
        ColorRectWidget* const widget = register_swatches[swatch_index];
        const QPoint local_pos = widget->mapFrom(this, event->pos());
        if (!widget->isEnabled() || !widget->rect().contains(local_pos)) {
            continue;
        }

        // Switch to Manual register mode during picking so live preview reflects the chosen swatch;
        // canceling restores both the prior color and prior register selection mode.
        const int previous_register_index = ui->comboRegisterMode->currentIndex();
        const bool mask_text_multicolor_foreground = (swatch_index == 4U) && is_text_multicolor;
        uint8_t& target_color = (swatch_index < 4U)
            ? _manualBgColors[swatch_index]
            : _manualGlobalFg;
        const uint8_t previous_color = target_color;

        {
            const QSignalBlocker block_register_mode(ui->comboRegisterMode);
            ui->comboRegisterMode->setCurrentIndex(2);
        }

        const SelectColorDialog::LivePickResult pick = SelectColorDialog::pickLiveColor(
            this,
            previous_color,
            mask_text_multicolor_foreground,
            [this, &target_color](uint8_t color_index) {
                target_color = color_index;
                updateSwatchDisplay();
                runConversionNow();
            });

        if (pick.accepted) {
            target_color = pick.color;
            if (!pick.previewChanged && previous_register_index != 2) {
                updateSwatchDisplay();
                runConversionNow();
            }
        } else {
            target_color = previous_color;
            {
                const QSignalBlocker block_register_mode(ui->comboRegisterMode);
                ui->comboRegisterMode->setCurrentIndex(previous_register_index);
            }
            if (pick.previewChanged) {
                updateSwatchDisplay();
                runConversionNow();
            }
        }

        event->accept();
        return;
    }

    QDialog::mousePressEvent(event);
}

void ImportImageDialog::setupConnections()
{
    connect(_debounceTimer, &QTimer::timeout, this, &ImportImageDialog::runConversionNow);

    connect(ui->pushButtonBrowse, &QPushButton::clicked, this, &ImportImageDialog::onBrowseClicked);
    connect(ui->lineEditFilename, &QLineEdit::editingFinished, this, &ImportImageDialog::onFilenameEditingFinished);
    connect(ui->pushButtonCancel, &QPushButton::clicked, this, &ImportImageDialog::reject);
    connect(ui->pushButtonImport, &QPushButton::clicked, this, &ImportImageDialog::onImportClicked);

    connect(ui->checkBoxGrid, &QCheckBox::toggled, this, [this](bool checked) {
        ui->widgetSource->enableGrid(checked);
        ui->widgetConverted->enableGrid(checked);
    });
    connect(ui->pushButtonClearSelection, &QPushButton::clicked, this, [this]() {
        ui->widgetSource->clearSelection();
    });
    connect(
        ui->widgetSource,
        &ImportImagePreviewWidget::selectedRegionUpdated,
        this,
        [this](const QRect& region) {
            _selectedCharRegion = region;
            updateSelectionLabel();
            updateControlStates();
            runConversionNow();
        });

    // Slider and spinbox changes debounce for 40ms; discrete combo/checkbox edits run immediately.
    connect(ui->comboCharacterMode, &QComboBox::currentIndexChanged, this, [this](int) {
        runConversionNow();
    });
    connect(ui->comboForegroundMode, &QComboBox::currentIndexChanged, this, [this](int) {
        runConversionNow();
    });
    connect(ui->spinTileWidth, &QSpinBox::valueChanged, this, [this](int) {
        runConversionNow();
    });
    connect(ui->spinTileHeight, &QSpinBox::valueChanged, this, [this](int) {
        runConversionNow();
    });
    connect(ui->comboScaleMode, &QComboBox::currentIndexChanged, this, [this](int) {
        _selectedCharRegion = QRect();
        ui->widgetSource->setSelectedRegion(QRect());
        updateSelectionLabel();
        runConversionNow();
    });
    connect(ui->spinCustomCharsW, &QSpinBox::valueChanged, this, [this](int) {
        scheduleConversion();
    });
    connect(ui->spinCustomCharsH, &QSpinBox::valueChanged, this, [this](int) {
        scheduleConversion();
    });
    connect(ui->checkBoxSmoothScaling, &QCheckBox::toggled, this, [this](bool) {
        runConversionNow();
    });
    connect(ui->checkBoxDoubleWideMc, &QCheckBox::toggled, this, [this](bool) {
        _selectedCharRegion = QRect();
        ui->widgetSource->setSelectedRegion(QRect());
        updateSelectionLabel();
        runConversionNow();
    });

    const auto schedule_conversion = [this]() { scheduleConversion(); };
    BindIntSliderAndSpinBox(this, ui->sliderBrightness, ui->spinBrightness, schedule_conversion);
    BindIntSliderAndSpinBox(this, ui->sliderContrast, ui->spinContrast, schedule_conversion);
    BindIntSliderAndSpinBox(this, ui->sliderSaturation, ui->spinSaturation, schedule_conversion);

    connect(ui->sliderGamma, &QSlider::valueChanged, this, [this](int value) {
        {
            const QSignalBlocker block_spin(ui->doubleSpinGamma);
            ui->doubleSpinGamma->setValue(static_cast<double>(value) / 100.0);
        }
        scheduleConversion();
    });
    connect(ui->doubleSpinGamma, &QDoubleSpinBox::valueChanged, this, [this](double value) {
        {
            const QSignalBlocker block_slider(ui->sliderGamma);
            ui->sliderGamma->setValue(static_cast<int>(std::lround(value * 100.0)));
        }
        scheduleConversion();
    });

    connect(ui->pushButtonResetColor, &QPushButton::clicked, this, &ImportImageDialog::resetColorAdjustments);

    connect(ui->comboDitherMode, &QComboBox::currentIndexChanged, this, [this](int) {
        runConversionNow();
    });
    BindIntSliderAndSpinBox(this, ui->sliderDitherStrength, ui->spinDitherStrength, schedule_conversion);
    connect(ui->comboColorMetric, &QComboBox::currentIndexChanged, this, [this](int) {
        runConversionNow();
    });
    connect(ui->comboRegisterMode, &QComboBox::currentIndexChanged, this, [this](int) {
        runConversionNow();
    });

    connect(ui->checkBoxDedupChars, &QCheckBox::toggled, this, [this](bool) {
        runConversionNow();
    });
    connect(ui->checkBoxForceFitChars, &QCheckBox::toggled, this, [this](bool) {
        runConversionNow();
    });
    connect(ui->spinMaxChars, &QSpinBox::valueChanged, this, [this](int) {
        scheduleConversion();
    });
    connect(ui->checkBoxDedupTiles, &QCheckBox::toggled, this, [this](bool) {
        runConversionNow();
    });
    connect(ui->checkBoxForceFitTiles, &QCheckBox::toggled, this, [this](bool) {
        runConversionNow();
    });
}

void ImportImageDialog::loadImageFile(const QString& filepath)
{
    _filepath = filepath;
    {
        const QSignalBlocker block_edit(ui->lineEditFilename);
        ui->lineEditFilename->setText(filepath);
    }

    _selectedCharRegion = QRect();
    {
        const QSignalBlocker block_preview(ui->widgetSource);
        ui->widgetSource->setSelectedRegion(QRect());
    }
    updateSelectionLabel();

    const QFileInfo info(filepath);
    if (!info.exists() || !info.isFile()) {
        _sourceImage = QImage();
        _imageLoaded = false;
        _output = { };
        ui->widgetSource->clearImage();
        ui->widgetConverted->clearImage();
        updateControlStates();
        updateStatsDisplay();
        if (!filepath.isEmpty()) {
            ui->labelWarning->setStyleSheet(QStringLiteral("QLabel { color: red; }"));
            ui->labelWarning->setText(tr("File does not exist."));
        } else {
            ui->labelWarning->setStyleSheet(QString());
            ui->labelWarning->setText(QString());
        }
        return;
    }

    // Apply EXIF orientation metadata automatically when loading JPEG/PNG/WEBP sources.
    QImageReader reader(filepath);
    reader.setAutoTransform(true);
    const QImage loaded = reader.read();
    if (loaded.isNull()) {
        _sourceImage = QImage();
        _imageLoaded = false;
        _output = { };
        ui->widgetSource->clearImage();
        ui->widgetConverted->clearImage();
        updateControlStates();
        updateStatsDisplay();
        ui->labelWarning->setStyleSheet(QStringLiteral("QLabel { color: red; }"));
        ui->labelWarning->setText(tr("Failed to load image: %1").arg(reader.errorString()));
        return;
    }

    _sourceImage = loaded;
    _imageLoaded = true;
    runConversionNow();
}

void ImportImageDialog::scheduleConversion()
{
    _debounceTimer->start();
}

void ImportImageDialog::runConversionNow()
{
    _debounceTimer->stop();
    updateControlStates();

    if (!_imageLoaded || _sourceImage.isNull()) {
        ui->widgetSource->clearImage();
        ui->widgetConverted->clearImage();
        _output = { };
        updateStatsDisplay();
        return;
    }

    vchar64::ImageConversionOptions options = buildConversionOptions();

    ui->widgetSource->setDoubleWideMulticolor(!options.petsciiMode && options.doubleWideSourcePixels);
    ui->widgetSource->setCellPixelSize(QSize(kCharPixelDimension, kCharPixelDimension));
    const vchar64::Result<QImage> source_preview = vchar64::prepareSourcePreviewImage(_sourceImage, options);
    if (!source_preview.isOk()) {
        _output = { };
        ui->widgetSource->clearImage();
        ui->widgetConverted->clearImage();
        updateStatsDisplay();
        ui->labelWarning->setStyleSheet(QStringLiteral("QLabel { color: red; }"));
        ui->labelWarning->setText(source_preview.error().detail);
        return;
    }

    ui->widgetSource->setImage(source_preview.value());
    if (!_selectedCharRegion.isEmpty() && ui->widgetSource->selectedRegion() != _selectedCharRegion) {
        _selectedCharRegion = ui->widgetSource->selectedRegion();
        options.sourceCharRegion = _selectedCharRegion;
        updateSelectionLabel();
        updateControlStates();
    }

    // Reuse the already composited, scaled, and color-adjusted preview canvas so
    // large sources are not processed through Pass 0 twice per update.
    // Leave State::_loadedFilename empty so Save As and session restore never target a raster image.
    vchar64::ImageConversionOptions canvas_options = options;
    canvas_options.scaleMode = vchar64::ImageScaleMode::kOriginal;
    canvas_options.adjustments = { };
    vchar64::Result<vchar64::ImageConversionOutput> conversion = vchar64::convertImageToState(
        source_preview.value(),
        canvas_options,
        QString());
    if (!conversion.isOk()) {
        _output = { };
        ui->widgetConverted->clearImage();
        updateStatsDisplay();
        ui->labelWarning->setStyleSheet(QStringLiteral("QLabel { color: red; }"));
        ui->labelWarning->setText(conversion.error().detail);
        return;
    }

    _output = std::move(conversion).value();
    // Mirror auto-selected registers back into manual swatches so switching to Manual starts from them.
    if (options.registerMode != vchar64::RegisterSelectionMode::kManual) {
        _manualBgColors = _output.stats.resolvedBgColors;
        _manualGlobalFg = (!options.petsciiMode && options.characterMode == State::CHARACTER_MODE_MULTICOLOR)
            ? static_cast<uint8_t>(_output.stats.resolvedGlobalForeground & 0x07U)
            : static_cast<uint8_t>(_output.stats.resolvedGlobalForeground & 0x0FU);
    }

    updateSwatchDisplay();

    const QImage map_preview = DocumentImageRenderer::renderMap(*_output.state, 0, false);
    const QSize effective_tile_size = options.petsciiMode ? QSize(1, 1) : options.tileSize;
    ui->widgetConverted->setDoubleWideMulticolor(false);
    ui->widgetConverted->setCellPixelSize(QSize(
        effective_tile_size.width() * kCharPixelDimension,
        effective_tile_size.height() * kCharPixelDimension));
    ui->widgetConverted->setImage(map_preview);

    updateStatsDisplay();
}

void ImportImageDialog::updateControlStates()
{
    const bool is_petscii = (_petsciiCheck != nullptr) && _petsciiCheck->isChecked();
    const State::CharacterMode char_mode = CharacterModeForIndex(ui->comboCharacterMode->currentIndex());
    const State::ForegroundColorMode foreground_mode = ForegroundModeForIndex(ui->comboForegroundMode->currentIndex());
    const vchar64::ImageScaleMode scale_mode = ScaleModeForIndex(ui->comboScaleMode->currentIndex());
    const vchar64::ImageDitherMode dither_mode = DitherModeForIndex(ui->comboDitherMode->currentIndex());

    const bool is_text_multicolor = (char_mode == State::CHARACTER_MODE_MULTICOLOR);
    const bool is_ecm = (char_mode == State::CHARACTER_MODE_EXTENDED_COLOR);
    const bool is_bitmap_hires = (char_mode == State::CHARACTER_MODE_BITMAP_HIRES);
    const bool is_bitmap_multicolor = (char_mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    const bool is_bitmap = is_bitmap_hires || is_bitmap_multicolor;
    const bool is_multicolor_geometry = is_text_multicolor || is_bitmap_multicolor;
    const bool is_global_foreground = (foreground_mode == State::FOREGROUND_COLOR_GLOBAL);

    if (_petsciiCaseCombo != nullptr) {
        _petsciiCaseCombo->setEnabled(is_petscii);
    }
    ui->comboCharacterMode->setEnabled(!is_petscii);
    ui->comboForegroundMode->setEnabled(!is_petscii);
    ui->spinTileWidth->setEnabled(!is_petscii);
    ui->spinTileHeight->setEnabled(!is_petscii);

    ui->spinCustomCharsW->setEnabled(scale_mode == vchar64::ImageScaleMode::kCustomChars);
    ui->spinCustomCharsH->setEnabled(scale_mode == vchar64::ImageScaleMode::kCustomChars);
    ui->checkBoxDoubleWideMc->setEnabled(
        !is_petscii && is_multicolor_geometry && scale_mode == vchar64::ImageScaleMode::kOriginal);

    ui->comboDitherMode->setEnabled(!is_petscii);
    const bool dither_enabled = !is_petscii && (dither_mode != vchar64::ImageDitherMode::kNone);
    ui->sliderDitherStrength->setEnabled(dither_enabled);
    ui->spinDitherStrength->setEnabled(dither_enabled);

    ui->widgetD021->setEnabled(is_petscii || !is_bitmap_hires);
    ui->widgetD022->setEnabled(!is_petscii && (is_text_multicolor || is_ecm || (is_bitmap && is_global_foreground)));
    ui->widgetD023->setEnabled(!is_petscii && (is_text_multicolor || is_ecm || (is_bitmap && is_global_foreground)));
    ui->widgetD024->setEnabled(!is_petscii && is_ecm);
    ui->widgetGlobalFg->setEnabled(!is_petscii && is_global_foreground && !is_bitmap_hires);
    ui->widgetAlphaMatte->setEnabled(true);

    // Update spinMaxChars ceiling (64 in ECM, 4,096 in Bitmap, 256 in Text HR/MC).
    // Entering a Bitmap mode from <= 256 defaults to 1,000 (full 40x25 C64 bitmap screen).
    const int new_max_chars = MaxCharsForMode(char_mode);
    if (ui->spinMaxChars->maximum() != new_max_chars) {
        const QSignalBlocker block_max(ui->spinMaxChars);
        const int previous_max = ui->spinMaxChars->maximum();
        const int previous_value = ui->spinMaxChars->value();
        const bool was_at_max = (previous_value == previous_max);
        ui->spinMaxChars->setMaximum(new_max_chars);
        if (is_bitmap && previous_value <= 256) {
            ui->spinMaxChars->setValue(kDefaultBitmapMaxChars);
        } else if (was_at_max) {
            ui->spinMaxChars->setValue(new_max_chars);
        }
    }

    ui->checkBoxDedupChars->setEnabled(!is_petscii);
    const bool dedup_chars = !is_petscii && ui->checkBoxDedupChars->isChecked();
    ui->checkBoxForceFitChars->setEnabled(dedup_chars);
    ui->spinMaxChars->setEnabled(dedup_chars);

    ui->checkBoxDedupTiles->setEnabled(!is_petscii);
    const bool dedup_tiles = !is_petscii && ui->checkBoxDedupTiles->isChecked();
    ui->checkBoxForceFitTiles->setEnabled(dedup_tiles);
    ui->checkBoxForceFitTiles->setText(
        tr("Force fit <= %1 tiles").arg(State::maxAllowedTiles(char_mode)));

    ui->pushButtonClearSelection->setEnabled(!_selectedCharRegion.isEmpty());
    updateSwatchDisplay();
}

void ImportImageDialog::updateSwatchDisplay()
{
    const bool is_text_multicolor = (CharacterModeForIndex(ui->comboCharacterMode->currentIndex())
        == State::CHARACTER_MODE_MULTICOLOR);
    const bool use_resolved = (_imageLoaded
        && _output.state != nullptr
        && RegisterModeForIndex(ui->comboRegisterMode->currentIndex()) != vchar64::RegisterSelectionMode::kManual);

    const std::array<uint8_t, 4>& background_colors = use_resolved
        ? _output.stats.resolvedBgColors
        : _manualBgColors;
    const uint8_t raw_global_foreground = use_resolved
        ? _output.stats.resolvedGlobalForeground
        : _manualGlobalFg;
    const uint8_t display_global_foreground = is_text_multicolor
        ? static_cast<uint8_t>(raw_global_foreground & 0x07U)
        : static_cast<uint8_t>(raw_global_foreground & 0x0FU);

    ui->widgetD021->setColorIndex(static_cast<int>(background_colors[0] & 0x0FU));
    ui->widgetD022->setColorIndex(static_cast<int>(background_colors[1] & 0x0FU));
    ui->widgetD023->setColorIndex(static_cast<int>(background_colors[2] & 0x0FU));
    ui->widgetD024->setColorIndex(static_cast<int>(background_colors[3] & 0x0FU));
    ui->widgetGlobalFg->setColorIndex(static_cast<int>(display_global_foreground & 0x0FU));
    ui->widgetAlphaMatte->setColorIndex(static_cast<int>(_alphaMatteColor & 0x0FU));
}

void ImportImageDialog::updateStatsDisplay()
{
    const State::CharacterMode char_mode = CharacterModeForIndex(ui->comboCharacterMode->currentIndex());
    const int fallback_limit = std::clamp(
        ui->spinMaxChars->value(),
        1,
        MaxCharsForMode(char_mode));
    const int max_tiles = State::maxAllowedTiles(char_mode);

    if (!_imageLoaded || _output.state == nullptr) {
        ui->labelCharStats->setText(tr("Chars: 0 / %1 (0 merged)").arg(fallback_limit));
        ui->labelTileStats->setText(tr("Tiles: 0 / %1 (0 merged)").arg(max_tiles));
        ui->labelWarning->setStyleSheet(QString());
        ui->labelWarning->setText(QString());
        ui->pushButtonImport->setEnabled(false);
        return;
    }

    const vchar64::ImageConversionStats& stats = _output.stats;
    ui->labelCharStats->setText(
        tr("Chars: %1 / %2 (%3 merged)")
            .arg(stats.finalCharCount)
            .arg(stats.charLimit)
            .arg(stats.mergedCharsCount));
    ui->labelTileStats->setText(
        tr("Tiles: %1 / %2 (%3 merged)")
            .arg(stats.finalTileCount)
            .arg(max_tiles)
            .arg(stats.mergedTilesCount));

    if (stats.exceededCharLimit || stats.exceededTileLimit) {
        ui->labelWarning->setStyleSheet(QStringLiteral("QLabel { color: red; }"));
        if (stats.exceededCharLimit && stats.exceededTileLimit) {
            ui->labelWarning->setText(
                tr("Exceeded character (%1 / %2) and tile (%3 / %4) limits. Enable Force fit or crop a smaller region.")
                    .arg(stats.uniqueCharsBeforeMerge)
                    .arg(stats.charLimit)
                    .arg(stats.uniqueTilesBeforeMerge)
                    .arg(max_tiles));
        } else if (stats.exceededCharLimit) {
            ui->labelWarning->setText(
                tr("Exceeded character limit (%1 / %2). Enable Force fit <= Limit or crop a smaller region.")
                    .arg(stats.uniqueCharsBeforeMerge)
                    .arg(stats.charLimit));
        } else {
            ui->labelWarning->setText(
                tr("Exceeded tile limit (%1 / %2). Enable Force fit tiles or crop a smaller region.")
                    .arg(stats.uniqueTilesBeforeMerge)
                    .arg(max_tiles));
        }
        ui->pushButtonImport->setEnabled(false);
        return;
    }

    ui->labelWarning->setStyleSheet(QString());
    ui->labelWarning->setText(QString());
    ui->pushButtonImport->setEnabled(true);
}

void ImportImageDialog::updateSelectionLabel()
{
    if (_selectedCharRegion.isEmpty()) {
        ui->labelSelectionInfo->setText(tr("Selection: Full canvas"));
        return;
    }

    ui->labelSelectionInfo->setText(
        tr("Selection: %1x%2 chars at (%3, %4)")
            .arg(_selectedCharRegion.width())
            .arg(_selectedCharRegion.height())
            .arg(_selectedCharRegion.x())
            .arg(_selectedCharRegion.y()));
}

void ImportImageDialog::resetColorAdjustments()
{
    {
        const QSignalBlocker block_brightness_slider(ui->sliderBrightness);
        const QSignalBlocker block_brightness_spin(ui->spinBrightness);
        const QSignalBlocker block_contrast_slider(ui->sliderContrast);
        const QSignalBlocker block_contrast_spin(ui->spinContrast);
        const QSignalBlocker block_saturation_slider(ui->sliderSaturation);
        const QSignalBlocker block_saturation_spin(ui->spinSaturation);
        const QSignalBlocker block_gamma_slider(ui->sliderGamma);
        const QSignalBlocker block_gamma_spin(ui->doubleSpinGamma);

        ui->sliderBrightness->setValue(0);
        ui->spinBrightness->setValue(0);
        ui->sliderContrast->setValue(0);
        ui->spinContrast->setValue(0);
        ui->sliderSaturation->setValue(0);
        ui->spinSaturation->setValue(0);
        ui->sliderGamma->setValue(100);
        ui->doubleSpinGamma->setValue(1.0);
    }
    runConversionNow();
}

void ImportImageDialog::onBrowseClicked()
{
    QString filter = tr("Image files (*.png *.bmp *.jpg *.jpeg *.gif *.webp)");
    const QString initial_path = ui->lineEditFilename->text().isEmpty()
        ? Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Image)
        : ui->lineEditFilename->text();

    const QString selected_file = QFileDialog::getOpenFileName(
        this,
        tr("Select Image File"),
        initial_path,
        tr("Image files (*.png *.bmp *.jpg *.jpeg *.gif *.webp);;All files (*)"),
        &filter);

    if (!selected_file.isEmpty()) {
        loadImageFile(selected_file);
    }
}

void ImportImageDialog::onFilenameEditingFinished()
{
    const QString typed_path = ui->lineEditFilename->text().trimmed();
    if (typed_path.isEmpty() || typed_path == _filepath) {
        return;
    }
    if (_filepath.isEmpty() && QFileInfo(typed_path).isDir()) {
        return;
    }
    loadImageFile(typed_path);
}

void ImportImageDialog::onImportClicked()
{
    // Flush any pending debounced slider/spinbox edit before validating and
    // importing so the accepted State always reflects the displayed controls.
    if (_debounceTimer != nullptr && _debounceTimer->isActive()) {
        runConversionNow();
    }

    if (!_imageLoaded || _output.state == nullptr
        || _output.stats.exceededCharLimit || _output.stats.exceededTileLimit) {
        return;
    }

    const QFileInfo info(_filepath);
    if (!info.absolutePath().isEmpty()) {
        Preferences::getInstance().setLastDirectory(Preferences::FileDialogKind::Image, info.absolutePath());
    }

    _importedState = std::move(_output.state);
    accept();
}

vchar64::ImageConversionOptions ImportImageDialog::buildConversionOptions() const
{
    vchar64::ImageConversionOptions options;
    options.characterMode = CharacterModeForIndex(ui->comboCharacterMode->currentIndex());
    options.foregroundColorMode = ForegroundModeForIndex(ui->comboForegroundMode->currentIndex());
    options.tileSize = QSize(ui->spinTileWidth->value(), ui->spinTileHeight->value());
    options.scaleMode = ScaleModeForIndex(ui->comboScaleMode->currentIndex());
    options.customCharSize = QSize(ui->spinCustomCharsW->value(), ui->spinCustomCharsH->value());
    options.smoothScaling = ui->checkBoxSmoothScaling->isChecked();
    const bool is_petscii = (_petsciiCheck != nullptr) && _petsciiCheck->isChecked();
    const bool is_multicolor_geometry = (options.characterMode == State::CHARACTER_MODE_MULTICOLOR
        || options.characterMode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);
    options.doubleWideSourcePixels = (!is_petscii
        && is_multicolor_geometry
        && options.scaleMode == vchar64::ImageScaleMode::kOriginal
        && ui->checkBoxDoubleWideMc->isChecked());
    // Always crop to the selected region (preserveFullCanvasMap is reserved for fixed 40x25 Koala imports).
    options.sourceCharRegion = _selectedCharRegion;
    options.preserveFullCanvasMap = false;

    options.adjustments.brightness = ui->spinBrightness->value();
    options.adjustments.contrast = ui->spinContrast->value();
    options.adjustments.saturation = ui->spinSaturation->value();
    options.adjustments.gamma = ui->doubleSpinGamma->value();

    options.ditherMode = DitherModeForIndex(ui->comboDitherMode->currentIndex());
    options.ditherStrength = ui->spinDitherStrength->value();
    options.colorMetric = ColorMetricForIndex(ui->comboColorMetric->currentIndex());
    options.registerMode = RegisterModeForIndex(ui->comboRegisterMode->currentIndex());
    options.manualBgColors = _manualBgColors;
    options.manualGlobalForeground = _manualGlobalFg;
    options.alphaMatteColor = _alphaMatteColor;

    const bool dedup_chars = ui->checkBoxDedupChars->isChecked();
    const bool dedup_tiles = ui->checkBoxDedupTiles->isChecked();
    options.deduplicateChars = dedup_chars;
    options.deduplicateTiles = dedup_tiles;
    options.forceFitCharLimit = dedup_chars && ui->checkBoxForceFitChars->isChecked();
    if (_petsciiCheck != nullptr) {
        options.petsciiMode = _petsciiCheck->isChecked();
        options.petsciiLowercase = (_petsciiCaseCombo != nullptr) && _petsciiCaseCombo->currentData().toBool();
    }
    options.maxChars = dedup_chars ? ui->spinMaxChars->value() : MaxCharsForMode(options.characterMode);
    options.forceFitTileLimit = dedup_tiles && ui->checkBoxForceFitTiles->isChecked();
    return options;
}
