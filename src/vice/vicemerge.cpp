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

#include "vice/vicemerge.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <QColor>
#include <QImage>
#include <QPoint>
#include <QRgb>
#include <QSize>
#include <QString>
#include <QUndoStack>
#include <QtGlobal>

#include "core/documentimagerenderer.h"
#include "core/hardwareprofile.h"
#include "core/result.h"
#include "palette.h"
#include "state.h"
#include "vice/viceripper.h"

namespace {

// Mapping from VIC-II background/multicolor register slots ($D021..$D024) to
// VChar64 State::Pen indices (intentionally skipping State::PEN_FOREGROUND == 3).
constexpr std::array<int, 4> kVicBgPens {
    State::PEN_BACKGROUND,
    State::PEN_MULTICOLOR1,
    State::PEN_MULTICOLOR2,
    State::PEN_BACKGROUND3,
};

// Returns true when an optional cooperative cancellation flag has been raised.
[[nodiscard]] inline bool IsCanceled(const std::atomic<bool>* cancel_flag) noexcept
{
    return cancel_flag != nullptr && cancel_flag->load(std::memory_order_relaxed);
}

// RAII guard pairing QUndoStack::beginMacro() and endMacro() so an open macro
// can never leak even if an allocation fails mid-merge.
class ScopedUndoMacro {
public:
    ScopedUndoMacro(QUndoStack* stack, const QString& text)
        : stack_(stack)
    {
        if (stack_ != nullptr) {
            stack_->beginMacro(text);
        }
    }

    ScopedUndoMacro(const ScopedUndoMacro&) = delete;
    ScopedUndoMacro& operator=(const ScopedUndoMacro&) = delete;

    ~ScopedUndoMacro()
    {
        if (stack_ != nullptr) {
            stack_->endMacro();
        }
    }

private:
    QUndoStack* stack_ = nullptr;
};

// Returns true when `selection` creates a new self-contained bank (optionally
// paired with a new map tab), which permits heterogeneous VIC-II modes (e.g.,
// adding a Bitmap picture bank + map tab into a Text project).
[[nodiscard]] bool IsCrossModeNewBankMerge(const vchar64::ViceMergeSelection& selection) noexcept
{
    return selection.importCharset
        && (selection.charsetMode == vchar64::ViceCharsetMergeMode::kAddNewBank)
        && (!selection.importMap || selection.mapMode == vchar64::ViceMapMergeMode::kAddNewMapTab);
}

// Validates all selection constraints, mode compatibility, buffer dimensions,
// and map/bank capacity limits before opening a QUndoStack macro. Returns ok()
// when the merge can proceed safely, or an error describing the first violation.
[[nodiscard]] vchar64::Result<void> ValidateMergeRequest(
    const State& target,
    const vchar64::ViceMergePayload& payload,
    const vchar64::ViceMergeSelection& selection,
    const vchar64::ViceMergeCompatibility& compatibility)
{
    const bool any_selected = selection.importCharset
        || selection.importTileset
        || selection.importMaterials
        || selection.importMap
        || selection.importVicColors;
    if (!any_selected) {
        return vchar64::Result<void>::err(
            vchar64::ErrorCode::UnsupportedFormat,
            QStringLiteral("No assets selected to import from VICE snapshot."));
    }

    const bool cross_mode_new_bank = IsCrossModeNewBankMerge(selection);

    if (selection.importCharset && !compatibility.canMergeCharset && !cross_mode_new_bank) {
        const QString reason = compatibility.incompatibilityReason.isEmpty()
            ? QStringLiteral("Charset cannot be merged into the current project mode.")
            : compatibility.incompatibilityReason;
        return vchar64::Result<void>::err(vchar64::ErrorCode::UnsupportedFormat, reason);
    }

    if (selection.importTileset && !compatibility.canMergeTileset && !cross_mode_new_bank) {
        const QString reason = compatibility.incompatibilityReason.isEmpty()
            ? QStringLiteral("Tileset cannot be merged into the current project mode.")
            : compatibility.incompatibilityReason;
        return vchar64::Result<void>::err(vchar64::ErrorCode::UnsupportedFormat, reason);
    }

    if (selection.importMaterials && !compatibility.canMergeMaterials && !cross_mode_new_bank) {
        const QString reason = compatibility.incompatibilityReason.isEmpty()
            ? QStringLiteral("Character materials cannot be merged into the current project mode.")
            : compatibility.incompatibilityReason;
        return vchar64::Result<void>::err(vchar64::ErrorCode::UnsupportedFormat, reason);
    }

    const bool map_compatible = compatibility.canMergeMap
        || (selection.importTileset && compatibility.canMergeTileset && compatibility.canMergeMapIfTilesetImported)
        || cross_mode_new_bank;
    if (selection.importMap && !map_compatible) {
        const QString reason = compatibility.incompatibilityReason.isEmpty()
            ? QStringLiteral("Map cannot be merged into the current project mode or tile layout.")
            : compatibility.incompatibilityReason;
        return vchar64::Result<void>::err(vchar64::ErrorCode::UnsupportedFormat, reason);
    }

    // Cross-mode new-bank merges evaluate VIC-II color eligibility against
    // `payload.characterMode` (the created bank's mode) rather than Bank 0's
    // active mode, allowing Text MC imports into Bitmap Hi-Res projects while
    // rejecting Bitmap Hi-Res VIC registers.
    const State::CharacterMode effective_mode = cross_mode_new_bank
        ? payload.characterMode
        : target.characterMode();
    if (selection.importVicColors && effective_mode == State::CHARACTER_MODE_BITMAP_HIRES) {
        const QString reason = (!cross_mode_new_bank && !compatibility.incompatibilityReason.isEmpty())
            ? compatibility.incompatibilityReason
            : QStringLiteral("Bitmap Hi-Res mode does not use VIC-II background registers ($D021-$D024).");
        return vchar64::Result<void>::err(vchar64::ErrorCode::UnsupportedFormat, reason);
    }
    const bool effective_is_bitmap = State::isBitmapMode(effective_mode);
    const size_t max_charset_bytes = static_cast<size_t>(State::maxChars(effective_mode)) * 8U;

    if (selection.importCharset) {
        if (cross_mode_new_bank && effective_is_bitmap) {
            if (payload.charset.empty()
                || (payload.charset.size() % 8U) != 0U
                || payload.charset.size() > max_charset_bytes) {
                return vchar64::Result<void>::err(
                    vchar64::ErrorCode::InvalidDimensions,
                    QStringLiteral("VICE Bitmap charset buffer size (%1 bytes) is out of valid bounds (8..%2 bytes).")
                        .arg(payload.charset.size())
                        .arg(max_charset_bytes));
            }
        } else {
            const size_t expected_charset_bytes = cross_mode_new_bank
                ? static_cast<size_t>(State::CHAR_BUFFER_SIZE)
                : target.charset().size();
            if (payload.charset.size() != expected_charset_bytes) {
                return vchar64::Result<void>::err(
                    vchar64::ErrorCode::InvalidDimensions,
                    QStringLiteral("VICE charset buffer size (%1 bytes) does not match target project charset size (%2 bytes).")
                        .arg(payload.charset.size())
                        .arg(expected_charset_bytes));
            }
        }
    }

    if (selection.importCharset) {
        const size_t expected_extra_bytes = cross_mode_new_bank
            ? payload.charset.size()
            : target.charset().size();
        for (size_t i = 0U; i < payload.extraCharsetBanks.size(); ++i) {
            const vchar64::ViceExtraCharsetBank& extra = payload.extraCharsetBanks[i];
            if (extra.charset.size() != expected_extra_bytes) {
                return vchar64::Result<void>::err(
                    vchar64::ErrorCode::InvalidDimensions,
                    QStringLiteral("Extra VICE charset #%1 buffer size (%2 bytes) does not match expected charset size (%3 bytes).")
                        .arg(i + 1U)
                        .arg(extra.charset.size())
                        .arg(expected_extra_bytes));
            }
        }
        const vchar64::Result<void> bank_capacity = vchar64::CheckViceMergeBankCapacity(target, payload, selection);
        if (!bank_capacity.isOk()) {
            return bank_capacity;
        }
    }

    const bool adds_primary_bank = selection.importCharset
        && (selection.charsetMode == vchar64::ViceCharsetMergeMode::kAddNewBank);
    const bool apply_bitmap_arbitrary_tileset = adds_primary_bank
        && !selection.importTileset
        && effective_is_bitmap
        && (payload.tileProperties.layoutMode == State::TILE_LAYOUT_ARBITRARY);

    if (selection.importTileset || apply_bitmap_arbitrary_tileset) {
        const State::TileProperties& tile_properties = payload.tileProperties;
        if (!State::isValidTileProperties(tile_properties, effective_mode)) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("VICE tileset properties (%1x%2, layout=%3, interleaved=%4, count=%5) are out of valid bounds.")
                    .arg(tile_properties.size.width())
                    .arg(tile_properties.size.height())
                    .arg(static_cast<int>(tile_properties.layoutMode))
                    .arg(tile_properties.interleaved)
                    .arg(tile_properties.tileCount));
        }
        if (tile_properties.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
            const size_t expected_entries = static_cast<size_t>(tile_properties.tileCount)
                * static_cast<size_t>(tile_properties.size.width())
                * static_cast<size_t>(tile_properties.size.height());
            if (payload.tileTable.size() != expected_entries) {
                return vchar64::Result<void>::err(
                    vchar64::ErrorCode::InvalidDimensions,
                    QStringLiteral("VICE arbitrary tile table size (%1) does not match %2 tiles of %3x%4.")
                        .arg(payload.tileTable.size())
                        .arg(tile_properties.tileCount)
                        .arg(tile_properties.size.width())
                        .arg(tile_properties.size.height()));
            }
            const int char_limit = adds_primary_bank
                ? std::max(1, static_cast<int>(payload.charset.size() / 8U))
                : target.activeCharCount();
            for (const uint16_t entry : payload.tileTable) {
                if (static_cast<int>(entry) >= char_limit) {
                    return vchar64::Result<void>::err(
                        vchar64::ErrorCode::InvalidDimensions,
                        QStringLiteral("VICE arbitrary tile table references out-of-range character index %1 (limit %2).")
                            .arg(entry)
                            .arg(char_limit));
                }
            }
        }
    }

    if (selection.importMap) {
        const int map_width = payload.mapSize.width();
        const int map_height = payload.mapSize.height();
        if (map_width < 1 || map_width > State::kMaxMapDim
            || map_height < 1 || map_height > State::kMaxMapDim) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("VICE map dimensions (%1x%2) are out of valid bounds.")
                    .arg(map_width)
                    .arg(map_height));
        }

        const uint64_t expected_cell_count = static_cast<uint64_t>(map_width)
            * static_cast<uint64_t>(map_height);
        if (expected_cell_count > static_cast<uint64_t>(State::kMaxMapCells)
            || payload.mapCells.size() != static_cast<size_t>(expected_cell_count)) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("VICE map cell buffer size (%1) does not match %2x%3 dimensions.")
                    .arg(payload.mapCells.size())
                    .arg(map_width)
                    .arg(map_height));
        }
        if (!payload.screenColorCells.empty()
            && payload.screenColorCells.size() != static_cast<size_t>(expected_cell_count)) {
            return vchar64::Result<void>::err(
                vchar64::ErrorCode::InvalidDimensions,
                QStringLiteral("VICE screen-color buffer size (%1) does not match %2x%3 dimensions.")
                    .arg(payload.screenColorCells.size())
                    .arg(map_width)
                    .arg(map_height));
        }

        const vchar64::Result<void> map_capacity = vchar64::CheckViceMergeMapCapacity(
            target,
            payload.mapSize,
            selection.mapMode);
        if (!map_capacity.isOk()) {
            return map_capacity;
        }
    }

    return vchar64::Result<void>::ok();
}

