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

/**
 * @file importimagedialog.h
 * @brief Modal PNG/BMP/JPG/GIF/WEBP image-to-charset/tilemap import dialog (`vchar64`).
 */

#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include <QDialog>
#include <QImage>
#include <QRect>
#include <QString>

#include "core/imageconverter.h"

class QCheckBox;
class QComboBox;
class QMouseEvent;
class QTimer;
class State;

namespace Ui {
class ImportImageDialog;
}

/**
 * @brief Interactive converter dialog translating PNG/BMP/JPG/GIF/WEBP images into
 *        C64 charsets, tilesets, and maps via `vchar64::ImageConverter`.
 */
class ImportImageDialog : public QDialog {
    Q_OBJECT

public:
    explicit ImportImageDialog(QWidget* parent = nullptr);
    ~ImportImageDialog() override;

    [[nodiscard]] const QString& getFilepath() const noexcept;
    /** @brief Loads @p filepath with EXIF orientation auto-transform and refreshes previews (no-op if empty or unchanged). */
    void setFilepath(const QString& filepath);

    /**
     * @brief Transfers ownership of the converted `State` after `exec() == QDialog::Accepted`.
     * @return Converted `State`, or `nullptr` if the dialog was canceled or already consumed.
     */
    [[nodiscard]] std::unique_ptr<State> takeImportedState() noexcept;
    void done(int result) override;

protected:
    /** @brief Opens a live `SelectColorDialog` when clicking enabled `$D021`–`$D024`, Global FG, or Alpha Matte swatches. */
    void mousePressEvent(QMouseEvent* event) override;

private:
    void setupConnections();
    void loadImageFile(const QString& filepath);
    void scheduleConversion();
    void runConversionNow();
    void updateControlStates();
    void updateSwatchDisplay();
    void updateStatsDisplay();
    void updateSelectionLabel();
    void resetColorAdjustments();
    void onBrowseClicked();
    void onFilenameEditingFinished();
    void onImportClicked();
    [[nodiscard]] vchar64::ImageConversionOptions buildConversionOptions() const;

    std::unique_ptr<Ui::ImportImageDialog> ui;
    QTimer* _debounceTimer = nullptr;
    QString _filepath;
    QImage _sourceImage;
    bool _imageLoaded = false;
    QRect _selectedCharRegion;
    std::array<uint8_t, 4> _manualBgColors { 0U, 11U, 12U, 15U };
    uint8_t _manualGlobalFg = 1U;
    uint8_t _alphaMatteColor = 0U;
    vchar64::ImageConversionOutput _output;
    std::unique_ptr<State> _importedState;
    QCheckBox* _petsciiCheck = nullptr;
    QComboBox* _petsciiCaseCombo = nullptr;
};
