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

// Incremental dirty-stage VICE snapshot ripping session and non-destructive
// crop-aware New Project / Merge finalizers for vchar64_vice.
//
// Core invariants enforced by ViceRipSession:
// - Deterministic 6-stage execution order: kCharset -> kTileset -> kMaterials
//   -> kMap -> kPalette -> kSprites so tileset geometry updates before map
//   cell validation and palette guessing reads the freshly ripped map.
// - Zero undo history pollution: all preview updates use direct non-undo State
//   mutators (undoStack()->count() stays 0).
// - Explicit TileAtlasCache invalidation: because direct State mutators emit
//   no signals, markAllDirty() is invoked explicitly ONLY on kAll, kCharset,
//   kTileset, or kPalette stages (zero tiles rasterized on pure map, material,
//   or sprite updates).

#include "vice/viceripsession.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QFile>
#include <QIODevice>
#include <QRect>
#include <QSize>
#include <QString>

#include "core/entitylayer.h"
#include "core/result.h"
#include "core/spritebank.h"
#include "core/tileatlascache.h"
#include "state.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/vicesnapshot.h"

namespace {

// Resolves the effective State::CharacterMode produced by `config` (matching
// RipFromViceSnapshot semantics for Text, Multicolor, ECM, and Bitmap modes).
[[nodiscard]] State::CharacterMode ResolveEffectiveCharacterMode(
    const vchar64::vice::ViceRipConfig& config) noexcept
{
    if (config.pictureRipMode) {
        const bool is_mc = (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR))
            || (config.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
        return is_mc ? State::CHARACTER_MODE_BITMAP_MULTICOLOR : State::CHARACTER_MODE_BITMAP_HIRES;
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

// Extracts a validated sub-rectangle `crop` from source map/color buffers.
[[nodiscard]] CroppedMapBuffers CropMapBuffers(
    const QSize& source_size,
    const State::MapBuffer& source_map,
    const State::ColorMapBuffer& source_colors,
    const State::ScreenColorMapBuffer* source_screen_colors,
    const QRect& crop)
{
    CroppedMapBuffers cropped;
    cropped.map_size = crop.size();
    const int src_w = std::max(1, source_size.width());
    const int dst_w = crop.width();
    const int dst_h = crop.height();
    const size_t dst_count = static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h);

    cropped.map_cells.assign(dst_count, uint16_t { 0U });
    const bool has_colors = (source_colors.size() == source_map.size());
    if (has_colors) {
        cropped.color_cells.assign(dst_count, State::TILE_COLORS_DEFAULT);
    }
    const bool has_screen_colors = (source_screen_colors != nullptr)
        && (source_screen_colors->size() == source_map.size());
    if (has_screen_colors) {
        cropped.screen_color_cells.assign(dst_count, State::kDefaultScreenColor);
    }

    for (int dy = 0; dy < dst_h; ++dy) {
        const int sy = crop.y() + dy;
        for (int dx = 0; dx < dst_w; ++dx) {
            const int sx = crop.x() + dx;
            const size_t src_cell = static_cast<size_t>(sy) * static_cast<size_t>(src_w)
                + static_cast<size_t>(sx);
            const size_t dst_cell = static_cast<size_t>(dy) * static_cast<size_t>(dst_w)
                + static_cast<size_t>(dx);
            if (src_cell < source_map.size()) {
                cropped.map_cells[dst_cell] = source_map[src_cell];
                if (has_colors) {
                    cropped.color_cells[dst_cell] = source_colors[src_cell];
                }
                if (has_screen_colors) {
                    cropped.screen_color_cells[dst_cell] = (*source_screen_colors)[src_cell];
                }
            }
        }
    }
    return cropped;
}

// Filters map entities and trigger zones to `crop` and translates surviving
// coordinates by `(-crop.x(), -crop.y())`.
void CropEntityLayerInPlace(vchar64::MapEntityLayer& layer, const QRect& crop)
{
    std::vector<vchar64::MapEntity> surviving_entities;
    surviving_entities.reserve(layer.entities.size());
    for (const vchar64::MapEntity& entity : layer.entities) {
        const int ex = static_cast<int>(entity.x);
        const int ey = static_cast<int>(entity.y);
        if (!crop.contains(ex, ey)) {
            continue;
        }
        vchar64::MapEntity shifted = entity;
        shifted.x = static_cast<uint16_t>(ex - crop.x());
        shifted.y = static_cast<uint16_t>(ey - crop.y());
        surviving_entities.push_back(shifted);
    }
    layer.entities = std::move(surviving_entities);

    std::vector<vchar64::MapTriggerZone> surviving_zones;
    surviving_zones.reserve(layer.zones.size());
    for (const vchar64::MapTriggerZone& zone : layer.zones) {
        const QRect zone_rect(
            static_cast<int>(zone.x),
            static_cast<int>(zone.y),
            static_cast<int>(zone.width),
            static_cast<int>(zone.height));
        const QRect clipped = zone_rect.intersected(crop);
        if (clipped.isEmpty()) {
            continue;
        }
        vchar64::MapTriggerZone shifted_zone = zone;
        shifted_zone.x = static_cast<uint16_t>(clipped.x() - crop.x());
        shifted_zone.y = static_cast<uint16_t>(clipped.y() - crop.y());
        shifted_zone.width = static_cast<uint16_t>(clipped.width());
        shifted_zone.height = static_cast<uint16_t>(clipped.height());
        surviving_zones.push_back(shifted_zone);
    }
    layer.zones = std::move(surviving_zones);
}

// Re-projects active VIC-II hardware sprite entity coordinates against `tile_chars`
// and `map_size`, clamping non-hardware entities to `[0, map_size)`.
void ReprojectActiveSpriteEntities(
    vchar64::MapEntityLayer& entity_layer,
    const std::vector<vchar64::EntityType>& entity_types,
    const std::vector<vchar64::vice::ViceSpriteMeta>& sprite_meta,
    const QSize& tile_chars,
    const QSize& map_size) noexcept
{
    const int dest_w = std::max(1, map_size.width());
    const int dest_h = std::max(1, map_size.height());
    const int tile_px_w = std::max(1, tile_chars.width()) * 8;
    const int tile_px_h = std::max(1, tile_chars.height()) * 8;

    for (vchar64::MapEntity& entity : entity_layer.entities) {
        int matched_sprite = -1;
        for (const vchar64::EntityType& entity_type : entity_types) {
            if (entity_type.typeId == entity.typeId) {
                matched_sprite = static_cast<int>(entity_type.spriteIndex);
                break;
            }
        }
        if (matched_sprite >= 0
            && static_cast<size_t>(matched_sprite) < sprite_meta.size()
            && sprite_meta[static_cast<size_t>(matched_sprite)].hwIndex >= 0) {
            const vchar64::vice::ViceSpriteMeta& meta = sprite_meta[static_cast<size_t>(matched_sprite)];
            entity.x = static_cast<uint16_t>(vchar64::ProjectVicCoordToCell(
                meta.vicX,
                vchar64::kVicBorderOriginX,
                vchar64::kVicSpriteCenterOffsetX,
                tile_px_w,
                dest_w));
            entity.y = static_cast<uint16_t>(vchar64::ProjectVicCoordToCell(
                meta.vicY,
                vchar64::kVicBorderOriginY,
                vchar64::kVicSpriteCenterOffsetY,
                tile_px_h,
                dest_h));
        } else {
            entity.x = static_cast<uint16_t>(std::clamp(static_cast<int>(entity.x), 0, dest_w - 1));
            entity.y = static_cast<uint16_t>(std::clamp(static_cast<int>(entity.y), 0, dest_h - 1));
        }
    }
}

// Returns the effective `$D021` background color nibble (`0..15`) for `snapshot`
// with `overrides` applied.
[[nodiscard]] uint8_t EffectiveBackgroundRegister(
    const vchar64::vice::ViceSnapshot* snapshot,
    const vchar64::vice::VicePaletteOverrides& overrides) noexcept
{
    if (overrides.vicBgColors.has_value()) {
        return static_cast<uint8_t>((*overrides.vicBgColors)[0] & 0x0FU);
    }
    if (snapshot != nullptr) {
        return static_cast<uint8_t>(snapshot->rawVicRegisters()[0x21U] & 0x0FU);
    }
    return 0U;
}

} // namespace

namespace vchar64::vice {

ViceRipConfig ViceRipSession::makeDefaultConfig(const ViceSnapshot& snapshot) noexcept
{
    const ViceSnapshotInfo& info = snapshot.info();
    const std::array<uint8_t, 64>& regs = snapshot.rawVicRegisters();

    ViceRipConfig cfg;
    cfg.ramBank = 0;
    cfg.pictureRipMode = info.detectedBitmapMode;
    cfg.charsetOrBitmapAddress = info.detectedBitmapMode
        ? info.detectedBitmapAddress
        : info.detectedCharsetAddress;
    cfg.screenRamAddress = info.detectedScreenRamAddress;
    cfg.characterMode = info.detectedVideoMode;
    cfg.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_CHAR);
    cfg.mapSize = QSize(40, 25);

