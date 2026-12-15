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
 * @file vicediscoverysidebar.h
 * @brief Collapsible Smart Discovery sidebar for VICE Snapshot Studio (`vchar64_ui`).
 *
 * Displays grouped static RAM analysis results from `vchar64::vice::ViceAnalysisResult`:
 * 1. **Active VIC-II (Pinned)** — populated immediately on snapshot load before Pass-A finishes.
 * 2. **Charsets** — UI-thread deferred `32x32` mini-thumbnails, hex address, `"MC?"`/`"HR?"`, `"6502 ref"`.
 * 3. **6502 In-Game Palettes** — `$D021..$D026` swatch strips + code address.
 * 4. **World Maps** — canonical `"mapCandidateListWidget"` (`QListWidget`) with aspect-preserving
 *    thumbnails, exact `"$XXXX (WxH)"` labels, contextual Pass-A tile-table hint, and 1-click
 *    duplicate-half crop chip.
 * 5. **Sprite Banks** — `$XXXX–$YYYY`, sprite count badge, mini-icon, and 1-click jump.
 */

#pragma once

#include <cstdint>
#include <vector>

#include <QRect>
#include <QSize>
#include <QString>
#include <QWidget>

#include "vice/vicememoryanalyzer.h"
#include "vice/viceripper.h"

class QLabel;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QScrollArea;
class QShowEvent;
class State;

namespace vchar64::vice {
class ViceSnapshot;
} // namespace vchar64::vice

/**
 * @brief Collapsible Smart Discovery sidebar displaying grouped VICE RAM assets,
 *        lazy UI-thread thumbnails, 1-click apply signals, and Undo Last Auto-Apply.
 */
class ViceDiscoverySidebar : public QWidget {
    Q_OBJECT

public:
    explicit ViceDiscoverySidebar(QWidget* parent = nullptr);
    ~ViceDiscoverySidebar() override;

    /** @brief Immediately populates the pinned Active VIC-II card on snapshot load (before Pass-A finishes). */
    void setActiveVicSummary(
        const vchar64::vice::ActiveVicSummary& summary,
        bool isC128 = false,
        int ramBank = 0);

    /** @brief Populates all Smart Discovery sections from a completed Pass-A `ViceAnalysisResult`. */
    void setAnalysisResult(const vchar64::vice::ViceAnalysisResult& result);

    /** @brief Replaces only the World Maps section (e.g. after Pass-B Tile-Table re-scan). */
    void setMapDiscoveries(
        const std::vector<vchar64::vice::MapDiscovery>& discoveries,
        bool isPassA = false);

    /** @brief Updates whether Tab 2's Tile Table is active (controls the Pass-A contextual map hint). */
    void setTileTableActive(bool useTileTable);

    /**
     * @brief Re-renders UI-thread Charset `32x32` thumbnails (honoring the VIC-II
     *        `& 0x07` multicolor foreground mask), World Map thumbnails, and Sprite
     *        Bank icons against the active preview `State` and `ViceSnapshot`.
     *
     * Typically completes in `< 1.5 ms` total; the host defers calls while a slider
     * or pin drag is active or while the sidebar is hidden, flushing lazily on drag
     * release or `becameVisible()`.
     */
    void refreshThumbnails(
        const State* previewState,
        const vchar64::vice::ViceSnapshot* snapshot,
        int ramBank,
        vchar64::vice::ViceMapLayout mapLayout = vchar64::vice::ViceMapLayout::kRowMajor,
        bool map16BitLE = false);

    /** @brief Clears all discovered entries and resets the status indicator. */
    void clearAnalysis();

    /** @brief Displays or hides the non-blocking `"Scanning 64 KiB RAM..."` status indicator. */
    void setScanning(bool scanning, const QString& message = QString());
    /** @brief Returns `true` while background analysis is marked in progress. */
    [[nodiscard]] bool isScanning() const noexcept;

    /** @brief Enables or disables the 1-click **"Undo Last Auto-Apply"** button. */
    void setCanUndoAutoApply(bool enabled);
    /** @brief Returns `true` when **"Undo Last Auto-Apply"** is currently enabled. */
    [[nodiscard]] bool canUndoAutoApply() const noexcept;

    /** @brief Filters sections strictly to Active VIC Sprites + Sprite Banks when `true`. */
    void setSpritesOnlyMode(bool spritesOnly);
    /** @brief Returns `true` when `kSpritesOnly` filtering is active. */
    [[nodiscard]] bool isSpritesOnlyMode() const noexcept;

