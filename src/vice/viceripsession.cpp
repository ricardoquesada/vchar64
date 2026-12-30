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

#include "vice/viceripsession.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numeric>
#include <optional>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QFile>
#include <QIODevice>
#include <QLatin1Char>
#include <QRect>
#include <QSize>
#include <QString>
#include <QtGlobal>

#include "core/result.h"
#include "core/tileatlascache.h"
#include "state.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/vicesnapshot.h"

namespace {

// Resolves and returns the effective State::CharacterMode produced by `config`
// (matching RipFromViceSnapshot semantics for Text, Multicolor, ECM, and
// Bitmap modes).
[[nodiscard]] State::CharacterMode ResolveEffectiveCharacterMode(
    const vchar64::vice::ViceRipConfig& config) noexcept
{
    if (config.pictureRipMode) {
        const bool is_multicolor = (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR))
            || (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
        return is_multicolor ? State::CHARACTER_MODE_BITMAP_MULTICOLOR : State::CHARACTER_MODE_BITMAP_HIRES;
    }
    if (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR)) {
        return State::CHARACTER_MODE_MULTICOLOR;
    }
    if (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR)) {
        return State::CHARACTER_MODE_EXTENDED_COLOR;
    }
    return State::CHARACTER_MODE_HIRES;
}

// Returns true when `config` relies on reverse-guessing per-tile colors from
// the active map and color map (One Per Tile with no explicit RAM color table).
[[nodiscard]] bool UsesPerTileGuessedColors(
    const vchar64::vice::ViceRipConfig& config) noexcept
{
    return !config.pictureRipMode
        && (config.foregroundColorMode == static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE))
        && (config.tileOrCharColorRamAddress < 0);
}

// Normalizes and intersects an optional tile-coordinate crop rectangle against
// `map_size`, returning std::nullopt if absent, empty, or covering the full map.
[[nodiscard]] std::optional<QRect> ResolveEffectiveCropRect(
    const std::optional<QRect>& raw_crop,
    const QSize& map_size) noexcept
{
    if (!raw_crop.has_value() || map_size.width() <= 0 || map_size.height() <= 0) {
        return std::nullopt;
    }
    const QRect full_rect(0, 0, map_size.width(), map_size.height());
    const QRect normalized = raw_crop->normalized();
    if (normalized.isEmpty()) {
        return std::nullopt;
    }
    const QRect clamped = normalized.intersected(full_rect);
    if (clamped.isEmpty() || clamped == full_rect) {
        return std::nullopt;
    }
    return clamped;
}

// Populates `state`'s 2,048-byte charset with the embedded C64 uppercase ROM
// charset when Qt resources are linked, falling back cleanly to
// State::makeDefaultCharsetBuffer() in headless unit test binaries.
void LoadDefaultC64RomCharset(State& state)
{
    QFile rom_file(QStringLiteral(":/res/c64-chargen-uppercase.bin"));
    if (rom_file.open(QIODevice::ReadOnly)) {
        const QByteArray bytes = rom_file.read(static_cast<qint64>(State::CHAR_BUFFER_SIZE));
        if (bytes.size() == static_cast<qsizetype>(State::CHAR_BUFFER_SIZE)) {
            state.setCharsetBytes(
                reinterpret_cast<const uint8_t*>(bytes.constData()),
                static_cast<size_t>(bytes.size()));
            return;
        }
    }
    const State::CharsetBuffer fallback = State::makeDefaultCharsetBuffer();
    state.setCharsetBytes(fallback.data(), fallback.size());
}

// Sliced map planes returned by CropMapBuffers().
struct CroppedMapBuffers {
    QSize map_size;
    State::MapBuffer map_cells;
    State::ColorMapBuffer color_cells;
    State::ScreenColorMapBuffer screen_color_cells;
};

// Extracts a validated sub-rectangle `crop` from source map and color buffers
// and returns the sliced map planes.
[[nodiscard]] CroppedMapBuffers CropMapBuffers(
    const QSize& source_size,
    const State::MapBuffer& source_map,
    const State::ColorMapBuffer& source_colors,
    const State::ScreenColorMapBuffer* source_screen_colors,
    const QRect& crop)
{
    CroppedMapBuffers cropped;
    cropped.map_size = crop.size();
    const int source_width = std::max(1, source_size.width());
    const int dest_width = crop.width();
    const int dest_height = crop.height();
    const size_t dest_cell_count = static_cast<size_t>(dest_width) * static_cast<size_t>(dest_height);

    cropped.map_cells.assign(dest_cell_count, uint16_t { 0U });
    const bool has_colors = (source_colors.size() == source_map.size());
    if (has_colors) {
        cropped.color_cells.assign(dest_cell_count, State::TILE_COLORS_DEFAULT);
    }
    const bool has_screen_colors = (source_screen_colors != nullptr)
        && (source_screen_colors->size() == source_map.size());
    if (has_screen_colors) {
        cropped.screen_color_cells.assign(dest_cell_count, State::kDefaultScreenColor);
    }

    for (int dest_y = 0; dest_y < dest_height; ++dest_y) {
        const int source_y = crop.y() + dest_y;
        for (int dest_x = 0; dest_x < dest_width; ++dest_x) {
            const int source_x = crop.x() + dest_x;
            const size_t source_cell = static_cast<size_t>(source_y) * static_cast<size_t>(source_width)
                + static_cast<size_t>(source_x);
            const size_t dest_cell = static_cast<size_t>(dest_y) * static_cast<size_t>(dest_width)
                + static_cast<size_t>(dest_x);
            if (source_cell < source_map.size()) {
                cropped.map_cells[dest_cell] = source_map[source_cell];
                if (has_colors) {
                    cropped.color_cells[dest_cell] = source_colors[source_cell];
                }
                if (has_screen_colors) {
                    cropped.screen_color_cells[dest_cell] = (*source_screen_colors)[source_cell];
                }
            }
        }
    }
    return cropped;
}