// Applies the pre-validated map merge either by appending a new heterogeneous
// map tab or by resizing (if needed) and overwriting the active map's cells
// without altering target's foreground color mode.
void ApplyMapMerge(
    State& target,
    const vchar64::ViceMergePayload& payload,
    const vchar64::ViceMergeSelection& selection,
    int primary_bank_index,
    vchar64::ImportReport& report)
{
    const int map_width = payload.mapSize.width();
    const int map_height = payload.mapSize.height();
    const size_t expected_cells = static_cast<size_t>(map_width)
        * static_cast<size_t>(map_height);

    if (selection.mapMode == vchar64::ViceMapMergeMode::kAddNewMapTab) {
        const int target_bank = (primary_bank_index >= 0 && primary_bank_index < target.bankCount())
            ? primary_bank_index
            : target.activeBankIndex();
        const uint16_t max_tile = static_cast<uint16_t>(std::max(0, target.maxTilesForBank(target_bank) - 1));
        State::MapBuffer clamped_cells(expected_cells, 0U);
        for (size_t cell_index = 0U; cell_index < expected_cells; ++cell_index) {
            clamped_cells[cell_index] = std::min<uint16_t>(payload.mapCells[cell_index], max_tile);
        }

        State::ColorMapBuffer staged_colors;
        if (!payload.colorCells.empty()) {
            staged_colors.assign(expected_cells, State::TILE_COLORS_DEFAULT);
            const size_t copy_count = std::min(expected_cells, payload.colorCells.size());
            for (size_t cell_index = 0U; cell_index < copy_count; ++cell_index) {
                staged_colors[cell_index] = static_cast<uint8_t>(payload.colorCells[cell_index] & 0x0FU);
            }
        }

        State::ScreenColorMapBuffer staged_screen_colors;
        if (target.isBitmapModeForBank(target_bank) && !payload.screenColorCells.empty()) {
            staged_screen_colors.assign(expected_cells, State::kDefaultScreenColor);
            const size_t copy_count = std::min(expected_cells, payload.screenColorCells.size());
            std::copy_n(payload.screenColorCells.data(), copy_count, staged_screen_colors.data());
        }

        target.addImportedMap(
            payload.mapSize,
            std::move(clamped_cells),
            std::move(staged_colors),
            std::move(staged_screen_colors),
            selection.newMapName,
            target_bank);
    } else {
        if (target.getMapSize() != payload.mapSize) {
            target.setActiveMapSize(payload.mapSize);
        }

        const bool apply_screen_colors = target.isBitmapModeForMap(target.getMapIndex())
            && !payload.screenColorCells.empty();
        std::vector<State::MapCellEdit> cell_edits;
        cell_edits.reserve(expected_cells);
        for (int row = 0; row < map_height; ++row) {
            for (int col = 0; col < map_width; ++col) {
                const size_t cell_index = static_cast<size_t>(row) * static_cast<size_t>(map_width)
                    + static_cast<size_t>(col);
                State::MapCellEdit edit;
                edit.coord = QPoint(col, row);
                // Pass raw tile indices so `State::mapPaintCells()` clamps each
                // cell against its bound bank's tile count rather than a stale
                // or unrelated active bank.
                edit.tile = payload.mapCells[cell_index];
                if (cell_index < payload.colorCells.size()) {
                    edit.applyColor = true;
                    edit.color = static_cast<uint8_t>(payload.colorCells[cell_index] & 0x0FU);
                }
                if (apply_screen_colors && cell_index < payload.screenColorCells.size()) {
                    edit.applyScreenColor = true;
                    edit.screenColor = payload.screenColorCells[cell_index];
                }
                cell_edits.push_back(edit);
            }
        }
        // Disable undo-command merging so a VICE map replacement never coalesces
        // with an adjacent interactive brush stroke on the undo stack.
        const bool is_mergeable = false;
        target.mapPaintCells(
            cell_edits,
            is_mergeable,
            QStringLiteral("Replace Active Map from VICE"));
    }

    report.bytesRead += static_cast<qint64>(expected_cells);
}

