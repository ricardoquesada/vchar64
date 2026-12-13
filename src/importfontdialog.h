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
 * @file importfontdialog.h
 * @brief Modal TrueType/OpenType font-to-C64 charset/tileset/map import dialog (`vchar64`).
 */

#pragma once

#include <cstdint>
#include <memory>

#include <QDialog>
#include <QFont>
#include <QString>

#include "core/fontimporter.h"
#include "core/fontkerning.h"

class QMouseEvent;
class QTimer;
class State;

namespace Ui {
class ImportFontDialog;
}

/**
 * @brief Interactive two-pane dialog converting system or external `.ttf`/`.otf` fonts
 *        into C64 charsets, multi-character Arbitrary tiles, specimen/scroller maps,
 *        and proportional font kerning tables.
 *
 * Caches Stage 1 `vchar64::rasterizeFontGlyphs()` bitmaps up to `64 MiB` so Stage 2
 * threshold, color swatch, map layout, and Force Fit updates run immediately via
 * `vchar64::convertRasterizedFontToState()`.
 */
class ImportFontDialog : public QDialog {
    Q_OBJECT

public:
    explicit ImportFontDialog(QWidget* parent = nullptr);
    ~ImportFontDialog() override;

    /** @brief Loads an external `.ttf`/`.otf` file (no-op if empty) and refreshes the live preview. */
    void setFontFilepath(const QString& path);

    /** @brief Returns the suggested untitled tab title (external font base name or active font family). */
    [[nodiscard]] QString documentTitle() const;

    /**
     * @brief Transfers ownership of the converted `State` after `exec() == QDialog::Accepted`.
     * @return Converted `State`, or `nullptr` if the dialog was canceled or already consumed.
     */
    [[nodiscard]] std::unique_ptr<State> takeImportedState() noexcept;

protected:
    /** @brief Opens a live `SelectColorDialog` when clicking enabled BG, FG, MC1, or MC2 swatches. */
    void mousePressEvent(QMouseEvent* event) override;

private:
    struct RasterCacheKey {
        QString fontFamily;
        QString externalFontPath;
        int loadedFontId = -1;
        bool bold = false;
        bool italic = false;
        bool antialias = true;
        bool isMulticolor = false;
        int glyphLimitBucket = 0;
        int tileHeightChars = 0;
        bool autoTileWidth = true;
        int manualTileWidthChars = 0;
        int fontScalePercent = 100;
        int paddingPx = 0;
        vchar64::FontHorizontalAlignment alignment = vchar64::FontHorizontalAlignment::kCenter;
        vchar64::FontKerningAlgorithm kerningAlgorithm = vchar64::FontKerningAlgorithm::kOptical;
        QString characters;

        [[nodiscard]] bool operator==(const RasterCacheKey&) const = default;
    };

    void setupConnections();
    void populateSystemFonts();
    void releaseLoadedFont();
    void clearRasterCache() noexcept;
    bool loadExternalFontFile(const QString& filepath);
    void clearExternalFont();
    void applyPreset(vchar64::FontCharacterPreset preset);
    void updateDefaultKerningSample(vchar64::FontCharacterPreset preset);
    void scheduleConversion();
    void runConversionNow();
    void updateControlStates();
    void updateSwatchDisplay();
    void updatePreviewGrid();
    void updateStatsDisplay();
    void onLoadFontFileClicked();
    void onImportClicked();
    [[nodiscard]] QFont buildActiveFont() const;
    [[nodiscard]] vchar64::FontImportOptions buildImportOptions() const;
    [[nodiscard]] RasterCacheKey buildRasterCacheKey(const vchar64::FontImportOptions& options) const;

    std::unique_ptr<Ui::ImportFontDialog> ui;
    QTimer* _debounceTimer = nullptr;
    int _loadedFontId = -1;
    QString _externalFontPath;
    QString _externalFontFamily;
    QString _fontLoadError;
    QString _conversionError;
    uint8_t _backgroundColor = 0U;
    uint8_t _foregroundColor = 1U;
    uint8_t _multicolor1Color = 11U;
    uint8_t _multicolor2Color = 12U;
    bool _hasCachedRasterSet = false;
    bool _kerningSampleUserEdited = false;
    RasterCacheKey _cachedRasterKey;
    vchar64::RasterizedFontSet _cachedRasterSet;
    vchar64::FontImportOutput _output;
    std::unique_ptr<State> _importedState;
};