// Resets map cells with indices >= `max_tiles` (when `max_tiles > 0`) to 0 and
// returns true if any cell was modified.
[[nodiscard]] bool ClampOutOfRangeMapCells(
    State::MapBuffer& map_cells,
    int max_tiles) noexcept
{
    if (max_tiles <= 0) {
        return false;
    }
    bool any_clamped = false;
    for (uint16_t& cell : map_cells) {
        if (static_cast<int>(cell) >= max_tiles) {
            cell = 0U;
            any_clamped = true;
        }
    }
    return any_clamped;
}

} // namespace

namespace vchar64::vice {

ViceRipConfig ViceRipSession::makeDefaultConfig(const ViceSnapshot& snapshot) noexcept
{
    const ViceSnapshotInfo& info = snapshot.info();

    ViceRipConfig default_config;
    default_config.ramBank = 0;
    default_config.pictureRipMode = info.detectedBitmapMode;
    default_config.charsetOrBitmapAddress = info.detectedBitmapMode
        ? info.detectedBitmapAddress
        : info.detectedCharsetAddress;
    default_config.screenRamAddress = info.detectedScreenRamAddress;
    default_config.characterMode = info.detectedVideoMode;
    default_config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);
    default_config.mapSize = QSize(40, 25);
    return default_config;
}

QString ViceRipSession::formatCharsetBankName(
    uint16_t address,
    const QString& prefix)
{
    const QString hex_label = QStringLiteral("$%1")
                                  .arg(static_cast<unsigned int>(address), 4, 16, QLatin1Char('0'))
                                  .toUpper();
    const QString trimmed_prefix = prefix.trimmed();
    if (trimmed_prefix.isEmpty()) {
        return hex_label;
    }
    const int suffix_len = static_cast<int>(hex_label.size()) + 1;
    const int max_prefix_len = std::max(0, State::kMaxBankNameLength - suffix_len);
    if (max_prefix_len <= 0) {
        return hex_label.left(State::kMaxBankNameLength);
    }
    return QStringLiteral("%1 %2").arg(trimmed_prefix.left(max_prefix_len).trimmed(), hex_label);
}

void ViceRipSession::setSnapshot(std::shared_ptr<const ViceSnapshot> snapshot)
{
    _snapshot = std::move(snapshot);
    _config.mapCropRect.reset();
    _config.customTileTableOverride.clear();
    _config.customMapCellsOverride.clear();
    _config.customMapColorsOverride.clear();
    _extraCharsetAddresses.clear();

    if (!_snapshot) {
        _previewState.reset();
        _tileAtlasCache.clear();
        _dirtyStages = StageMask(RipDirtyStage::kNone);
        _needsFullReset = false;
        return;
    }

    const int max_bank = std::max(0, _snapshot->ramBankCount() - 1);
    _config.ramBank = std::clamp(_config.ramBank, 0, max_bank);
    _dirtyStages = StageMask(RipDirtyStage::kAll);
    _needsFullReset = true;
}

const std::shared_ptr<const ViceSnapshot>& ViceRipSession::snapshot() const noexcept
{
    return _snapshot;
}

void ViceRipSession::setExtraCharsetAddresses(const std::vector<uint16_t>& addresses)
{
    std::vector<uint16_t> normalized = addresses;
    std::sort(normalized.begin(), normalized.end());
    normalized.erase(std::unique(normalized.begin(), normalized.end()), normalized.end());
    _extraCharsetAddresses = std::move(normalized);
}

const std::vector<uint16_t>& ViceRipSession::extraCharsetAddresses() const noexcept
{
    return _extraCharsetAddresses;
}

std::vector<uint16_t> ViceRipSession::effectiveExtraCharsetAddresses() const
{
    std::vector<uint16_t> effective;
    if (!_snapshot || _config.pictureRipMode || _extraCharsetAddresses.empty()) {
        return effective;
    }
    effective.reserve(_extraCharsetAddresses.size());
    for (const uint16_t address : _extraCharsetAddresses) {
        if (address != _config.charsetOrBitmapAddress) {
            effective.push_back(address);
        }
    }
    return effective;
}