// Normalizes raw 4-bit character materials to match State::replaceCharMaterials().
// Returns an empty vector when all masked entries are zero, or a `char_limit`-sized
// buffer of masked 4-bit material values otherwise.
[[nodiscard]] std::vector<uint8_t> NormalizeCharMaterials(
    const std::vector<uint8_t>& raw_materials,
    size_t char_limit)
{
    std::vector<uint8_t> normalized;
    const size_t copy_count = std::min(raw_materials.size(), char_limit);
    bool any_non_zero = false;
    for (size_t i = 0U; i < copy_count; ++i) {
        if ((raw_materials[i] & State::kMaxCharMaterial) != 0U) {
            any_non_zero = true;
            break;
        }
    }
    if (!any_non_zero) {
        return normalized;
    }
    normalized.assign(char_limit, uint8_t { 0U });
    for (size_t i = 0U; i < copy_count; ++i) {
        normalized[i] = static_cast<uint8_t>(raw_materials[i] & State::kMaxCharMaterial);
    }
    return normalized;
}

// Returns true when replacing target's tileset with payload will push a command.
[[nodiscard]] bool WillTilesetMergeMutate(
    const State& target,
    const vchar64::ViceMergePayload& payload)
{
    if (target.getTileProperties() != payload.tileProperties) {
        return true;
    }
    if (payload.tileProperties.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
        if (target.tileTable() != payload.tileTable) {
            return true;
        }
    } else if (!target.tileTable().empty()) {
        return true;
    }
    if (payload.hasExplicitTileOrCharColors) {
        if (payload.foregroundColorMode == State::FOREGROUND_COLOR_PER_TILE
            || payload.foregroundColorMode == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
            if (target.getForegroundColorMode() != payload.foregroundColorMode) {
                return true;
            }
        }
        if (!payload.tileColors.empty()) {
            const size_t copy_count = std::min(payload.tileColors.size(), target.tileColors().size());
            for (size_t i = 0U; i < copy_count; ++i) {
                if (target.tileColors()[i] != static_cast<uint8_t>(payload.tileColors[i] & 0x0FU)) {
                    return true;
                }
            }
        }
        if (!payload.charColors.empty()) {
            const size_t copy_count = std::min(payload.charColors.size(), target.charColors().size());
            for (size_t i = 0U; i < copy_count; ++i) {
                if (target.charColors()[i] != static_cast<uint8_t>(payload.charColors[i] & 0x0FU)) {
                    return true;
                }
            }
        }
    }
    return false;
}

// Returns true when ApplyVicColorMerge() will change at least one pen on target.
[[nodiscard]] bool WillVicColorMergeMutate(
    const State& target,
    const vchar64::ViceMergePayload& payload,
    bool vic_colors_bg_only)
{
    if (vic_colors_bg_only) {
        return target.getColorForPen(State::PEN_BACKGROUND)
            != static_cast<int>(payload.vicBgColors[0] & 0x0FU);
    }

    for (size_t slot = 0U; slot < kVicBgPens.size(); ++slot) {
        if (target.getColorForPen(kVicBgPens[slot])
            != static_cast<int>(payload.vicBgColors[slot] & 0x0FU)) {
            return true;
        }
    }
    return false;
}

// Applies VIC-II background/multicolor register colors ($D021..$D024), limited
// strictly to $D021 when the effective merge mode is Bitmap Multicolor.
void ApplyVicColorMerge(
    State& target,
    const vchar64::ViceMergePayload& payload,
    bool vic_colors_bg_only)
{
    if (vic_colors_bg_only) {
        target.setColorForPen(
            State::PEN_BACKGROUND,
            static_cast<int>(payload.vicBgColors[0] & 0x0FU));
        return;
    }

    for (size_t slot = 0U; slot < kVicBgPens.size(); ++slot) {
        target.setColorForPen(
            kVicBgPens[slot],
            static_cast<int>(payload.vicBgColors[slot] & 0x0FU));
    }
}

} // namespace

