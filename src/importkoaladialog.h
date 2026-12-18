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

#ifndef VCHAR64_IMPORTKOALADIALOG_H_
#define VCHAR64_IMPORTKOALADIALOG_H_

#include <array>
#include <cstdint>
#include <memory>

#include <QDialog>
#include <QMouseEvent>
#include <QRect>
#include <QString>

#include "core/imageconverter.h"

class State;

namespace Ui {
class ImportKoalaDialog;
} // namespace Ui

// Modal importer for 10,002- and 10,003-byte Koala Painter multicolor bitmaps.
//
// Decodes Koala files via `StateImport::loadKoala()` and
// `vchar64::decodeKoalaToIndexed()`, converts via
// `vchar64::convertIndexedToState()` (with `preserveFullCanvasMap = true` so
// cropped regions keep the full 40x25 map layout), previews both panes in
// `ImportImagePreviewWidget` using `DocumentImageRenderer::renderMap()`, and
// returns ownership of the resulting `State` to the caller via
// `takeImportedState()`.
class ImportKoalaDialog : public QDialog {
    Q_OBJECT

public:
    explicit ImportKoalaDialog(QWidget* parent = nullptr);
    ~ImportKoalaDialog() override;

    [[nodiscard]] const QString& getFilepath() const noexcept;
    // Transfers ownership of the converted `State` after acceptance so
    // `MainWindow` can adopt and title the exact imported instance.
    [[nodiscard]] std::unique_ptr<State> takeImportedState() noexcept;
    // Loads and validates `filepath` exactly as if it had been picked with
    // Browse. Used by drag-and-drop to open the dialog pre-loaded; invalid
    // files show the dialog's normal invalid-file state.
    void setFilepath(const QString& filepath);

protected:
    void mousePressEvent(QMouseEvent* event) override;

private:
    void setupConnections();
    void validateKoalaFile(const QString& filepath);
    void clearInvalidKoalaState(const QString& warningText);
    [[nodiscard]] bool convert();
    void updateWidgets();
    void updateSwatchDisplay();
    void onBrowseClicked();
    void onFilenameEditingFinished();
    void onImportClicked();
    void onSelectedRegionUpdated(const QRect& region);
    [[nodiscard]] vchar64::ImageConversionOptions buildConversionOptions() const;

    std::unique_ptr<Ui::ImportKoalaDialog> ui;
    bool _validKoalaFile = false;
    bool _koaLoaded = false;
    QString _filepath;
    QRect _selectedCharRegion;
    std::array<uint8_t, 4> _manualBgColors { 0U, 11U, 12U, 0U };
    vchar64::IndexedC64Image _indexedKoala;
    vchar64::ImageConversionOutput _output;
};

#endif // VCHAR64_IMPORTKOALADIALOG_H_