void ViceRipSession::setConfig(const ViceRipConfig& incoming_config)
{
    const ViceRipConfig old_config = _config;
    ViceRipConfig next_config = incoming_config;

    if (_snapshot) {
        const int max_bank = std::max(0, _snapshot->ramBankCount() - 1);
        next_config.ramBank = std::clamp(next_config.ramBank, 0, max_bank);
    } else {
        next_config.ramBank = std::clamp(next_config.ramBank, 0, kMaxC128RamBanks - 1);
    }

    // Auto-clear carried-over Live-Screen / HUD-skip map overrides when the
    // caller scrubs Screen RAM (in Live Screen mode) or Color RAM without
    // supplying replacement override buffers.
    if (next_config.mapRamAddress < 0 && old_config.screenRamAddress != next_config.screenRamAddress) {
        if (!old_config.customMapCellsOverride.empty()
            && next_config.customMapCellsOverride == old_config.customMapCellsOverride) {
            next_config.customMapCellsOverride.clear();
        }
        if (!old_config.customMapColorsOverride.empty()
            && next_config.customMapColorsOverride == old_config.customMapColorsOverride) {
            next_config.customMapColorsOverride.clear();
        }
    }
    if (old_config.colorRamAddress != next_config.colorRamAddress
        && !old_config.customMapColorsOverride.empty()
        && next_config.customMapColorsOverride == old_config.customMapColorsOverride) {
        next_config.customMapColorsOverride.clear();
    }

    // Auto-clear a carried-over mapCropRect whenever map geometry, map address,
    // Live Screen RAM address, 16-bit map encoding, map layout, RAM bank, or
    // pictureRipMode changes so stale crops never bleed onto a different map.
    // If the caller explicitly supplied a distinct new mapCropRect in the same
    // call (e.g., loading a recipe), preserve it.
    const bool map_identity_changed = (old_config.mapSize != next_config.mapSize)
        || (old_config.mapRamAddress != next_config.mapRamAddress)
        || (next_config.mapRamAddress < 0 && old_config.screenRamAddress != next_config.screenRamAddress)
        || (next_config.mapRamAddress >= 0 && old_config.map16BitLE != next_config.map16BitLE)
        || (old_config.mapLayout != next_config.mapLayout)
        || (old_config.ramBank != next_config.ramBank)
        || (old_config.pictureRipMode != next_config.pictureRipMode)
        || (old_config.customMapCellsOverride != next_config.customMapCellsOverride);
    if (map_identity_changed
        && old_config.mapCropRect.has_value()
        && next_config.mapCropRect == old_config.mapCropRect) {
        next_config.mapCropRect.reset();
    }

    if (next_config == old_config) {
        return;
    }
    _config = next_config;

    const State::CharacterMode old_effective_mode = ResolveEffectiveCharacterMode(old_config);
    const State::CharacterMode new_effective_mode = ResolveEffectiveCharacterMode(next_config);
    const bool old_raw_bitmap = State::isBitmapMode(static_cast<State::CharacterMode>(old_config.characterMode));
    const bool new_raw_bitmap = State::isBitmapMode(static_cast<State::CharacterMode>(next_config.characterMode));

    // Full atomic rebuild via assignImportedBuffers() on bank change,
    // pictureRipMode toggle, or Text/ECM <-> Bitmap mode transition.
    if (old_config.ramBank != next_config.ramBank) {
        _extraCharsetAddresses.clear();
    }
    if (old_config.ramBank != next_config.ramBank
        || old_config.pictureRipMode != next_config.pictureRipMode
        || State::isBitmapMode(old_effective_mode) != State::isBitmapMode(new_effective_mode)
        || old_raw_bitmap != new_raw_bitmap) {
        _dirtyStages = StageMask(RipDirtyStage::kAll);
        _needsFullReset = true;
        return;
    }

    uint32_t added_stages = StageMask(RipDirtyStage::kNone);

    // 1. Charset and display mode changes.
    if (old_config.charsetOrBitmapAddress != next_config.charsetOrBitmapAddress) {
        added_stages |= StageMask(RipDirtyStage::kCharset);
    }
    if (old_effective_mode != new_effective_mode) {
        if (next_config.pictureRipMode) {
            // Switching Bitmap Hi-Res <-> Bitmap Multicolor changes how both
            // _tileColors and _colorMaps[0] are derived ((screen>>4) vs $D800).
            added_stages |= StageMask(RipDirtyStage::kCharset)
                | StageMask(RipDirtyStage::kMap)
                | StageMask(RipDirtyStage::kPalette);
        } else {
            added_stages |= StageMask(RipDirtyStage::kCharset);
            const bool ecm_toggled = (old_effective_mode == State::CHARACTER_MODE_EXTENDED_COLOR)
                != (new_effective_mode == State::CHARACTER_MODE_EXTENDED_COLOR);
            if (ecm_toggled && next_config.tilesetMode == ViceTilesetMode::kFormulaic) {
                // ECM restricts Formulaic char budget (256 -> 64), which may clamp
                // tileInterleaved and live-screen inverse tile IDs.
                added_stages |= StageMask(RipDirtyStage::kTileset)
                    | StageMask(RipDirtyStage::kMap)
                    | StageMask(RipDirtyStage::kPalette);
            }
        }
    }

    // 2. Foreground color mode and Color RAM address.
    if (!next_config.pictureRipMode && old_config.foregroundColorMode != next_config.foregroundColorMode) {
        added_stages |= StageMask(RipDirtyStage::kPalette);
    }
    if (old_config.colorRamAddress != next_config.colorRamAddress) {
        added_stages |= StageMask(RipDirtyStage::kMap) | StageMask(RipDirtyStage::kPalette);
        if (next_config.pictureRipMode) {
            added_stages |= StageMask(RipDirtyStage::kCharset);
        }
    }

    // 3. Tileset composition and explicit tile/char color RAM table.
    const bool tile_mode_changed = (old_config.tilesetMode != next_config.tilesetMode);
    const bool tile_size_changed = (old_config.tileSize != next_config.tileSize);
    const bool tile_count_changed = (old_config.tileCount != next_config.tileCount);
    const bool tile_formulaic_changed = (old_config.formulaicLayoutMode != next_config.formulaicLayoutMode)
        || (old_config.tileInterleaved != next_config.tileInterleaved);
    const bool tile_data_changed = (old_config.tileTableAddress != next_config.tileTableAddress)
        || (old_config.tileLayout != next_config.tileLayout)
        || (old_config.customTileTableOverride != next_config.customTileTableOverride);

    if (!next_config.pictureRipMode) {
        const bool formulaic_dirty = (next_config.tilesetMode == ViceTilesetMode::kFormulaic)
            && (tile_size_changed || tile_formulaic_changed);
        const bool table_dirty = (next_config.tilesetMode == ViceTilesetMode::kTileTable)
            && (tile_size_changed || tile_count_changed || tile_data_changed);
        if (tile_mode_changed || formulaic_dirty || table_dirty) {
            added_stages |= StageMask(RipDirtyStage::kTileset);
            if (tile_mode_changed || formulaic_dirty || tile_count_changed || tile_size_changed) {
                added_stages |= StageMask(RipDirtyStage::kMap);
            }
            if (tile_mode_changed || formulaic_dirty || tile_count_changed) {
                added_stages |= StageMask(RipDirtyStage::kPalette);
            }
        }
        if (old_config.tileOrCharColorRamAddress != next_config.tileOrCharColorRamAddress) {
            added_stages |= StageMask(RipDirtyStage::kTileset) | StageMask(RipDirtyStage::kPalette);
        }
    }

    // 4. Character materials (never invalidates TileAtlasCache).
    if (!next_config.pictureRipMode
        && (old_config.charMaterialsRamAddress != next_config.charMaterialsRamAddress
            || old_config.charMaterialsHighNibble != next_config.charMaterialsHighNibble)) {
        added_stages |= StageMask(RipDirtyStage::kMaterials);
    }

    // 5. Screen RAM address and Custom Map geometry/address/layout.
    if (old_config.screenRamAddress != next_config.screenRamAddress) {
        added_stages |= StageMask(RipDirtyStage::kMap);
        if (next_config.pictureRipMode || UsesPerTileGuessedColors(next_config)) {
            added_stages |= StageMask(RipDirtyStage::kPalette);
        }
    }

    if (!next_config.pictureRipMode) {
        const bool map_address_changed = (old_config.mapRamAddress != next_config.mapRamAddress);
        const bool map_size_changed = (old_config.mapSize != next_config.mapSize);
        const bool map_format_changed = (old_config.mapLayout != next_config.mapLayout)
            || (old_config.map16BitLE != next_config.map16BitLE)
            || (old_config.customMapCellsOverride != next_config.customMapCellsOverride)
            || (old_config.customMapColorsOverride != next_config.customMapColorsOverride);
        if (map_address_changed || map_size_changed || map_format_changed) {
            added_stages |= StageMask(RipDirtyStage::kMap);
            if (UsesPerTileGuessedColors(next_config)) {
                added_stages |= StageMask(RipDirtyStage::kPalette);
            }
        }
    }

    // `mapCropRect`-only changes intentionally add kNone (0 dirty stages).
    _dirtyStages |= added_stages;
}