namespace vchar64 {

ViceMergeCompatibility CheckViceMergeCompatibility(
    const State& target,
    const ViceMergePayload& payload)
{
    ViceMergeCompatibility compatibility;
    if (target.hardwarePlatform() != HardwarePlatform::kC64VicII) {
        const HardwareProfile& profile = target.hardwareProfile();
        compatibility.compatibilityWarning = QStringLiteral(
            "Target project uses %1; C64 VIC-II snapshot colors and character conventions may differ.")
                                                 .arg(QString::fromLatin1(profile.displayName));
    }

    if (target.isBitmapMode()) {
        compatibility.canMergeCharset = false;
        compatibility.canMergeTileset = false;
        compatibility.canMergeMaterials = false;
        compatibility.canMergeMap = false;
        compatibility.canMergeMapIfTilesetImported = false;
        if (target.isBitmapHiResMode()) {
            compatibility.canMergeVicColors = false;
            compatibility.vicColorsBgOnly = false;
            compatibility.incompatibilityReason = QStringLiteral(
                "Bitmap Hi-Res projects cannot merge charsets, tilesets, materials, maps, or VIC-II background registers ($D021-$D024).");
        } else {
            compatibility.canMergeVicColors = true;
            compatibility.vicColorsBgOnly = true;
            compatibility.incompatibilityReason = QStringLiteral(
                "Bitmap Multicolor projects cannot merge charsets, tilesets, materials, or maps; only $D021 background color can be merged.");
        }
        return compatibility;
    }

    const bool source_is_bitmap = payload.isBitmapSource || State::isBitmapMode(payload.characterMode);
    if (source_is_bitmap) {
        compatibility.canMergeCharset = false;
        compatibility.canMergeTileset = false;
        compatibility.canMergeMaterials = false;
        compatibility.canMergeMap = false;
        compatibility.canMergeMapIfTilesetImported = false;
        compatibility.canMergeVicColors = true;
        compatibility.vicColorsBgOnly = false;
        compatibility.incompatibilityReason = QStringLiteral(
            "40x25 Bitmap Picture Rip cannot merge its bitmap or map into a Text/ECM project; use Create New Project or merge only VIC colors.");
        return compatibility;
    }

    const bool target_is_ecm = target.isExtendedColorMode();
    const bool source_is_ecm = (payload.characterMode == State::CHARACTER_MODE_EXTENDED_COLOR);
    if (target_is_ecm != source_is_ecm) {
        compatibility.canMergeCharset = false;
        compatibility.canMergeTileset = false;
        compatibility.canMergeMaterials = false;
        compatibility.canMergeMap = false;
        compatibility.canMergeMapIfTilesetImported = false;
        compatibility.canMergeVicColors = true;
        compatibility.vicColorsBgOnly = false;
        compatibility.incompatibilityReason = target_is_ecm
            ? QStringLiteral(
                  "Standard 256-character snapshots cannot merge charsets, tilesets, materials, or maps into an Extended Color Mode (64-char ECM) project; use Create New Project or merge only VIC colors.")
            : QStringLiteral(
                  "Extended Color Mode (64-char ECM) snapshots cannot merge charsets, tilesets, materials, or maps into a standard 256-character project; use Create New Project or merge only VIC colors.");
        return compatibility;
    }

    const State::TileProperties target_tile_properties = target.getTileProperties();
    const State::TileProperties& source_tile_properties = payload.tileProperties;
    if (source_tile_properties.size.width() < 1
        || source_tile_properties.size.height() < 1
        || source_tile_properties.size.width() > State::MAX_TILE_WIDTH
        || source_tile_properties.size.height() > State::MAX_TILE_HEIGHT) {
        compatibility.canMergeTileset = false;
        compatibility.canMergeMap = false;
        compatibility.canMergeMapIfTilesetImported = false;
        compatibility.incompatibilityReason = QStringLiteral(
            "Snapshot tile dimensions (%1x%2) are out of valid bounds.")
                                                  .arg(source_tile_properties.size.width())
                                                  .arg(source_tile_properties.size.height());
        return compatibility;
    }

    if (target_tile_properties.size != source_tile_properties.size) {
        compatibility.canMergeMap = false;
        compatibility.canMergeMapIfTilesetImported = true;
        compatibility.incompatibilityReason = QStringLiteral(
            "Map tile size mismatch: snapshot map uses %1x%2 tiles while the current project uses %3x%4 tiles (check Tileset too to replace the project tileset).")
                                                  .arg(source_tile_properties.size.width())
                                                  .arg(source_tile_properties.size.height())
                                                  .arg(target_tile_properties.size.width())
                                                  .arg(target_tile_properties.size.height());
        return compatibility;
    }

    const bool is_source_multi_char = (source_tile_properties.size.width() * source_tile_properties.size.height() > 1)
        || (source_tile_properties.layoutMode == State::TILE_LAYOUT_FORMULA_SHEET)
        || (source_tile_properties.interleaved != 1);
    if (is_source_multi_char) {
        if (source_tile_properties.layoutMode != target_tile_properties.layoutMode) {
            compatibility.canMergeMap = false;
            compatibility.canMergeMapIfTilesetImported = true;
            if (source_tile_properties.layoutMode == State::TILE_LAYOUT_ARBITRARY) {
                compatibility.incompatibilityReason = QStringLiteral(
                    "Multi-character (%1x%2) Arbitrary Tile Table maps require an Arbitrary tileset project (check Tileset too to replace the project tileset).")
                                                          .arg(source_tile_properties.size.width())
                                                          .arg(source_tile_properties.size.height());
            } else {
                compatibility.incompatibilityReason = QStringLiteral(
                    "Map tile layout mismatch for %1x%2 tiles (check Tileset too to replace the project tileset).")
                                                          .arg(source_tile_properties.size.width())
                                                          .arg(source_tile_properties.size.height());
            }
            return compatibility;
        }
        if (source_tile_properties.layoutMode != State::TILE_LAYOUT_ARBITRARY
            && source_tile_properties.interleaved != target_tile_properties.interleaved) {
            compatibility.canMergeMap = false;
            compatibility.canMergeMapIfTilesetImported = true;
            compatibility.incompatibilityReason = QStringLiteral(
                "Map tile stride mismatch: snapshot uses stride %1 while the current project uses stride %2 (check Tileset too to replace the project tileset).")
                                                      .arg(source_tile_properties.interleaved)
                                                      .arg(target_tile_properties.interleaved);
            return compatibility;
        }
    }

    return compatibility;
}

Result<void> CheckViceMergeBankCapacity(
    const State& target,
    const ViceMergePayload& payload,
    const ViceMergeSelection& selection)
{
    return CheckViceMergeBankCapacity(
        target,
        static_cast<int>(payload.extraCharsetBanks.size()),
        selection);
}

Result<void> CheckViceMergeBankCapacity(
    const State& target,
    int extra_bank_count,
    const ViceMergeSelection& selection)
{
    if (!selection.importCharset) {
        return Result<void>::ok();
    }
    const int primary_new = (selection.charsetMode == ViceCharsetMergeMode::kAddNewBank) ? 1 : 0;
    const int new_banks = primary_new + std::max(0, extra_bank_count);
    if (new_banks <= 0) {
        return Result<void>::ok();
    }
    if (!target.supportsCharsetBanks()) {
        return Result<void>::err(
            ErrorCode::UnsupportedFormat,
            QStringLiteral("Current project mode does not support multiple Charset/Tileset banks."));
    }
    if (target.bankCount() + new_banks > State::kMaxCharsetBanks) {
        return Result<void>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Cannot add %1 charset bank(s): project limit of %2 banks would be exceeded (currently %3).")
                .arg(new_banks)
                .arg(State::kMaxCharsetBanks)
                .arg(target.bankCount()));
    }
    return Result<void>::ok();
}

Result<void> CheckViceMergeMapCapacity(
    const State& target,
    const QSize& map_size,
    ViceMapMergeMode map_mode)
{
    const int map_width = map_size.width();
    const int map_height = map_size.height();
    if (map_width < 1 || map_width > State::kMaxMapDim
        || map_height < 1 || map_height > State::kMaxMapDim) {
        return Result<void>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("VICE map dimensions (%1x%2) are out of valid bounds.")
                .arg(map_width)
                .arg(map_height));
    }
    if (map_mode == ViceMapMergeMode::kAddNewMapTab) {
        if (!target.canAddMap(map_size)) {
            return Result<void>::err(
                ErrorCode::InvalidDimensions,
                QStringLiteral("Cannot add a new %1x%2 map tab: project map count or total cell limit reached.")
                    .arg(map_width)
                    .arg(map_height));
        }
    } else if (!target.canResizeActiveMapTo(map_size)) {
        return Result<void>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("Cannot resize active map to %1x%2: project total cell limit exceeded.")
                .arg(map_width)
                .arg(map_height));
    }
    return Result<void>::ok();
}