    /** @brief Returns the canonical `"mapCandidateListWidget"` `QListWidget`. */
    [[nodiscard]] QListWidget* mapCandidateListWidget() const noexcept;
    /** @brief Returns the currently populated charset discoveries. */
    [[nodiscard]] const std::vector<vchar64::vice::CharsetDiscovery>& charsetDiscoveries() const noexcept;
    /** @brief Returns the currently populated 6502 VIC-II palette/register clusters. */
    [[nodiscard]] const std::vector<vchar64::vice::VicRegisterCluster>& paletteClusters() const noexcept;
    /** @brief Returns the currently populated World Map discoveries. */
    [[nodiscard]] const std::vector<vchar64::vice::MapDiscovery>& mapDiscoveries() const noexcept;
    /** @brief Returns the currently populated Sprite Bank discoveries. */
    [[nodiscard]] const std::vector<vchar64::vice::SpriteBankDiscovery>& spriteBankDiscoveries() const noexcept;

    [[nodiscard]] QSize sizeHint() const override;

signals:
    /** @brief Emitted when the pinned Active VIC-II card is clicked. */
    void activeVicActivated();
    /** @brief Emitted when a discovered Charset card is activated. */
    void charsetDiscoveryActivated(const vchar64::vice::CharsetDiscovery& discovery);
    /** @brief Emitted when a discovered 6502 VIC-II Palette cluster is activated. */
    void paletteClusterActivated(const vchar64::vice::VicRegisterCluster& cluster);
    /** @brief Emitted when a World Map candidate in `"mapCandidateListWidget"` is clicked or activated. */
    void mapDiscoveryActivated(const vchar64::vice::MapDiscovery& discovery);
    /** @brief Emitted when the 1-click duplicate-half crop chip is clicked. */
    void mapDuplicateHalfCropActivated(
        const vchar64::vice::MapDiscovery& discovery,
        const QRect& suggestedCrop);
    /** @brief Emitted when a discovered Sprite Bank card is activated. */
    void spriteBankDiscoveryActivated(const vchar64::vice::SpriteBankDiscovery& discovery);
    /** @brief Emitted when the **"Undo Last Auto-Apply"** button is clicked. */
    void undoAutoApplyRequested();
    /** @brief Emitted whenever the sidebar transitions to visible so deferred thumbnails flush lazily. */
    void becameVisible();

protected:
    void showEvent(QShowEvent* event) override;

private slots:
    void onCharsetItemActivated(QListWidgetItem* item);
    void onPaletteItemActivated(QListWidgetItem* item);
    void onMapItemActivated(QListWidgetItem* item);
    void onMapCurrentRowChanged(int row);
    void onDuplicateHalfCropClicked();
    void onSpriteBankItemActivated(QListWidgetItem* item);

private:
    void buildUi();
    void rebuildActiveVicCard();
    void rebuildCharsetList();
    void rebuildPaletteList();
    void rebuildMapList();
    void rebuildSpriteBankList();
    void updateDuplicateHalfCropChip();
    void updatePassAMapHint();
    void updateSectionVisibility();
    void updateStatusSummary();

    vchar64::vice::ActiveVicSummary _activeVic { };
    bool _hasActiveVic = false;
    bool _isC128 = false;
    int _ramBank = 0;

    std::vector<vchar64::vice::CharsetDiscovery> _charsets;
    std::vector<vchar64::vice::VicRegisterCluster> _paletteClusters;
    std::vector<vchar64::vice::MapDiscovery> _mapDiscoveries;
    std::vector<vchar64::vice::SpriteBankDiscovery> _spriteBanks;

    bool _scanning = false;
    QString _scanningMessage;
    bool _spritesOnlyMode = false;
    bool _useTileTable = false;
    bool _isPassAMapList = true;
    int _cropCandidateIndex = -1;

    QLabel* _statusLabel = nullptr;
    QPushButton* _undoAutoApplyButton = nullptr;
    QScrollArea* _scrollArea = nullptr;

    QWidget* _activeVicSection = nullptr;
    QPushButton* _activeVicButton = nullptr;

    QWidget* _charsetsSection = nullptr;
    QLabel* _charsetsHeaderLabel = nullptr;
    QListWidget* _charsetListWidget = nullptr;

    QWidget* _palettesSection = nullptr;
    QLabel* _palettesHeaderLabel = nullptr;
    QListWidget* _paletteListWidget = nullptr;

    QWidget* _mapsSection = nullptr;
    QLabel* _mapsHeaderLabel = nullptr;
    QLabel* _passAMapHintLabel = nullptr;
    QListWidget* _mapCandidateListWidget = nullptr;
    QPushButton* _duplicateHalfCropButton = nullptr;

    QWidget* _spriteBanksSection = nullptr;
    QLabel* _spriteBanksHeaderLabel = nullptr;
    QListWidget* _spriteBankListWidget = nullptr;
};