const ViceRipConfig& ViceRipSession::config() const noexcept
{
    return _config;
}

void ViceRipSession::setPaletteOverrides(const VicePaletteOverrides& overrides)
{
    if (overrides == _paletteOverrides) {
        return;
    }

    const VicePaletteOverrides old_overrides = _paletteOverrides;
    _paletteOverrides = overrides;

    uint32_t added_stages = StageMask(RipDirtyStage::kNone);
    if (old_overrides.vicBgColors != overrides.vicBgColors
        || old_overrides.globalForeground != overrides.globalForeground) {
        added_stages |= StageMask(RipDirtyStage::kPalette);
    }

    _dirtyStages |= added_stages;
}

const VicePaletteOverrides& ViceRipSession::paletteOverrides() const noexcept
{
    return _paletteOverrides;
}

uint32_t ViceRipSession::syncDirtyStages()
{
    if (!_snapshot) {
        _dirtyStages = StageMask(RipDirtyStage::kNone);
        _needsFullReset = false;
        return StageMask(RipDirtyStage::kNone);
    }

    const bool must_full_reset = _needsFullReset || (_previewState == nullptr);
    const uint32_t stages_to_run = must_full_reset ? StageMask(RipDirtyStage::kAll) : _dirtyStages;
    if (stages_to_run == StageMask(RipDirtyStage::kNone)) {
        return StageMask(RipDirtyStage::kNone);
    }

    const uint8_t* const ram_64k = _snapshot->ramBankData(_config.ramBank);
    const uint8_t* const color_ram_1024 = _snapshot->colorRam().data();
    const std::array<uint8_t, 64> effective_vic = effectiveVicRegisters();

    if (must_full_reset) {
        runFullRebuild(ram_64k, effective_vic);
        _tileAtlasCache.markAllDirty();
        _dirtyStages = StageMask(RipDirtyStage::kNone);
        _needsFullReset = false;
        return StageMask(RipDirtyStage::kAll);
    }

    // Execute incremental stages strictly in deterministic dependency order:
    // kCharset -> kTileset -> kMaterials -> kMap -> kPalette.
    if (HasDirtyStage(stages_to_run, RipDirtyStage::kCharset)) {
        const State::CharacterMode target_mode = ResolveEffectiveCharacterMode(_config);
        _previewState->setCharacterModeDirect(target_mode);
        const State::CharsetBuffer charset = RipCharsetBytes(ram_64k, _config);
        _previewState->setCharsetBytes(charset.data(), charset.size());
    }

    if (HasDirtyStage(stages_to_run, RipDirtyStage::kTileset)) {
        RippedTilesetData tileset = RipTilesetTable(ram_64k, _config);
        static_cast<void>(_previewState->setTileTableDirect(
            tileset.tileProperties,
            std::move(tileset.tileTable)));
    }

    if (HasDirtyStage(stages_to_run, RipDirtyStage::kMaterials)) {
        const std::vector<uint8_t> materials = RipCharMaterials(ram_64k, _config);
        if (!materials.empty()) {
            _previewState->setCharMaterialsDirect(materials.data(), materials.size());
        } else {
            _previewState->setCharMaterialsDirect(nullptr, 0U);
        }
    }

    if (HasDirtyStage(stages_to_run, RipDirtyStage::kMap)) {
        RippedMapData map_data = RipMapBuffers(ram_64k, color_ram_1024, _config);
        static_cast<void>(_previewState->replaceActiveMapDirect(
            map_data.mapSize,
            std::move(map_data.mapCells),
            std::move(map_data.colorCells),
            std::move(map_data.screenColorCells)));
    }

    if (HasDirtyStage(stages_to_run, RipDirtyStage::kPalette)) {
        const RippedPaletteData palette_data = RipPaletteAndColorTables(
            ram_64k,
            color_ram_1024,
            effective_vic.data(),
            _config,
            _previewState->map(),
            _previewState->colorMap());

        // Reset tile colors to TILE_COLORS_DEFAULT before applying ripped/guessed
        // entries, and unconditionally reset _charColors when no explicit RAM
        // char-color table is active so stale colors never linger.
        _previewState->setTileColorsDirect(nullptr, 0U);
        if (!palette_data.tileColors.empty()) {
            _previewState->setTileColorsDirect(
                palette_data.tileColors.data(),
                palette_data.tileColors.size());
        }

        if (_config.pictureRipMode) {
            _previewState->setTileScreenColorsDirect(
                palette_data.tileScreenColors.data(),
                palette_data.tileScreenColors.size());
            _previewState->setCharColorsDirect(nullptr, 0U);
        } else if (palette_data.charColors.has_value()) {
            _previewState->setCharColorsDirect(
                palette_data.charColors->data(),
                palette_data.charColors->size());
        } else {
            _previewState->setCharColorsDirect(nullptr, 0U);
        }

        _previewState->setPenColorDirect(State::PEN_BACKGROUND, palette_data.vicBgColors[0]);
        _previewState->setPenColorDirect(State::PEN_MULTICOLOR1, palette_data.vicBgColors[1]);
        _previewState->setPenColorDirect(State::PEN_MULTICOLOR2, palette_data.vicBgColors[2]);
        _previewState->setPenColorDirect(State::PEN_BACKGROUND3, palette_data.vicBgColors[3]);
        _previewState->setPenColorDirect(
            State::PEN_FOREGROUND,
            EffectiveGlobalForeground(_paletteOverrides));
        _previewState->setForegroundColorModeDirect(palette_data.foregroundColorMode);
    }

    // Explicitly invalidate TileAtlasCache only when tile visual appearance
    // changed (kCharset, kTileset, or kPalette). Direct State mutators emit
    // zero signals and TileAtlasCache::sync() alone does not detect in-place
    // charset or tile-color overwrites, whereas pure kMap (non-PER_TILE-guessed)
    // and kMaterials edits leave cached tile sheets untouched (0 tiles
    // re-rasterized).
    constexpr uint32_t kAtlasInvalidatingStages = StageMask(RipDirtyStage::kCharset)
        | StageMask(RipDirtyStage::kTileset)
        | StageMask(RipDirtyStage::kPalette);
    if ((stages_to_run & kAtlasInvalidatingStages) != 0U) {
        _tileAtlasCache.markAllDirty();
    }

    _dirtyStages = StageMask(RipDirtyStage::kNone);
    return stages_to_run;
}