Result<ImportReport> ApplyViceMergeToState(
    State& target,
    const ViceMergePayload& payload,
    const ViceMergeSelection& selection)
{
    const ViceMergeCompatibility compatibility = CheckViceMergeCompatibility(target, payload);
    const Result<void> validation = ValidateMergeRequest(target, payload, selection, compatibility);
    if (!validation.isOk()) {
        return Result<ImportReport>::err(validation.error().code, validation.error().detail);
    }

    ImportReport report;
    if (!compatibility.compatibilityWarning.isEmpty()) {
        report.warnings.append(compatibility.compatibilityWarning);
    }

    // Pre-check whether any selected section will actually push a QUndoCommand
    // onto target BEFORE opening ScopedUndoMacro, preventing empty Qt 6 undo
    // entries that dirty clean documents and wipe Redo history. When adding a
    // new bank or mutating tileset/map, downstream checks defer to execution
    // time because bank/tileset/map updates change active overrides and bounds.
    const bool adds_primary_bank = selection.importCharset
        && (selection.charsetMode == ViceCharsetMergeMode::kAddNewBank);
    const bool adds_extra_banks = selection.importCharset
        && !payload.extraCharsetBanks.empty();
    const bool replace_primary_charset = selection.importCharset
        && !adds_primary_bank
        && (payload.charset != target.charset());
    const bool charset_mutates = adds_primary_bank || adds_extra_banks || replace_primary_charset;
    const bool tileset_mutates = selection.importTileset
        && (adds_primary_bank || WillTilesetMergeMutate(target, payload));
    const size_t materials_char_limit = adds_primary_bank
        ? std::max<size_t>(1U, payload.charset.size() / 8U)
        : static_cast<size_t>(target.activeCharCount());
    const std::vector<uint8_t> normalized_materials = selection.importMaterials
        ? NormalizeCharMaterials(payload.charMaterials, materials_char_limit)
        : std::vector<uint8_t> { };
    const bool materials_mutates = selection.importMaterials
        && (adds_primary_bank ? !normalized_materials.empty() : (normalized_materials != target.charMaterials()));
    // Derive `$D021`-only masking from `effective_mode` so merging a Bitmap MC
    // snapshot into a Text MC project never overwrites `$D022-$D024`.
    const bool cross_mode_new_bank = IsCrossModeNewBankMerge(selection);
    const State::CharacterMode effective_mode = cross_mode_new_bank
        ? payload.characterMode
        : target.characterMode();
    const bool vic_colors_bg_only = (effective_mode == State::CHARACTER_MODE_BITMAP_MULTICOLOR);

    const bool map_mutates = selection.importMap;
    const bool vic_colors_mutates = selection.importVicColors
        && (map_mutates || WillVicColorMergeMutate(target, payload, vic_colors_bg_only));

    const bool will_mutate = charset_mutates
        || tileset_mutates
        || materials_mutates
        || map_mutates
        || vic_colors_mutates;
    if (!will_mutate) {
        return Result<ImportReport>::ok(std::move(report));
    }

    ScopedUndoMacro undo_macro(target.undoStack(), QStringLiteral("Import from VICE Snapshot"));

    int primary_bank_index = target.activeBankIndex();

    const bool apply_bitmap_arbitrary_tileset = adds_primary_bank
        && !selection.importTileset
        && State::isBitmapMode(payload.characterMode)
        && (payload.tileProperties.layoutMode == State::TILE_LAYOUT_ARBITRARY);

    // 1. Primary charset: either add a new bank (becoming active) or replace
    //    the active bank's glyph bytes while preserving metadata and maps.
    if (adds_primary_bank) {
        const bool payload_is_bitmap = State::isBitmapMode(payload.characterMode);
        const std::optional<State::CharacterMode> bank_mode = payload.characterMode;
        std::optional<State::ForegroundColorMode> bank_fg_mode;
        if (payload_is_bitmap || selection.importTileset) {
            bank_fg_mode = payload.foregroundColorMode;
        } else if (selection.importMap && !payload.colorCells.empty()) {
            // Preserve per-cell $D800 map colors on the new bank without
            // stamping unimported PER_TILE / PER_CHAR_DEF tileset color modes.
            if (payload.foregroundColorMode == State::FOREGROUND_COLOR_PER_TILE
                || payload.foregroundColorMode == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
                bank_fg_mode = State::FOREGROUND_COLOR_PER_CHAR;
            } else {
                bank_fg_mode = payload.foregroundColorMode;
            }
        }

        std::optional<State::TileProperties> bank_tile_properties;
        if (payload_is_bitmap || selection.importTileset) {
            bank_tile_properties = State::isValidTileProperties(payload.tileProperties, payload.characterMode)
                ? std::optional<State::TileProperties>(payload.tileProperties)
                : std::optional<State::TileProperties>(
                      State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 });
        } else {
            // Never create an Arbitrary bank with an all-zero tile table when
            // no tileset was imported; keep compatible Formulaic geometry or
            // fall back cleanly to 1x1 Formulaic.
            const State::TileProperties current_tile_properties = target.getTileProperties();
            if (cross_mode_new_bank
                && selection.importMap
                && !compatibility.canMergeMap
                && payload.tileProperties.layoutMode != State::TILE_LAYOUT_ARBITRARY
                && State::isValidTileProperties(payload.tileProperties, payload.characterMode)) {
                bank_tile_properties = payload.tileProperties;
            } else if (current_tile_properties.layoutMode != State::TILE_LAYOUT_ARBITRARY
                && State::isValidTileProperties(current_tile_properties, payload.characterMode)) {
                bank_tile_properties = current_tile_properties;
            } else {
                bank_tile_properties = State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 };
            }
        }
        primary_bank_index = target.addCharsetBank(
            payload.primaryCharsetBankName,
            /*duplicateFromBank=*/-1,
            &payload.charset,
            /*assignToMap=*/-1,
            /*assignToRoom=*/-1,
            bank_mode,
            bank_fg_mode,
            bank_tile_properties);
        report.bytesRead += static_cast<qint64>(payload.charset.size());
    } else if (replace_primary_charset) {
        target.replaceCharset(payload.charset);
        report.bytesRead += static_cast<qint64>(payload.charset.size());
    }

    // 2. Tileset replacement on the active bank (`primary_bank_index`, running
    //    before map merge so newly imported maps target the incoming tile
    //    geometry and tile count). Also populates Arbitrary Bitmap Picture Rip
    //    tile tables ({0..999}) when creating a new Bitmap bank with
    //    importTileset unchecked.
    if (selection.importTileset && WillTilesetMergeMutate(target, payload)) {
        const State::TileColorsBuffer* tile_colors = (payload.hasExplicitTileOrCharColors && !payload.tileColors.empty())
            ? &payload.tileColors
            : nullptr;
        const State::CharColorsBuffer* char_colors = (payload.hasExplicitTileOrCharColors && !payload.charColors.empty())
            ? &payload.charColors
            : nullptr;
        const bool apply_foreground_mode = payload.hasExplicitTileOrCharColors
            && (payload.foregroundColorMode == State::FOREGROUND_COLOR_PER_TILE
                || payload.foregroundColorMode == State::FOREGROUND_COLOR_PER_CHAR_DEF);
        const State::ForegroundColorMode* foreground_mode = apply_foreground_mode
            ? &payload.foregroundColorMode
            : nullptr;
        target.replaceTileset(
            payload.tileProperties,
            payload.tileTable,
            tile_colors,
            char_colors,
            foreground_mode);
        report.bytesRead += static_cast<qint64>(payload.tileTable.size());
    } else if (apply_bitmap_arbitrary_tileset && target.tileTable() != payload.tileTable) {
        target.replaceTileset(
            payload.tileProperties,
            payload.tileTable,
            nullptr,
            nullptr,
            nullptr);
        report.bytesRead += static_cast<qint64>(payload.tileTable.size());
    }

    // 3. Character materials replacement (4-bit per-char collision/property tags)
    //    on `primary_bank_index`.
    if (selection.importMaterials && normalized_materials != target.charMaterials()) {
        target.replaceCharMaterials(normalized_materials);
        report.bytesRead += static_cast<qint64>(normalized_materials.size());
    }

    // 4. Map merge (runs BEFORE VIC colors so newly added tabs update base project pens
    //    instead of mutating a previous map's MapColorOverride). When replacing the active
    //    map, bind it to `primary_bank_index` (matching what CheckViceMergeCompatibility()
    //    validated against `_activeBankIndex`) and clear stale room bank overrides BEFORE
    //    painting cells so `mapPaintCells()` clamps against `primary_bank_index` rather
    //    than a previous bank. New map tabs bind to `primary_bank_index` atomically inside
    //    `addImportedMap()`.
    if (selection.importMap) {
        if (selection.mapMode == ViceMapMergeMode::kReplaceActiveMap
            && target.supportsCharsetBanks()
            && primary_bank_index >= 0) {
            const int active_map_index = target.getMapIndex();
            const bool bank_changed = (target.mapBankIndex(active_map_index) != primary_bank_index);
            if ((bank_changed || adds_primary_bank || selection.importCharset || selection.importTileset)
                && target.hasRoomBankOverrides(active_map_index)) {
                target.clearRoomBankOverridesForMap(active_map_index);
            }
            if (bank_changed) {
                target.setMapBankIndex(active_map_index, primary_bank_index);
            }
        }
        ApplyMapMerge(target, payload, selection, primary_bank_index, report);
    }

    // 5. VIC-II background/multicolor registers ($D021..$D024, or $D021 only in Bitmap Multicolor).
    if (selection.importVicColors) {
        ApplyVicColorMerge(target, payload, vic_colors_bg_only);
    }

    // 6. Additional opt-in charsets appended as clean charset-only banks.
    //    Runs after tileset updates so extra banks inherit the final primary
    //    bank geometry, mode, and arbitrary tile table, then restores active
    //    bank focus to `primary_bank_index`.
    if (adds_extra_banks) {
        const State::CharacterMode extra_bank_mode = target.characterModeForBank(primary_bank_index);
        const State::ForegroundColorMode extra_bank_fg_mode = target.foregroundColorModeForBank(primary_bank_index);
        const State::TileProperties extra_bank_tile_properties = target.tilePropertiesForBank(primary_bank_index);
        // Copy by value before addCharsetBank() swaps live active-bank buffers.
        const std::vector<uint16_t> extra_bank_tile_table
            = (extra_bank_tile_properties.layoutMode == State::TILE_LAYOUT_ARBITRARY)
            ? target.getTileTableForBank(primary_bank_index)
            : std::vector<uint16_t> { };
        for (const ViceExtraCharsetBank& extra_bank : payload.extraCharsetBanks) {
            const int added_bank_index = target.addCharsetBank(
                extra_bank.name,
                /*duplicateFromBank=*/-1,
                &extra_bank.charset,
                /*assignToMap=*/-1,
                /*assignToRoom=*/-1,
                extra_bank_mode,
                extra_bank_fg_mode,
                extra_bank_tile_properties);
            if (added_bank_index >= 0
                && extra_bank_tile_properties.layoutMode == State::TILE_LAYOUT_ARBITRARY
                && !extra_bank_tile_table.empty()
                && target.tileTable() != extra_bank_tile_table) {
                target.replaceTileset(
                    extra_bank_tile_properties,
                    extra_bank_tile_table,
                    nullptr,
                    nullptr,
                    nullptr);
            }
            report.bytesRead += static_cast<qint64>(extra_bank.charset.size());
        }
        if (primary_bank_index >= 0 && primary_bank_index < target.bankCount()) {
            target.setActiveBankIndex(primary_bank_index);
        }
    }

    return Result<ImportReport>::ok(std::move(report));
}