    const bool has_active_sprites = (std::popcount(regs[0x15U]) > 0);
    cfg.spriteMode = has_active_sprites
        ? ViceSpriteRipMode::kActiveVicSprites
        : ViceSpriteRipMode::kRamBank;
    cfg.placeActiveSpritesAsEntities = has_active_sprites;
    if (info.isSeuck) {
        const uint16_t screen_vic_bank = static_cast<uint16_t>(info.detectedScreenRamAddress & 0xC000U);
        cfg.spriteBankAddress = static_cast<uint16_t>(screen_vic_bank + 0x2000U);
    } else {
        cfg.spriteBankAddress = static_cast<uint16_t>(
            static_cast<uint32_t>(info.vicBank) * 0x4000U + 0x2000U);
    }
    return cfg;
}

void ViceRipSession::setSnapshot(std::shared_ptr<const ViceSnapshot> snapshot)
{
    _snapshot = std::move(snapshot);
    _config.mapCropRect.reset();
    _hasExplicitSpriteMask = false;
    _spriteSelectionMask.clear();

    if (!_snapshot) {
        _previewState.reset();
        _tileAtlasCache.clear();
        _rippedSprites = SpriteBank { };
        _rippedSpriteMeta.clear();
        _rippedEntityTypes.clear();
        _rippedEntityLayer = MapEntityLayer { };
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

void ViceRipSession::setConfig(const ViceRipConfig& incoming_config)
{
    const ViceRipConfig old_cfg = _config;
    ViceRipConfig next_cfg = incoming_config;

    if (_snapshot) {
        const int max_bank = std::max(0, _snapshot->ramBankCount() - 1);
        next_cfg.ramBank = std::clamp(next_cfg.ramBank, 0, max_bank);
    } else {
        next_cfg.ramBank = std::clamp(next_cfg.ramBank, 0, kMaxC128RamBanks - 1);
    }

    // Auto-clear a carried-over mapCropRect whenever map geometry, map address,
    // Live Screen RAM address, 16-bit map encoding, map layout, RAM bank, or
    // pictureRipMode changes so stale crops never bleed onto a different map.
    // If the caller explicitly supplied a distinct new mapCropRect in the same
    // call (e.g., loading a recipe), preserve it.
    const bool map_identity_changed = (old_cfg.mapSize != next_cfg.mapSize)
        || (old_cfg.mapRamAddress != next_cfg.mapRamAddress)
        || (next_cfg.mapRamAddress < 0 && old_cfg.screenRamAddress != next_cfg.screenRamAddress)
        || (next_cfg.mapRamAddress >= 0 && old_cfg.map16BitLE != next_cfg.map16BitLE)
        || (old_cfg.mapLayout != next_cfg.mapLayout)
        || (old_cfg.ramBank != next_cfg.ramBank)
        || (old_cfg.pictureRipMode != next_cfg.pictureRipMode);
    if (map_identity_changed
        && old_cfg.mapCropRect.has_value()
        && next_cfg.mapCropRect == old_cfg.mapCropRect) {
        next_cfg.mapCropRect.reset();
    }

    if (next_cfg == old_cfg) {
        return;
    }
    _config = next_cfg;

    // Reset any explicit sprite cherry-pick mask when the sprite source itself
    // changes (RAM bank, sprite mode, active-mode screen/autoPair, or RAM-bank
    // address/count) so switching sources never truncates the new bank's sprites,
    // while preserving explicit masks across unrelated charset/map/color edits.
    const bool sprite_source_changed = (old_cfg.ramBank != next_cfg.ramBank)
        || (old_cfg.spriteMode != next_cfg.spriteMode)
        || (next_cfg.spriteMode == ViceSpriteRipMode::kActiveVicSprites
            && (old_cfg.screenRamAddress != next_cfg.screenRamAddress
                || old_cfg.autoPairSpriteOverlays != next_cfg.autoPairSpriteOverlays))
        || (next_cfg.spriteMode == ViceSpriteRipMode::kRamBank
            && (old_cfg.spriteBankAddress != next_cfg.spriteBankAddress
                || old_cfg.spriteCount != next_cfg.spriteCount));
    if (sprite_source_changed) {
        _hasExplicitSpriteMask = false;
        _spriteSelectionMask.clear();
    }

    const State::CharacterMode old_eff_mode = ResolveEffectiveCharacterMode(old_cfg);
    const State::CharacterMode new_eff_mode = ResolveEffectiveCharacterMode(next_cfg);
    const bool old_raw_bitmap = State::isBitmapMode(static_cast<State::CharacterMode>(old_cfg.characterMode));
    const bool new_raw_bitmap = State::isBitmapMode(static_cast<State::CharacterMode>(next_cfg.characterMode));

    // Full atomic rebuild via assignImportedBuffers() on bank change,
    // pictureRipMode toggle, or Text/ECM <-> Bitmap mode transition.
    if (old_cfg.ramBank != next_cfg.ramBank
        || old_cfg.pictureRipMode != next_cfg.pictureRipMode
        || State::isBitmapMode(old_eff_mode) != State::isBitmapMode(new_eff_mode)
        || old_raw_bitmap != new_raw_bitmap) {
        _dirtyStages = StageMask(RipDirtyStage::kAll);
        _needsFullReset = true;
        return;
    }

    uint32_t added = StageMask(RipDirtyStage::kNone);

    // 1. Charset & display mode changes.
    if (old_cfg.charsetOrBitmapAddress != next_cfg.charsetOrBitmapAddress) {
        added |= StageMask(RipDirtyStage::kCharset);
    }
    if (old_eff_mode != new_eff_mode) {
        if (next_cfg.pictureRipMode) {
            // Switching Bitmap Hi-Res <-> Bitmap Multicolor changes how both
            // _tileColors and _colorMaps[0] are derived ((screen>>4) vs $D800).
            added |= StageMask(RipDirtyStage::kCharset)
                | StageMask(RipDirtyStage::kMap)
                | StageMask(RipDirtyStage::kPalette);
        } else {
            added |= StageMask(RipDirtyStage::kCharset);
        }
    }

    // 2. Foreground color mode & Color RAM address.
    if (!next_cfg.pictureRipMode && old_cfg.foregroundColorMode != next_cfg.foregroundColorMode) {
        added |= StageMask(RipDirtyStage::kPalette);
    }
    if (old_cfg.colorRamAddress != next_cfg.colorRamAddress) {
        added |= StageMask(RipDirtyStage::kMap) | StageMask(RipDirtyStage::kPalette);
        if (next_cfg.pictureRipMode) {
            added |= StageMask(RipDirtyStage::kCharset);
        }
    }

    // 3. Tileset composition & explicit tile/char color RAM table.
    const bool tile_toggle_changed = (old_cfg.useTileTable != next_cfg.useTileTable);
    const bool tile_size_changed = (old_cfg.tileSize != next_cfg.tileSize);
    const bool tile_count_changed = (old_cfg.tileCount != next_cfg.tileCount);
    const bool tile_data_changed = (old_cfg.tileTableAddress != next_cfg.tileTableAddress)
        || (old_cfg.tileLayout != next_cfg.tileLayout);

    if (!next_cfg.pictureRipMode) {
        if (tile_toggle_changed
            || (next_cfg.useTileTable && (tile_size_changed || tile_count_changed || tile_data_changed))) {
            added |= StageMask(RipDirtyStage::kTileset);
            if (tile_toggle_changed || tile_count_changed || tile_size_changed) {
                added |= StageMask(RipDirtyStage::kMap);
            }
            if (tile_toggle_changed || tile_size_changed) {
                added |= StageMask(RipDirtyStage::kSprites);
            }
            if (tile_toggle_changed || tile_count_changed) {
                added |= StageMask(RipDirtyStage::kPalette);
            }
        }
        if (old_cfg.tileOrCharColorRamAddress != next_cfg.tileOrCharColorRamAddress) {
            added |= StageMask(RipDirtyStage::kTileset) | StageMask(RipDirtyStage::kPalette);
        }
    }

    // 4. Character materials (never invalidates TileAtlasCache).
    if (!next_cfg.pictureRipMode
        && (old_cfg.charMaterialsRamAddress != next_cfg.charMaterialsRamAddress
            || old_cfg.charMaterialsHighNibble != next_cfg.charMaterialsHighNibble)) {
        added |= StageMask(RipDirtyStage::kMaterials);
    }

    // 5. Screen RAM address & Custom Map geometry/address/layout.
    if (old_cfg.screenRamAddress != next_cfg.screenRamAddress) {
        added |= StageMask(RipDirtyStage::kMap) | StageMask(RipDirtyStage::kSprites);
        if (next_cfg.pictureRipMode || UsesPerTileGuessedColors(next_cfg)) {
            added |= StageMask(RipDirtyStage::kPalette);
        }
    }

    if (!next_cfg.pictureRipMode) {
        const bool map_addr_changed = (old_cfg.mapRamAddress != next_cfg.mapRamAddress);
        const bool map_size_changed = (old_cfg.mapSize != next_cfg.mapSize);
        const bool map_format_changed = (old_cfg.mapLayout != next_cfg.mapLayout)
            || (old_cfg.map16BitLE != next_cfg.map16BitLE);
        if (map_addr_changed || map_size_changed || map_format_changed) {
            added |= StageMask(RipDirtyStage::kMap);
            if (UsesPerTileGuessedColors(next_cfg)) {
                added |= StageMask(RipDirtyStage::kPalette);
            }
            if (map_size_changed) {
                added |= StageMask(RipDirtyStage::kSprites);
            }
        }
    }

    // 6. Hardware sprites & entity options (never invalidates TileAtlasCache).
    if (old_cfg.spriteMode != next_cfg.spriteMode
        || old_cfg.spriteBankAddress != next_cfg.spriteBankAddress
        || old_cfg.spriteCount != next_cfg.spriteCount
        || old_cfg.spriteBankMulticolor != next_cfg.spriteBankMulticolor
        || old_cfg.placeActiveSpritesAsEntities != next_cfg.placeActiveSpritesAsEntities
        || old_cfg.autoPairSpriteOverlays != next_cfg.autoPairSpriteOverlays) {
        added |= StageMask(RipDirtyStage::kSprites);
    }

    // Note: `mapCropRect`-only changes intentionally add kNone (0 dirty stages).
    _dirtyStages |= added;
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

    const uint8_t old_bg0 = EffectiveBackgroundRegister(_snapshot.get(), _paletteOverrides);
    const VicePaletteOverrides old_overrides = _paletteOverrides;
    _paletteOverrides = overrides;
    const uint8_t new_bg0 = EffectiveBackgroundRegister(_snapshot.get(), _paletteOverrides);

    uint32_t added = StageMask(RipDirtyStage::kNone);
    if (old_overrides.vicBgColors != overrides.vicBgColors) {
        added |= StageMask(RipDirtyStage::kPalette);
        if (_config.spriteMode == ViceSpriteRipMode::kRamBank && old_bg0 != new_bg0) {
            added |= StageMask(RipDirtyStage::kSprites);
        }
    }
    if (old_overrides.globalForeground != overrides.globalForeground) {
        added |= StageMask(RipDirtyStage::kPalette);
    }
    if (old_overrides.spriteMulticolors != overrides.spriteMulticolors) {
        added |= StageMask(RipDirtyStage::kSprites);
    }

    _dirtyStages |= added;
}

const VicePaletteOverrides& ViceRipSession::paletteOverrides() const noexcept
{
    return _paletteOverrides;
}

void ViceRipSession::setSpriteSelectionMask(const std::vector<bool>& mask)
{
    if (_hasExplicitSpriteMask && _spriteSelectionMask == mask) {
        return;
    }
    _spriteSelectionMask = mask;
    _hasExplicitSpriteMask = true;
    _dirtyStages |= StageMask(RipDirtyStage::kSprites);
}

const std::vector<bool>& ViceRipSession::spriteSelectionMask() const noexcept
{
    return _spriteSelectionMask;
}

void ViceRipSession::setPreviewEntitiesEnabled(bool enabled)
{
    if (_previewEntitiesEnabled == enabled) {
        return;
    }
    _previewEntitiesEnabled = enabled;
    applyPreviewEntitiesToState();
}

bool ViceRipSession::previewEntitiesEnabled() const noexcept
{
    return _previewEntitiesEnabled;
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
    // kCharset -> kTileset -> kMaterials -> kMap -> kPalette -> kSprites.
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

    if (HasDirtyStage(stages_to_run, RipDirtyStage::kSprites)) {
        runSpriteStage(ram_64k, effective_vic);
    }

    // Explicitly invalidate TileAtlasCache ONLY when tile visual appearance changed
    // (kCharset, kTileset, or kPalette). Direct State mutators emit zero signals and
    // TileAtlasCache::sync() alone does not detect in-place charset or tile-color
    // overwrites, whereas pure kMap (non-PER_TILE-guessed), kMaterials, and kSprites
    // edits leave cached tile sheets untouched (0 tiles re-rasterized).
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

uint32_t ViceRipSession::pendingDirtyStages() const noexcept
{
    if (!_snapshot) {
        return StageMask(RipDirtyStage::kNone);
    }
    return (_needsFullReset || (_previewState == nullptr))
        ? StageMask(RipDirtyStage::kAll)
        : _dirtyStages;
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

const SpriteBank& ViceRipSession::rippedSprites() const noexcept
{
    return _rippedSprites;
}

const std::vector<ViceSpriteMeta>& ViceRipSession::rippedSpriteMeta() const noexcept
{
    return _rippedSpriteMeta;
}

const std::vector<EntityType>& ViceRipSession::rippedEntityTypes() const noexcept
{
    return _rippedEntityTypes;
}

const MapEntityLayer& ViceRipSession::rippedEntityLayer() const noexcept
{
    return _rippedEntityLayer;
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

    FilteredSpritesResult filtered = buildFilteredSprites();

    const bool want_charset = selection.importCharset;
    const bool want_tileset = selection.importTileset;
    const bool want_materials = selection.importMaterials;
    const bool want_map = selection.importMap;
    const bool want_vic_colors = selection.importVicColors;
    const bool want_sprites = selection.importSprites;
    const bool want_entities = want_sprites && selection.importEntities;

    auto result_state = std::make_unique<State>();
    bool applied_crop = false;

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
        bool dropped_arbitrary_tileset = false;
        if (!want_tileset && !result_state->isBitmapMode() && result_state->isArbitraryTileLayout()) {
            // Drop the preview's Arbitrary tile table before blank-map replacement
            // and uncropped entity projection so tile size, maxTiles(), and colors
            // reflect standard 1x1 Formulaic layout.
            static_cast<void>(result_state->setTileTableDirect(
                State::TileProperties { QSize(1, 1), 1, State::TILE_LAYOUT_FORMULA, 0 },
                { }));
            result_state->setTileColorsDirect(nullptr, 0U);
            dropped_arbitrary_tileset = true;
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
            const size_t blank_cells = 40U * 25U;
            const uint16_t blank_tile = (!result_state->isBitmapMode() && result_state->maxTiles() > 0x20)
                ? uint16_t { 0x20U }
                : uint16_t { 0U };
            static_cast<void>(result_state->replaceMap(
                QSize(40, 25),
                State::MapBuffer(blank_cells, blank_tile)));
        } else {
            const std::optional<QRect> crop = ResolveEffectiveCropRect(
                _config.mapCropRect,
                result_state->getMapSize());
            if (crop.has_value()) {
                const QSize pre_crop_map_size = result_state->getMapSize();
                const State::ScreenColorMapBuffer* const src_screen_colors = result_state->isBitmapMode()
                    ? result_state->screenColorMapAt(0)
                    : nullptr;
                CroppedMapBuffers cropped = CropMapBuffers(
                    pre_crop_map_size,
                    result_state->map(),
                    result_state->colorMap(),
                    src_screen_colors,
                    *crop);
                if (dropped_arbitrary_tileset) {
                    for (uint16_t& cell : cropped.map_cells) {
                        if (cell >= 256U) {
                            cell = 0U;
                        }
                    }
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
                if (dropped_arbitrary_tileset) {
                    // Re-project active VIC-II sprite entities at the dropped 1x1
                    // tile pitch before shifting by (-crop->x(), -crop->y()).
                    ReprojectActiveSpriteEntities(
                        filtered.entity_layer,
                        filtered.entity_types,
                        filtered.sprite_meta,
                        result_state->getTileProperties().size,
                        pre_crop_map_size);
                }
                CropEntityLayerInPlace(filtered.entity_layer, *crop);
                applied_crop = true;
            } else if (dropped_arbitrary_tileset) {
                // Clamp any cell referencing a dropped >255 arbitrary tile so 1x1 Formulaic
                // map invariants hold even when a headless caller requests importMap alone.
                State::MapBuffer clamped_map = result_state->map();
                bool any_clamped = false;
                for (uint16_t& cell : clamped_map) {
                    if (cell >= 256U) {
                        cell = 0U;
                        any_clamped = true;
                    }
                }
                if (any_clamped) {
                    static_cast<void>(result_state->replaceActiveMapDirect(
                        result_state->getMapSize(),
                        std::move(clamped_map),
                        result_state->colorMap()));
                }
            }
        }
    }

    if (want_sprites) {
        result_state->setSpriteBankDirect(filtered.sprites);
    } else {
        result_state->setSpriteBankDirect(SpriteBank { });
    }

    if (want_entities && !filtered.entity_types.empty()) {
        const QSize dest_size = result_state->getMapSize();
        const int dest_w = std::max(1, dest_size.width());
        const int dest_h = std::max(1, dest_size.height());

        if (!applied_crop) {
            // Re-project uncropped active VIC-II sprite coordinates against the
            // finalized map dimensions (e.g., blank 40x25 when !want_map).
            ReprojectActiveSpriteEntities(
                filtered.entity_layer,
                filtered.entity_types,
                filtered.sprite_meta,
                result_state->getTileProperties().size,
                dest_size);
        } else {
            // Preserve cropped entity coordinates shifted by (-crop.x, -crop.y);
            // do NOT overwrite from uncropped meta.vicX / meta.vicY.
            for (MapEntity& entity : filtered.entity_layer.entities) {
                entity.x = static_cast<uint16_t>(std::clamp(static_cast<int>(entity.x), 0, dest_w - 1));
                entity.y = static_cast<uint16_t>(std::clamp(static_cast<int>(entity.y), 0, dest_h - 1));
            }
        }

        result_state->setEntityDataDirect(
            std::move(filtered.entity_types),
            std::vector<MapEntityLayer> { std::move(filtered.entity_layer) });
    } else {
        result_state->setEntityDataDirect({ }, { });
    }

    return Result<std::unique_ptr<State>>::ok(std::move(result_state));
}

ViceMergePayload ViceRipSession::buildFinalizedMergePayload(
    const ViceMergeSelection& selection) const
{
    ViceMergePayload payload;
    if (!_snapshot || !_previewState) {
        return payload;
    }

    FilteredSpritesResult filtered = buildFilteredSprites();

    payload.isBitmapSource = _previewState->isBitmapMode();
    payload.charset = _previewState->charset();
    payload.tileProperties = _previewState->getTileProperties();
    payload.tileTable = _previewState->tileTable();
    payload.tileColors = _previewState->tileColors();
    payload.charColors = _previewState->charColors();
    payload.foregroundColorMode = _previewState->getForegroundColorMode();
    payload.hasExplicitTileOrCharColors = (_config.tileOrCharColorRamAddress >= 0)
        || (payload.foregroundColorMode == State::FOREGROUND_COLOR_PER_TILE)
        || (payload.foregroundColorMode == State::FOREGROUND_COLOR_PER_CHAR_DEF);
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
    if (crop.has_value()) {
        CroppedMapBuffers cropped = CropMapBuffers(
            _previewState->getMapSize(),
            _previewState->map(),
            _previewState->colorMap(),
            nullptr,
            *crop);
        payload.mapSize = cropped.map_size;
        payload.mapCells = std::move(cropped.map_cells);
        payload.colorCells = std::move(cropped.color_cells);
        CropEntityLayerInPlace(filtered.entity_layer, *crop);
        payload.preservePreprojectedEntityCoords = true;
    } else {
        payload.mapSize = _previewState->getMapSize();
        payload.mapCells = _previewState->map();
        payload.colorCells = _previewState->colorMap();
        payload.preservePreprojectedEntityCoords = false;
    }

    payload.sprites = std::move(filtered.sprites);
    payload.spriteMeta = std::move(filtered.sprite_meta);
    payload.entityTypes = std::move(filtered.entity_types);
    payload.entityLayer = std::move(filtered.entity_layer);
    return payload;
}

void ViceRipSession::runFullRebuild(
    const uint8_t* ram_64k,
    const std::array<uint8_t, 64>& effective_vic)
{
    if (!_previewState) {
        _previewState = std::make_unique<State>();
    }

    // Rip base charset/tiles/materials/map/palette without duplicating the
    // sprite extraction pass; runSpriteStage() executes immediately below.
    ViceRipConfig base_config = _config;
    base_config.spriteMode = ViceSpriteRipMode::kNone;
    base_config.placeActiveSpritesAsEntities = false;

    static_cast<void>(RipFromViceSnapshot(
        *_previewState,
        ram_64k,
        _snapshot->colorRam().data(),
        effective_vic.data(),
        base_config));
    _previewState->setPenColorDirect(
        State::PEN_FOREGROUND,
        EffectiveGlobalForeground(_paletteOverrides));

    runSpriteStage(ram_64k, effective_vic);
}

void ViceRipSession::runSpriteStage(
    const uint8_t* ram_64k,
    const std::array<uint8_t, 64>& effective_vic)
{
    _rippedSprites = RipSpritesFromViceSnapshot(
        ram_64k,
        effective_vic.data(),
        _config,
        &_rippedEntityTypes,
        &_rippedEntityLayer,
        &_rippedSpriteMeta);

    if (!_hasExplicitSpriteMask) {
        _spriteSelectionMask.assign(_rippedSprites.sprites.size(), true);
    }
    if (_previewState) {
        _previewState->setSpriteBankDirect(_rippedSprites);
    }
    applyPreviewEntitiesToState();
}

void ViceRipSession::applyPreviewEntitiesToState()
{
    if (!_previewState) {
        return;
    }
    const bool show_entities = _previewEntitiesEnabled
        && (_config.spriteMode == ViceSpriteRipMode::kActiveVicSprites)
        && _config.placeActiveSpritesAsEntities
        && !_rippedEntityTypes.empty();
    if (show_entities) {
        _previewState->setEntityDataDirect(
            _rippedEntityTypes,
            std::vector<MapEntityLayer> { _rippedEntityLayer });
    } else {
        _previewState->setEntityDataDirect({ }, { });
    }
}

std::vector<bool> ViceRipSession::resolvedSpriteSelectionMask() const
{
    if (_hasExplicitSpriteMask) {
        return _spriteSelectionMask;
    }
    return std::vector<bool>(_rippedSprites.sprites.size(), true);
}

ViceRipSession::FilteredSpritesResult ViceRipSession::buildFilteredSprites() const
{
    FilteredSpritesResult filtered;
    const std::vector<bool> mask = resolvedSpriteSelectionMask();
    filtered.sprites = FilterSelectedSprites(
        _rippedSprites,
        mask,
        &_rippedSpriteMeta,
        &_rippedEntityTypes,
        &_rippedEntityLayer,
        &filtered.sprite_meta,
        &filtered.entity_types,
        &filtered.entity_layer);
    return filtered;
}

} // namespace vchar64::vice