bool ViceRipSession::hasPendingDirtyStages() const noexcept
{
    return _snapshot != nullptr
        && (_needsFullReset || (_previewState == nullptr) || (_dirtyStages != StageMask(RipDirtyStage::kNone)));
}

const State* ViceRipSession::previewState() const noexcept
{
    return _previewState.get();
}

TileAtlasCache& ViceRipSession::tileAtlasCache() noexcept
{
    return _tileAtlasCache;
}

const TileAtlasCache& ViceRipSession::tileAtlasCache() const noexcept
{
    return _tileAtlasCache;
}

std::array<uint8_t, 64> ViceRipSession::effectiveVicRegisters() const noexcept
{
    if (!_snapshot) {
        return std::array<uint8_t, 64> { };
    }
    return ApplyPaletteOverridesToVicRegisters(_snapshot->rawVicRegisters(), _paletteOverrides);
}

std::optional<QRect> ViceRipSession::effectiveMapCropRect() const noexcept
{
    if (!_previewState) {
        return std::nullopt;
    }
    return ResolveEffectiveCropRect(_config.mapCropRect, _previewState->getMapSize());
}

Result<std::unique_ptr<State>> ViceRipSession::buildFinalizedNewProjectState(
    const ViceMergeSelection& selection) const
{
    if (!_snapshot || !_previewState) {
        return Result<std::unique_ptr<State>>::err(
            ErrorCode::InvalidDimensions,
            QStringLiteral("No synchronized VICE snapshot preview is available to finalize"));
    }

    const bool want_charset = selection.importCharset;
    const bool want_tileset = selection.importTileset;
    const bool want_materials = selection.importMaterials;
    const bool want_map = selection.importMap;
    const bool want_vic_colors = selection.importVicColors;

    auto result_state = std::make_unique<State>();

    if (!want_charset && _previewState->isBitmapMode()) {
        // Do not copy a 2,048-byte ROM charset into an 8,000-byte Bitmap state;
        // construct a clean Text-mode project instead.
        LoadDefaultC64RomCharset(*result_state);
        const size_t blank_cells = 40U * 25U;
        static_cast<void>(result_state->replaceMap(
            QSize(40, 25),
            State::MapBuffer(blank_cells, uint16_t { 0x20U })));
        if (want_vic_colors) {
            for (int pen = 0; pen < State::PEN_MAX; ++pen) {
                result_state->setPenColorDirect(
                    pen,
                    static_cast<uint8_t>(_previewState->getGlobalColorForPen(pen) & 0x0F));
            }
        }
    } else {
        result_state->copyState(*_previewState);
        if (!want_charset) {
            LoadDefaultC64RomCharset(*result_state);
        }
        bool dropped_non_standard_tileset = false;
        if (!want_tileset && !result_state->isBitmapMode()) {
            const State::TileProperties preview_tile_properties = result_state->getTileProperties();
            const bool is_non_standard_tileset = result_state->isArbitraryTileLayout()
                || (preview_tile_properties.layoutMode != State::TILE_LAYOUT_FORMULA)
                || (preview_tile_properties.size != QSize(1, 1))
                || (preview_tile_properties.interleaved != 1);
            if (is_non_standard_tileset) {
                // Drop the preview's multi-char/Arbitrary tileset before blank-map
                // replacement so tile size, maxTiles(), and colors reflect standard
                // 1x1 Formulaic layout.
                static_cast<void>(result_state->setTileTableDirect(
                    State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
                    { }));
                dropped_non_standard_tileset = true;
            }
            result_state->setTileColorsDirect(nullptr, 0U);
            result_state->setCharColorsDirect(nullptr, 0U);
            if (result_state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_TILE
                || result_state->getForegroundColorMode() == State::FOREGROUND_COLOR_PER_CHAR_DEF) {
                result_state->setForegroundColorModeDirect(
                    want_map ? State::FOREGROUND_COLOR_PER_CHAR : State::FOREGROUND_COLOR_GLOBAL);
            }
        }
        if (!want_materials) {
            result_state->setCharMaterialsDirect(nullptr, 0U);
        }
        if (!want_vic_colors) {
            const State default_state;
            for (int pen = 0; pen < State::PEN_MAX; ++pen) {
                result_state->setPenColorDirect(
                    pen,
                    static_cast<uint8_t>(default_state.getGlobalColorForPen(pen)));
            }
        }
        if (!want_map) {
            constexpr size_t kBlankCells = 40U * 25U;
            State::MapBuffer blank_map;
            if (result_state->isBitmapMode()) {
                // Keep the 1:1 40x25 bitmap cell identity mapping (0..999) intact
                // while replaceMap() resets Screen RAM and Color RAM to defaults.
                blank_map.resize(kBlankCells);
                std::iota(blank_map.begin(), blank_map.end(), uint16_t { 0U });
            } else {
                const uint16_t blank_tile = (result_state->maxTiles() > 0x20)
                    ? uint16_t { 0x20U }
                    : uint16_t { 0U };
                blank_map.assign(kBlankCells, blank_tile);
            }
            static_cast<void>(result_state->replaceMap(
                QSize(40, 25),
                std::move(blank_map)));
        } else {
            const std::optional<QRect> crop = ResolveEffectiveCropRect(
                _config.mapCropRect,
                result_state->getMapSize());
            if (crop.has_value()) {
                const QSize pre_crop_map_size = result_state->getMapSize();
                const State::ScreenColorMapBuffer* const source_screen_colors = result_state->isBitmapMode()
                    ? result_state->screenColorMapAt(0)
                    : nullptr;
                CroppedMapBuffers cropped = CropMapBuffers(
                    pre_crop_map_size,
                    result_state->map(),
                    result_state->colorMap(),
                    source_screen_colors,
                    *crop);
                if (dropped_non_standard_tileset) {
                    static_cast<void>(ClampOutOfRangeMapCells(
                        cropped.map_cells,
                        result_state->maxTiles()));
                }
                if (!result_state->replaceActiveMapDirect(
                        cropped.map_size,
                        std::move(cropped.map_cells),
                        std::move(cropped.color_cells),
                        std::move(cropped.screen_color_cells))) {
                    return Result<std::unique_ptr<State>>::err(
                        ErrorCode::InvalidDimensions,
                        QStringLiteral("Failed to apply map crop rectangle to finalized VICE state"));
                }
            } else if (dropped_non_standard_tileset) {
                // Clamp any cell referencing a dropped out-of-range tile so 1x1
                // Formulaic (256-cell Text/ECM) map invariants hold even when a
                // headless caller requests importMap alone.
                State::MapBuffer clamped_map = result_state->map();
                if (ClampOutOfRangeMapCells(clamped_map, result_state->maxTiles())) {
                    static_cast<void>(result_state->replaceActiveMapDirect(
                        result_state->getMapSize(),
                        std::move(clamped_map),
                        result_state->colorMap()));
                }
            }
        }
    }

    if (want_charset && !result_state->isBitmapMode()) {
        const std::vector<uint16_t> extra_addresses = effectiveExtraCharsetAddresses();
        const uint8_t* const ram_64k = _snapshot->ramBankData(_config.ramBank);
        if (!extra_addresses.empty() && ram_64k != nullptr) {
            const State::TileProperties tile_properties = result_state->getTileProperties();
            const bool is_arbitrary = result_state->isArbitraryTileLayout();
            const int default_tile_count = is_arbitrary
                ? std::max(1, tile_properties.tileCount)
                : result_state->maxTiles();
            const size_t tile_area = static_cast<size_t>(tile_properties.size.width())
                * static_cast<size_t>(tile_properties.size.height());

            std::vector<State::CharsetBank> banks;
            banks.reserve(1U + extra_addresses.size());

            // Bank 0's live buffers remain in `result_state`; `setCharsetBanksDirect()`
            // adopts its custom name from `banks[0].name`.
            State::CharsetBank primary_bank;
            primary_bank.name = formatCharsetBankName(_config.charsetOrBitmapAddress);
            banks.push_back(std::move(primary_bank));

            ViceRipConfig extra_config = _config;
            extra_config.pictureRipMode = false;
            for (const uint16_t extra_address : extra_addresses) {
                extra_config.charsetOrBitmapAddress = extra_address;
                State::CharsetBank extra_bank;
                extra_bank.name = formatCharsetBankName(extra_address);
                extra_bank.characterMode = result_state->characterMode();
                extra_bank.foregroundColorMode = result_state->getForegroundColorMode();
                extra_bank.tileProperties = tile_properties;
                if (is_arbitrary) {
                    extra_bank.tileProperties.tileCount = default_tile_count;
                }
                extra_bank.charset = RipCharsetBytes(ram_64k, extra_config);
                extra_bank.tileColors = result_state->makeDefaultTileColorsBuffer();
                extra_bank.tileScreenColors = result_state->makeDefaultTileScreenColorsBuffer();
                extra_bank.charColors = result_state->makeDefaultCharColorsBuffer();
                if (is_arbitrary) {
                    extra_bank.tileTable.assign(
                        static_cast<size_t>(default_tile_count) * tile_area,
                        uint16_t { 0U });
                }
                banks.push_back(std::move(extra_bank));
            }

            result_state->setCharsetBanksDirect(
                std::move(banks),
                result_state->mapBankIndices(),
                std::vector<State::RoomBankMap>(result_state->mapBankIndices().size()));
        }
    }

    result_state->setEntityDataDirect({ }, { });
    return Result<std::unique_ptr<State>>::ok(std::move(result_state));
}