std::vector<ViceMapCandidate> ScanViceMapCandidates(
    const uint8_t* ram_64k,
    int max_tile_index,
    const std::vector<std::pair<int, int>>& exclude_ranges,
    int max_candidates,
    const std::atomic<bool>* cancel_flag)
{
    std::vector<ViceMapCandidate> candidates;
    if (ram_64k == nullptr || max_tile_index < 2 || max_candidates <= 0 || IsCanceled(cancel_flag)) {
        return candidates;
    }

    constexpr int kRamBytes = 65536;
    constexpr int kMinRunBytes = 64;
    constexpr int kZeroGapSplitThreshold = 32;
    constexpr int kMaxCandidateHeight = 512;
    static constexpr std::array<int, 23> kStandardWidths {
        8, 10, 12, 14, 15, 16, 18, 20, 24, 25, 28, 30, 32, 36, 40, 48, 50, 60, 64, 80, 96, 100, 128
    };

    const uint8_t max_valid_byte = static_cast<uint8_t>(std::clamp(max_tile_index, 0, 255));

    // Mark excluded RAM ranges (such as known Charset and Tile Table buffers)
    // so the scanner focuses on genuine map regions.
    std::array<bool, kRamBytes> excluded { };
    for (const std::pair<int, int>& range : exclude_ranges) {
        if (range.second <= 0) {
            continue;
        }
        const int clamped_length = std::min(range.second, kRamBytes);
        for (int offset = 0; offset < clamped_length; ++offset) {
            const int address = (range.first + offset) & 0xFFFF;
            excluded[static_cast<size_t>(address)] = true;
        }
    }

    struct RawRun {
        int start = 0;
        int length = 0;
        int distinct = 0;
        uint8_t dominant = 0U;
        double baseline = 0.0;
    };
    std::vector<RawRun> runs;

    // Collect contiguous runs of valid tile indices, splitting on interior
    // zero-filled gaps (>= kZeroGapSplitThreshold bytes) and trimming leading/trailing zeros.
    auto emit_trimmed_run = [&](int segment_start, int segment_end) {
        while (segment_start < segment_end && ram_64k[segment_start] == 0U) {
            ++segment_start;
        }
        while (segment_end > segment_start && ram_64k[segment_end - 1] == 0U) {
            --segment_end;
        }
        const int length = segment_end - segment_start;
        if (length < kMinRunBytes) {
            return;
        }

        std::array<int, 256> frequencies { };
        int distinct = 0;
        int max_frequency = 0;
        uint8_t dominant = 0U;
        for (int i = segment_start; i < segment_end; ++i) {
            const uint8_t value = ram_64k[i];
            if (frequencies[value] == 0) {
                ++distinct;
            }
            ++frequencies[value];
            if (frequencies[value] > max_frequency) {
                max_frequency = frequencies[value];
                dominant = value;
            }
        }
        // Reject constant or near-constant fills (e.g., blank screen buffers).
        if (distinct < 3 || max_frequency > (length * 97) / 100) {
            return;
        }

        double baseline = 0.0;
        const double inverse_length = 1.0 / static_cast<double>(length);
        for (int count : frequencies) {
            if (count > 0) {
                const double probability = static_cast<double>(count) * inverse_length;
                baseline += probability * probability;
            }
        }
        runs.push_back(RawRun { segment_start, length, distinct, dominant, baseline });
    };

    int position = 0;
    while (position < kRamBytes) {
        if (IsCanceled(cancel_flag)) {
            return { };
        }
        if (excluded[static_cast<size_t>(position)] || ram_64k[position] > max_valid_byte) {
            ++position;
            continue;
        }
        const int run_start = position;
        int zero_streak = 0;
        int segment_start = run_start;
        while (position < kRamBytes && !excluded[static_cast<size_t>(position)] && ram_64k[position] <= max_valid_byte) {
            if (ram_64k[position] == 0U) {
                ++zero_streak;
                if (zero_streak == kZeroGapSplitThreshold) {
                    emit_trimmed_run(segment_start, position - zero_streak + 1);
                    segment_start = position + 1;
                }
            } else {
                if (zero_streak >= kZeroGapSplitThreshold) {
                    segment_start = position;
                }
                zero_streak = 0;
            }
            ++position;
        }
        emit_trimmed_run(segment_start, position);
    }

    // Score width hypotheses per run using excess vertical correlation above the
    // random independence baseline plus non-background vertical alignment so
    // rivers, roads, walls, and fences snap into alignment at the true width.
    for (const RawRun& run : runs) {
        if (IsCanceled(cancel_flag)) {
            return { };
        }
        std::vector<int> widths_to_test(kStandardWidths.begin(), kStandardWidths.end());
        for (int divisor = 8; divisor <= 128; ++divisor) {
            if ((run.length % divisor) == 0 && (run.length / divisor) >= 4) {
                if (std::find(widths_to_test.begin(), widths_to_test.end(), divisor) == widths_to_test.end()) {
                    widths_to_test.push_back(divisor);
                }
            }
        }

        std::vector<ViceMapCandidate> run_candidates;
        const double size_weight = std::log2(static_cast<double>(std::min(run.length, 16384)));

        for (int width : widths_to_test) {
            if (IsCanceled(cancel_flag)) {
                return { };
            }
            const int height = std::min(run.length / width, kMaxCandidateHeight);
            if (height < 4) {
                continue;
            }
            const int evaluated_cells = width * height;
            const int pair_count = evaluated_cells - width;
            if (pair_count <= 0) {
                continue;
            }

            int vertical_matches = 0;
            int non_background_pairs = 0;
            int non_background_matches = 0;
            for (int i = 0; i < pair_count; ++i) {
                const uint8_t upper_tile = ram_64k[run.start + i];
                const uint8_t lower_tile = ram_64k[run.start + i + width];
                if (upper_tile == lower_tile) {
                    ++vertical_matches;
                }
                if (upper_tile != run.dominant && lower_tile != run.dominant) {
                    ++non_background_pairs;
                    if (upper_tile == lower_tile) {
                        ++non_background_matches;
                    }
                }
            }

            const double vertical_match_rate = static_cast<double>(vertical_matches) / static_cast<double>(pair_count);
            const double excess_vertical = vertical_match_rate - run.baseline;
            const double non_background_rate = (non_background_pairs >= 8)
                ? (static_cast<double>(non_background_matches) / static_cast<double>(non_background_pairs))
                : 0.0;
            const bool exact_divisor = (run.length % width) == 0;
            const bool canonical_width = (width == 16 || width == 20 || width == 32 || width == 40 || width == 64);

            const double coherence = std::max(0.0, excess_vertical) * 2.4
                + non_background_rate * 0.9
                + (exact_divisor ? 0.14 : 0.0)
                + (canonical_width ? 0.06 : 0.0);
            const double score = size_weight * (0.25 + coherence);

            ViceMapCandidate candidate;
            candidate.address = static_cast<uint16_t>(run.start);
            candidate.width = width;
            candidate.height = height;
            candidate.byteLength = run.length;
            candidate.distinctValues = run.distinct;
            candidate.score = score;
            run_candidates.push_back(candidate);
        }

        std::sort(
            run_candidates.begin(),
            run_candidates.end(),
            [](const ViceMapCandidate& lhs, const ViceMapCandidate& rhs) {
                if (lhs.score != rhs.score) {
                    return lhs.score > rhs.score;
                }
                return lhs.width < rhs.width;
            });

        // Keep up to 3 distinct width hypotheses per strong run so the user can
        // visually compare alternative strides side-by-side in the thumbnail strip.
        const size_t keep_per_run = (run.length >= 512) ? 3U : 1U;
        for (size_t i = 0U; i < std::min(run_candidates.size(), keep_per_run); ++i) {
            candidates.push_back(run_candidates[i]);
        }
    }

    std::sort(
        candidates.begin(),
        candidates.end(),
        [](const ViceMapCandidate& lhs, const ViceMapCandidate& rhs) {
            if (lhs.score != rhs.score) {
                return lhs.score > rhs.score;
            }
            if (lhs.address != rhs.address) {
                return lhs.address < rhs.address;
            }
            return lhs.width < rhs.width;
        });

    if (static_cast<int>(candidates.size()) > max_candidates) {
        candidates.resize(static_cast<size_t>(max_candidates));
    }
    return candidates;
}

