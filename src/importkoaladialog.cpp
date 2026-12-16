/****************************************************************************
Copyright 2016-2026 Ricardo Quesada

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

// Interactive C64 Koala Painter multicolor bitmap-to-charset conversion dialog.
//
// Decodes 10,002/10,003-byte Koala files via StateImport::loadKoala() and
// vchar64::decodeKoalaToIndexed(), delegates quantization and deduplication to
// vchar64::convertIndexedToState(), renders both panes with
// ImportImagePreviewWidget and DocumentImageRenderer::renderMap(), and adopts
// the resulting std::unique_ptr<State> via MainWindow::adoptDocument().

#include "importkoaladialog.h"
#include "ui_importkoaladialog.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

#include <QCheckBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPalette>
#include <QPoint>
#include <QPushButton>
#include <QRadioButton>
#include <QRect>
#include <QSignalBlocker>
#include <QSize>
#include <QString>
#include <QWidget>

#include "colorrectwidget.h"
#include "core/documentimagerenderer.h"
#include "core/imageconverter.h"
#include "core/result.h"
#include "importimagepreviewwidget.h"
#include "mainwindow.h"
#include "preferences.h"
#include "selectcolordialog.h"
#include "state.h"
#include "stateimport.h"

namespace {

constexpr int kCharPixelDimension = 8;
constexpr int kKoalaMaxChars = 256;

} // namespace

ImportKoalaDialog::ImportKoalaDialog(QWidget* parent)
    : QDialog(parent)
    , ui(std::make_unique<Ui::ImportKoalaDialog>())
{
    ui->setupUi(this);

    const QString last_directory = Preferences::getInstance().getLastDirectory(Preferences::FileDialogKind::Koala);
    ui->lineEdit->setText(last_directory);

    ui->widgetKoala->setDoubleWideMulticolor(true);
    ui->widgetKoala->setCellPixelSize(QSize(kCharPixelDimension, kCharPixelDimension));
    ui->widgetKoala->setSelectionEnabled(true);

    ui->widgetCharset->setDoubleWideMulticolor(false);
    ui->widgetCharset->setCellPixelSize(QSize(kCharPixelDimension, kCharPixelDimension));
    ui->widgetCharset->setSelectionEnabled(false);

    ui->widgetD021->setInteractive(true);
    ui->widgetD022->setInteractive(true);
    ui->widgetD023->setInteractive(true);

    setupConnections();
    updateWidgets();
    updateSwatchDisplay();
}

ImportKoalaDialog::~ImportKoalaDialog() = default;

const QString& ImportKoalaDialog::getFilepath() const noexcept
{
    return _filepath;
}

void ImportKoalaDialog::setFilepath(const QString& filepath)
{
    if (filepath.isEmpty() || filepath == _filepath) {
        return;
    }

    _filepath = filepath;
    {
        const QSignalBlocker block_edit(ui->lineEdit);
        ui->lineEdit->setText(filepath);
    }

    validateKoalaFile(filepath);
    updateWidgets();
}

void ImportKoalaDialog::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) {
        QDialog::mousePressEvent(event);
        return;
    }

    const std::array<ColorRectWidget*, 3> color_widgets = {
        ui->widgetD021,
        ui->widgetD022,
        ui->widgetD023,
    };

    for (size_t swatch_index = 0U; swatch_index < color_widgets.size(); ++swatch_index) {
        ColorRectWidget* const widget = color_widgets[swatch_index];
        const QPoint local_pos = widget->mapFrom(this, event->pos());
        if (!widget->isEnabled() || !widget->rect().contains(local_pos)) {
            continue;
        }

        // Temporarily switch to Manual register selection so live preview reflects the picked swatch,
        // restoring both color and radio selection if the color dialog is canceled.
        const uint8_t previous_color = _manualBgColors[swatch_index];
        QRadioButton* previous_radio = ui->radioD02xManual;
        if (ui->radioD02xMostUsed->isChecked()) {
            previous_radio = ui->radioD02xMostUsed;
        } else if (ui->radioD02xMostUsedHi->isChecked()) {
            previous_radio = ui->radioD02xMostUsedHi;
        }
        {
            const QSignalBlocker block_manual(ui->radioD02xManual);
            ui->radioD02xManual->setChecked(true);
        }

        const SelectColorDialog::LivePickResult pick = SelectColorDialog::pickLiveColor(
            this,
            previous_color,
            false,
            [this, swatch_index](uint8_t color_index) {
                _manualBgColors[swatch_index] = color_index;
                updateSwatchDisplay();
                _validKoalaFile = convert();
                updateWidgets();
            });

        if (pick.accepted) {
            _manualBgColors[swatch_index] = pick.color;
            if (!pick.previewChanged && previous_radio != ui->radioD02xManual) {
                updateSwatchDisplay();
                _validKoalaFile = convert();
                updateWidgets();
            }
        } else {
            _manualBgColors[swatch_index] = previous_color;
            if (previous_radio != ui->radioD02xManual) {
                const QSignalBlocker block_previous(previous_radio);
                previous_radio->setChecked(true);
            }
            if (pick.previewChanged) {
                updateSwatchDisplay();
                _validKoalaFile = convert();
                updateWidgets();
            }
        }

        event->accept();
        return;
    }

    QDialog::mousePressEvent(event);
}

void ImportKoalaDialog::setupConnections()
{
    connect(
        ui->widgetKoala,
        &ImportImagePreviewWidget::selectedRegionUpdated,
        this,
        &ImportKoalaDialog::onSelectedRegionUpdated);

    const auto reconvert_on_toggle = [this](bool checked) {
        if (!checked) {
            return;
        }
        _validKoalaFile = convert();
        updateWidgets();
    };

    connect(ui->radioD02xManual, &QRadioButton::toggled, this, reconvert_on_toggle);
    connect(ui->radioD02xMostUsed, &QRadioButton::toggled, this, reconvert_on_toggle);
    connect(ui->radioD02xMostUsedHi, &QRadioButton::toggled, this, reconvert_on_toggle);
    connect(ui->radioForegroundMostUsed, &QRadioButton::toggled, this, reconvert_on_toggle);
    connect(ui->radioForegroundMostUsedLow, &QRadioButton::toggled, this, reconvert_on_toggle);
    connect(ui->radioButtonLuminance, &QRadioButton::toggled, this, reconvert_on_toggle);
    connect(ui->radioButtonPalette, &QRadioButton::toggled, this, reconvert_on_toggle);
    connect(ui->radioButtonNeighbor, &QRadioButton::toggled, this, reconvert_on_toggle);
    connect(ui->radioForegroundPerTile, &QRadioButton::toggled, this, reconvert_on_toggle);
    connect(ui->radioForegroundPerCell, &QRadioButton::toggled, this, reconvert_on_toggle);

    connect(ui->checkBoxForceFit, &QCheckBox::toggled, this, [this](bool) {
        _validKoalaFile = convert();
        updateWidgets();
    });

    connect(ui->checkBoxGrid, &QCheckBox::toggled, this, [this](bool checked) {
        ui->widgetKoala->enableGrid(checked);
        ui->widgetCharset->enableGrid(checked);
    });

    connect(ui->pushButtonBrowse, &QPushButton::clicked, this, &ImportKoalaDialog::onBrowseClicked);
    connect(ui->lineEdit, &QLineEdit::editingFinished, this, &ImportKoalaDialog::onFilenameEditingFinished);
    connect(ui->pushButtonImport, &QPushButton::clicked, this, &ImportKoalaDialog::onImportClicked);
    connect(ui->pushButtonCancel, &QPushButton::clicked, this, &ImportKoalaDialog::reject);
}

// Validates Koala file size (10,002 or 10,003 bytes), decodes to a 160x200 indexed
// bitmap, updates the double-wide Koala preview pane, and runs initial conversion.
void ImportKoalaDialog::validateKoalaFile(const QString& filepath)
{
    _selectedCharRegion = QRect();
    {
        const QSignalBlocker block_preview(ui->widgetKoala);
        ui->widgetKoala->setSelectedRegion(QRect());
    }

    const QFileInfo info(filepath);
    const bool valid_size = info.size() == StateImport::KoalaBitmap::kSizeWithBg
        || info.size() == StateImport::KoalaBitmap::kSizeWithoutBg;
    if (!info.exists() || !info.isFile() || !valid_size) {
        if (filepath.isEmpty()) {
            clearInvalidKoalaState(QString());
        } else if (!info.exists() || !info.isFile()) {
            clearInvalidKoalaState(tr("Koala file does not exist."));
        } else {
            clearInvalidKoalaState(tr("Invalid Koala file size (expected 10,002 or 10,003 bytes)."));
        }
        return;
    }

    vchar64::Result<StateImport::KoalaBitmap> koala_bitmap = StateImport::loadKoala(filepath);
    if (!koala_bitmap.isOk()) {
        clearInvalidKoalaState(koala_bitmap.error().detail);
        return;
    }

    _indexedKoala = vchar64::decodeKoalaToIndexed(koala_bitmap.value());
    const vchar64::Result<QImage> preview_image = vchar64::renderIndexedPreviewImage(_indexedKoala);
    if (!preview_image.isOk()) {
        clearInvalidKoalaState(preview_image.error().detail);
        return;
    }

    ui->widgetKoala->setDoubleWideMulticolor(true);
    ui->widgetKoala->setCellPixelSize(QSize(kCharPixelDimension, kCharPixelDimension));
    ui->widgetKoala->setImage(preview_image.value());

    _koaLoaded = true;
    _validKoalaFile = convert();
}

void ImportKoalaDialog::clearInvalidKoalaState(const QString& warning_text)
{
    _koaLoaded = false;
    _validKoalaFile = false;
    _indexedKoala = { };
    _output = { };
    ui->widgetKoala->clearImage();
    ui->widgetCharset->clearImage();
    ui->lineEditUnique->setText(QStringLiteral("0"));
    ui->lineEditUnique->setPalette(QPalette());
    ui->labelMergedInfo->setText(QString());
    if (warning_text.isEmpty()) {
        ui->labelWarning->setStyleSheet(QString());
        ui->labelWarning->setText(QString());
    } else {
        ui->labelWarning->setStyleSheet(QStringLiteral("QLabel { color : red; }"));
        ui->labelWarning->setText(warning_text);
    }
}

// Converts `_indexedKoala` using current UI options, refreshes `$D021`–`$D023` swatches,
// renders the converted map preview, and returns true if char/tile limits were respected.
bool ImportKoalaDialog::convert()
{
    if (!_koaLoaded) {
        return false;
    }

    QPalette base_palette;
    base_palette.setColor(QPalette::Base, Qt::white);
    base_palette.setColor(QPalette::Text, Qt::black);
    ui->lineEditUnique->setPalette(base_palette);

    const vchar64::ImageConversionOptions options = buildConversionOptions();
    // Leave State::_loadedFilename empty so Save As and session restore never target a .koa/.kla source.
    vchar64::Result<vchar64::ImageConversionOutput> conversion = vchar64::convertIndexedToState(
        _indexedKoala,
        options,
        QString());

    if (!conversion.isOk()) {
        _output = { };
        ui->widgetCharset->clearImage();
        ui->lineEditUnique->setText(QStringLiteral("0"));
        ui->labelMergedInfo->setText(QString());
        ui->labelWarning->setStyleSheet(QStringLiteral("QLabel { color : red; }"));
        ui->labelWarning->setText(conversion.error().detail);
        return false;
    }

    _output = std::move(conversion).value();
    if (options.registerMode != vchar64::RegisterSelectionMode::kManual) {
        _manualBgColors = _output.stats.resolvedBgColors;
    }
    updateSwatchDisplay();

    const QImage rendered_map = DocumentImageRenderer::renderMap(*_output.state, 0, false);
    ui->widgetCharset->setDoubleWideMulticolor(false);
    ui->widgetCharset->setCellPixelSize(QSize(kCharPixelDimension, kCharPixelDimension));
    ui->widgetCharset->setImage(rendered_map);

    const vchar64::ImageConversionStats& stats = _output.stats;
    ui->lineEditUnique->setText(QString::number(stats.finalCharCount));
    if (stats.mergedCharsCount > 0) {
        ui->labelMergedInfo->setText(tr("(%1 merged)").arg(stats.mergedCharsCount));
    } else {
        ui->labelMergedInfo->setText(QString());
    }

    if (stats.exceededCharLimit || stats.exceededTileLimit) {
        QPalette error_palette;
        error_palette.setColor(QPalette::Base, Qt::red);
        error_palette.setColor(QPalette::Text, Qt::white);
        ui->lineEditUnique->setPalette(error_palette);

        ui->labelWarning->setStyleSheet(QStringLiteral("QLabel { color : red; }"));
        ui->labelWarning->setText(
            tr("Exceeded %1 unique chars (limit 256). Select a smaller region or enable Force fit <= 256.")
                .arg(stats.uniqueCharsBeforeMerge));
        return false;
    }

    ui->labelWarning->setStyleSheet(QString());
    ui->labelWarning->setText(QString());
    return true;
}

void ImportKoalaDialog::updateWidgets()
{
    const std::array<QWidget*, 17> widgets = {
        ui->radioButtonLuminance,
        ui->radioButtonPalette,
        ui->radioButtonNeighbor,
        ui->radioForegroundMostUsed,
        ui->radioForegroundMostUsedLow,
        ui->radioForegroundPerTile,
        ui->radioForegroundPerCell,
        ui->radioD02xManual,
        ui->radioD02xMostUsed,
        ui->radioD02xMostUsedHi,
        ui->checkBoxForceFit,
        ui->widgetCharset,
        ui->widgetKoala,
        ui->lineEditUnique,
        ui->widgetD021,
        ui->widgetD022,
        ui->widgetD023,
    };

    for (QWidget* widget : widgets) {
        widget->setEnabled(_koaLoaded);
    }

    updateSwatchDisplay();
    ui->pushButtonImport->setEnabled(_koaLoaded && _validKoalaFile && _output.state != nullptr);
}

void ImportKoalaDialog::updateSwatchDisplay()
{
    ui->widgetD021->setColorIndex(static_cast<int>(_manualBgColors[0] & 0x0FU));
    ui->widgetD022->setColorIndex(static_cast<int>(_manualBgColors[1] & 0x0FU));
    ui->widgetD023->setColorIndex(static_cast<int>(_manualBgColors[2] & 0x0FU));
}

void ImportKoalaDialog::onBrowseClicked()
{
    QString filter = tr("Koala files (*.koa *.kla)");
    const QString selected_file = QFileDialog::getOpenFileName(
        this,
        tr("Select Koala File"),
        ui->lineEdit->text(),
        tr("All files (*);;Koala files (*.koa *.kla)"),
        &filter);

    setFilepath(selected_file);
}

void ImportKoalaDialog::onFilenameEditingFinished()
{
    const QString filepath = ui->lineEdit->text().trimmed();
    if (filepath.isEmpty() || filepath == _filepath) {
        return;
    }
    if (_filepath.isEmpty() && QFileInfo(filepath).isDir()) {
        return;
    }

    _filepath = filepath;
    validateKoalaFile(filepath);
    updateWidgets();
}

void ImportKoalaDialog::onImportClicked()
{
    if (!_koaLoaded || !_validKoalaFile || _output.state == nullptr) {
        return;
    }

    const QFileInfo info(_filepath);
    if (!info.absolutePath().isEmpty()) {
        Preferences::getInstance().setLastDirectory(Preferences::FileDialogKind::Koala, info.absolutePath());
    }

    MainWindow::getInstance()->adoptDocument(std::move(_output.state));
    accept();
}

void ImportKoalaDialog::onSelectedRegionUpdated(const QRect& region)
{
    _selectedCharRegion = region;
    _validKoalaFile = convert();
    updateWidgets();
}

vchar64::ImageConversionOptions ImportKoalaDialog::buildConversionOptions() const
{
    vchar64::ImageConversionOptions options;
    options.characterMode = State::CHARACTER_MODE_MULTICOLOR;
    options.foregroundColorMode = ui->radioForegroundPerCell->isChecked()
        ? State::FOREGROUND_COLOR_PER_CHAR
        : State::FOREGROUND_COLOR_PER_TILE;
    options.tileSize = QSize(1, 1);
    options.scaleMode = vchar64::ImageScaleMode::kOriginal;
    options.doubleWideSourcePixels = true;
    // Keep 40x25 Koala map geometry intact even when a sub-region is selected, leaving
    // unselected cells mapped to blank tile 0 ($D021).
    options.sourceCharRegion = _selectedCharRegion;
    options.preserveFullCanvasMap = true;
    options.ditherMode = vchar64::ImageDitherMode::kNone;
    options.ditherStrength = 0;

    if (ui->radioButtonPalette->isChecked()) {
        options.colorMetric = vchar64::ColorDistanceMetric::kPaletteCycle;
    } else if (ui->radioButtonNeighbor->isChecked()) {
        options.colorMetric = vchar64::ColorDistanceMetric::kNeighbor;
    } else {
        options.colorMetric = vchar64::ColorDistanceMetric::kLuminance;
    }

    if (ui->radioD02xManual->isChecked()) {
        options.registerMode = vchar64::RegisterSelectionMode::kManual;
    } else if (ui->radioD02xMostUsedHi->isChecked()) {
        options.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsedHigh;
    } else {
        options.registerMode = vchar64::RegisterSelectionMode::kAutoMostUsed;
    }

    options.manualBgColors = _manualBgColors;
    options.preferLowForeground = ui->radioForegroundMostUsedLow->isChecked();
    options.deduplicateChars = true;
    options.deduplicateTiles = true;
    options.forceFitCharLimit = ui->checkBoxForceFit->isChecked();
    options.maxChars = kKoalaMaxChars;
    options.forceFitTileLimit = false;
    return options;
}