ViceMergePayload ViceRipSession::buildFinalizedMergePayload(
    const ViceMergeSelection& selection,
    const QString& bank_name_prefix) const
{
    ViceMergePayload payload;
    if (!_snapshot || !_previewState) {
        return payload;
    }

    payload.characterMode = _previewState->characterMode();
    payload.isBitmapSource = _previewState->isBitmapMode();
    payload.charset = _previewState->charset();
    payload.primaryCharsetBankName = formatCharsetBankName(
        _config.charsetOrBitmapAddress,
        bank_name_prefix);
    if (selection.importCharset && !_config.pictureRipMode) {
        const std::vector<uint16_t> extra_addresses = effectiveExtraCharsetAddresses();
        const uint8_t* const ram_64k = _snapshot->ramBankData(_config.ramBank);
        if (!extra_addresses.empty() && ram_64k != nullptr) {
            payload.extraCharsetBanks.reserve(extra_addresses.size());
            ViceRipConfig extra_config = _config;
            extra_config.pictureRipMode = false;
            for (const uint16_t extra_address : extra_addresses) {
                extra_config.charsetOrBitmapAddress = extra_address;
                ViceExtraCharsetBank extra_bank;
                extra_bank.name = formatCharsetBankName(extra_address, bank_name_prefix);
                extra_bank.charset = RipCharsetBytes(ram_64k, extra_config);
                payload.extraCharsetBanks.push_back(std::move(extra_bank));
            }
        }
    }
    payload.tileProperties = _previewState->getTileProperties();
    payload.tileTable = _previewState->tileTable();
    payload.foregroundColorMode = _previewState->getForegroundColorMode();
    const bool has_explicit_color_ram = (_config.tileOrCharColorRamAddress >= 0);
    const bool has_per_tile_colors = has_explicit_color_ram
        || (payload.foregroundColorMode == State::FOREGROUND_COLOR_PER_TILE);
    if (has_per_tile_colors) {
        payload.tileColors = _previewState->tileColors();
    }
    if (has_explicit_color_ram) {
        payload.charColors = _previewState->charColors();
    }
    payload.hasExplicitTileOrCharColors = has_per_tile_colors;
    payload.charMaterials = _previewState->charMaterials();
    payload.vicBgColors = {
        static_cast<uint8_t>(_previewState->getGlobalColorForPen(State::PEN_BACKGROUND) & 0x0F),
        static_cast<uint8_t>(_previewState->getGlobalColorForPen(State::PEN_MULTICOLOR1) & 0x0F),
        static_cast<uint8_t>(_previewState->getGlobalColorForPen(State::PEN_MULTICOLOR2) & 0x0F),
        static_cast<uint8_t>(_previewState->getGlobalColorForPen(State::PEN_BACKGROUND3) & 0x0F),
    };

    const std::optional<QRect> crop = selection.importMap
        ? ResolveEffectiveCropRect(_config.mapCropRect, _previewState->getMapSize())
        : std::nullopt;
    const State::ScreenColorMapBuffer* const preview_screen_colors = _previewState->screenColorMapAt(0);
    if (crop.has_value()) {
        CroppedMapBuffers cropped = CropMapBuffers(
            _previewState->getMapSize(),
            _previewState->map(),
            _previewState->colorMap(),
            preview_screen_colors,
            *crop);
        payload.mapSize = cropped.map_size;
        payload.mapCells = std::move(cropped.map_cells);
        payload.colorCells = std::move(cropped.color_cells);
        payload.screenColorCells = std::move(cropped.screen_color_cells);
    } else {
        payload.mapSize = _previewState->getMapSize();
        payload.mapCells = _previewState->map();
        payload.colorCells = _previewState->colorMap();
        if (preview_screen_colors != nullptr) {
            payload.screenColorCells = *preview_screen_colors;
        }
    }

    return payload;
}

void ViceRipSession::runFullRebuild(
    const uint8_t* ram_64k,
    const std::array<uint8_t, 64>& effective_vic)
{
    if (!_previewState) {
        _previewState = std::make_unique<State>();
    }

    static_cast<void>(RipFromViceSnapshot(
        *_previewState,
        ram_64k,
        _snapshot->colorRam().data(),
        effective_vic.data(),
        _config));
    _previewState->setPenColorDirect(
        State::PEN_FOREGROUND,
        EffectiveGlobalForeground(_paletteOverrides));
}

} // namespace vchar64::vice