int EstimateViceMapHeight(
    const uint8_t* ram_64k,
    uint16_t map_address,
    int map_width,
    int max_tile_index,
    bool map_16bit_le)
{
    constexpr int kMaxAutoHeight = 512;
    if (ram_64k == nullptr || map_width < 1 || max_tile_index < 0) {
        return 1;
    }
    const int bytes_per_cell = map_16bit_le ? 2 : 1;
    const int max_cells_in_ram = (65536 - static_cast<int>(map_address)) / bytes_per_cell;
    const int max_cells = std::min(max_cells_in_ram, map_width * kMaxAutoHeight);
    if (max_cells <= 0) {
        return 1;
    }

    int valid_cells = 0;
    int trailing_zeros = 0;
    for (int cell = 0; cell < max_cells; ++cell) {
        const uint32_t byte_address = static_cast<uint32_t>(map_address)
            + static_cast<uint32_t>(cell * bytes_per_cell);
        uint16_t value = 0U;
        if (map_16bit_le) {
            value = static_cast<uint16_t>(
                ram_64k[byte_address & 0xFFFFU]
                | static_cast<uint16_t>(ram_64k[(byte_address + 1U) & 0xFFFFU] << 8U));
        } else {
            value = static_cast<uint16_t>(ram_64k[byte_address & 0xFFFFU]);
        }
        if (static_cast<int>(value) > max_tile_index) {
            break;
        }
        ++valid_cells;
        if (value == 0U) {
            ++trailing_zeros;
            // Stop at a large trailing zero-filled RAM gap (at least 32 cells
            // and at least 2 full rows).
            if (trailing_zeros >= std::max(32, map_width * 2)) {
                valid_cells -= trailing_zeros;
                break;
            }
        } else {
            trailing_zeros = 0;
        }
    }

    const int rows = valid_cells / map_width;
    return std::clamp(rows, 1, kMaxAutoHeight);
}

ViceTileMicroAtlas BuildViceTileMicroAtlas(const State& state)
{
    ViceTileMicroAtlas atlas;
    const State::TileProperties tile_properties = state.getTileProperties();
    atlas.tileWidth = std::clamp(tile_properties.size.width(), 1, State::MAX_TILE_WIDTH);
    atlas.tileHeight = std::clamp(tile_properties.size.height(), 1, State::MAX_TILE_HEIGHT);
    atlas.backgroundRgb = Palette::getColor(state.getColorForPen(State::PEN_BACKGROUND)).rgba();

    const int tile_count = std::max(1, state.maxTiles());
    atlas.tiles.resize(static_cast<size_t>(tile_count));
    for (int tile_index = 0; tile_index < tile_count; ++tile_index) {
        QImage micro_thumbnail(atlas.tileWidth, atlas.tileHeight, QImage::Format_ARGB32);
        // Pass -1 for forced foreground and screen colors so each tile uses its own state colors.
        DocumentImageRenderer::rasterizeTileMicroThumbnail(
            state,
            micro_thumbnail,
            tile_index,
            atlas.tileWidth,
            atlas.tileHeight,
            -1,
            -1,
            atlas.backgroundRgb);
        atlas.tiles[static_cast<size_t>(tile_index)] = std::move(micro_thumbnail);
    }
    return atlas;
}

QImage RenderViceMapCandidateThumbnail(
    const ViceTileMicroAtlas& atlas,
    const uint8_t* ram_64k,
    uint16_t map_address,
    int map_width,
    int map_height,
    vice::ViceMapLayout layout,
    bool map_16bit_le,
    int max_thumb_width,
    int max_thumb_height)
{
    if (ram_64k == nullptr || atlas.tiles.empty() || map_width < 1 || map_height < 1) {
        return QImage { };
    }
    const int tile_width = std::max(1, atlas.tileWidth);
    const int tile_height = std::max(1, atlas.tileHeight);
    const int tile_limit = static_cast<int>(atlas.tiles.size());
    const int max_width = std::max(16, max_thumb_width);
    const int max_height = std::max(16, max_thumb_height);

    // Compute a readable preview window so extreme aspect ratios (such as Rambo's
    // 16x238 tall vertical scroller or a 256x12 horizontal scroller) fill the
    // candidate thumbnail crisply instead of collapsing into a narrow sliver.
    const int64_t full_source_width = static_cast<int64_t>(map_width) * static_cast<int64_t>(tile_width);
    const int64_t full_source_height = static_cast<int64_t>(map_height) * static_cast<int64_t>(tile_height);
    const int64_t window_source_width = (full_source_width > full_source_height * 2)
        ? std::min(
              full_source_width,
              std::max<int64_t>(
                  tile_width,
                  static_cast<int64_t>(
                      (static_cast<double>(full_source_height) * static_cast<double>(max_width))
                      / static_cast<double>(max_height))))
        : full_source_width;
    const int64_t window_source_height = (full_source_height > full_source_width * 2)
        ? std::min(
              full_source_height,
              std::max<int64_t>(
                  tile_height,
                  static_cast<int64_t>(
                      (static_cast<double>(full_source_width) * static_cast<double>(max_height))
                      / static_cast<double>(max_width))))
        : full_source_height;

    const double safe_window_width = static_cast<double>(std::max<int64_t>(1, window_source_width));
    const double safe_window_height = static_cast<double>(std::max<int64_t>(1, window_source_height));
    const bool fit_width = (safe_window_width * static_cast<double>(max_height))
        >= (safe_window_height * static_cast<double>(max_width));
    const int min_dest_width = std::min(24, max_width);
    const int min_dest_height = std::min(24, max_height);
    const int dest_width = fit_width
        ? max_width
        : static_cast<int>(std::clamp(
              (safe_window_width * static_cast<double>(max_height)) / safe_window_height,
              static_cast<double>(min_dest_width),
              static_cast<double>(max_width)));
    const int dest_height = fit_width
        ? static_cast<int>(std::clamp(
              (safe_window_height * static_cast<double>(max_width)) / safe_window_width,
              static_cast<double>(min_dest_height),
              static_cast<double>(max_height)))
        : max_height;

    QImage thumbnail(dest_width, dest_height, QImage::Format_ARGB32);
    if (thumbnail.isNull()) {
        return QImage { };
    }
    thumbnail.fill(atlas.backgroundRgb);

    const uint32_t map_base = static_cast<uint32_t>(map_address);
    for (int pixel_y = 0; pixel_y < dest_height; ++pixel_y) {
        const int64_t source_y = (static_cast<int64_t>(pixel_y) * window_source_height)
            / static_cast<int64_t>(dest_height);
        const int map_y = static_cast<int>(std::clamp<int64_t>(
            source_y / static_cast<int64_t>(tile_height),
            0,
            static_cast<int64_t>(map_height - 1)));
        const int tile_y = static_cast<int>(source_y % static_cast<int64_t>(tile_height));
        QRgb* const dest_line = static_cast<QRgb*>(static_cast<void*>(thumbnail.scanLine(pixel_y)));

        for (int pixel_x = 0; pixel_x < dest_width; ++pixel_x) {
            const int64_t source_x = (static_cast<int64_t>(pixel_x) * window_source_width)
                / static_cast<int64_t>(dest_width);
            const int map_x = static_cast<int>(std::clamp<int64_t>(
                source_x / static_cast<int64_t>(tile_width),
                0,
                static_cast<int64_t>(map_width - 1)));
            const int tile_x = static_cast<int>(source_x % static_cast<int64_t>(tile_width));

            const size_t source_index = vice::MapSourceCellIndex(map_x, map_y, map_width, map_height, layout);

            uint16_t raw_tile = 0U;
            if (map_16bit_le) {
                const uint32_t byte_address = map_base + static_cast<uint32_t>(source_index) * 2U;
                raw_tile = static_cast<uint16_t>(
                    ram_64k[byte_address & 0xFFFFU]
                    | static_cast<uint16_t>(ram_64k[(byte_address + 1U) & 0xFFFFU] << 8U));
            } else {
                raw_tile = static_cast<uint16_t>(ram_64k[(map_base + static_cast<uint32_t>(source_index)) & 0xFFFFU]);
            }
            const int tile_index = (static_cast<int>(raw_tile) < tile_limit) ? static_cast<int>(raw_tile) : 0;
            const QRgb* const tile_line = static_cast<const QRgb*>(
                static_cast<const void*>(atlas.tiles[static_cast<size_t>(tile_index)].constScanLine(tile_y)));
            dest_line[pixel_x] = tile_line[tile_x];
        }
    }
    return thumbnail;
}

} // namespace vchar64
