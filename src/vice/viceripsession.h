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
 * @file viceripsession.h
 * @brief Single-source-of-truth incremental dirty-stage VICE snapshot ripping
 *        engine (`vchar64_vice`).
 *
 * Owns a persistent preview `State`, a single `TileAtlasCache`, active
 * `ViceRipConfig`, `VicePaletteOverrides`, sprite selection mask, and
 * `RipDirtyStage` bitmask. Applies incremental mutations strictly through
 * non-undo direct `State` mutators in deterministic stage order
 * (`kCharset -> kTileset -> kMaterials -> kMap -> kPalette -> kSprites`),
 * invalidates `TileAtlasCache` explicitly only when tile appearance changes,
 * and finalizes non-destructively cropped New Project states and Merge payloads.
 */

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <QRect>

#include "core/entitylayer.h"
#include "core/result.h"
#include "core/spritebank.h"
#include "core/tileatlascache.h"
#include "state.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/vicesnapshot.h"

namespace vchar64::vice {

/** @brief Bitmask flags identifying which incremental ripping stages need re-execution. */
enum class RipDirtyStage : uint32_t {
    kNone = 0U,
    kCharset = 1U << 0U,
    kPalette = 1U << 1U,
    kTileset = 1U << 2U,
    kMaterials = 1U << 3U,
    kMap = 1U << 4U,
    kSprites = 1U << 5U,
    kAll = 0x3FU,
};

/** @brief Converts a `RipDirtyStage` enumerator into its raw `uint32_t` bitmask. */
[[nodiscard]] constexpr uint32_t StageMask(RipDirtyStage stage) noexcept
{
    return static_cast<uint32_t>(stage);
}

/** @brief Returns `true` when all bits of `stage` are present in `mask`. */
[[nodiscard]] constexpr bool HasDirtyStage(uint32_t mask, RipDirtyStage stage) noexcept
{
    const uint32_t bits = StageMask(stage);
    return (bits != 0U) && ((mask & bits) == bits);
}

/**
 * @brief Stateful dirty-stage incremental ripper driving the VICE Snapshot Studio.
 *
 * Links strictly against `vchar64_core`, `Qt6::Core`, and `Qt6::Gui` (zero
 * `Qt6::Widgets`, `Qt6::Network`, or `Preferences` dependencies). Never pushes
 * onto `previewState()->undoStack()`.
 */
class ViceRipSession {
public:
    ViceRipSession() = default;

    /** @brief Builds the default VIC-II `ViceRipConfig` matching `snapshot`'s live hardware state. */
    [[nodiscard]] static ViceRipConfig makeDefaultConfig(const ViceSnapshot& snapshot) noexcept;

    /** @brief Binds a new immutable snapshot (or `nullptr` to reset) and marks `kAll` dirty. */
    void setSnapshot(std::shared_ptr<const ViceSnapshot> snapshot);
    /** @brief Returns the currently bound immutable `ViceSnapshot` (may be null). */
    [[nodiscard]] const std::shared_ptr<const ViceSnapshot>& snapshot() const noexcept;

    /**
     * @brief Updates the active rip configuration and marks ONLY affected `RipDirtyStage` bits.
     *
     * Auto-clears a carried-over `mapCropRect` whenever map identity changes
     * (`mapSize`, `mapRamAddress`, `screenRamAddress` when `mapRamAddress < 0`,
     * `map16BitLE` when `mapRamAddress >= 0`, `mapLayout`, `ramBank`, or
     * `pictureRipMode`) so stale crops never bleed onto a different map. Also
     * clears any explicit sprite selection mask whenever the sprite source
     * changes (`ramBank`, `spriteMode`, `screenRamAddress`/`autoPairSpriteOverlays`
     * in `kActiveVicSprites`, or `spriteBankAddress`/`spriteCount` in `kRamBank`)
     * so switching banks never silently truncates sprites.
     */
    void setConfig(const ViceRipConfig& config);
    /** @brief Returns the active `ViceRipConfig`. */
    [[nodiscard]] const ViceRipConfig& config() const noexcept;

    /** @brief Updates optional `$D021`–`$D026` / global foreground overrides and marks affected stages. */
    void setPaletteOverrides(const VicePaletteOverrides& overrides);
    /** @brief Returns the active `VicePaletteOverrides`. */
    [[nodiscard]] const VicePaletteOverrides& paletteOverrides() const noexcept;

    /** @brief Sets the cherry-pick selection mask for ripped sprites and marks `kSprites`. */
    void setSpriteSelectionMask(const std::vector<bool>& mask);
    /** @brief Returns the current sprite selection mask (auto-sized to all-true until explicitly overridden). */
    [[nodiscard]] const std::vector<bool>& spriteSelectionMask() const noexcept;

    /**
     * @brief Controls whether active VIC-II sprite entities are mirrored onto `previewState()`.
     *
     * Immediately clears or restores `_previewState`'s entity data without re-ripping RAM,
     * and preserves the disabled state across subsequent incremental rebuilds.
     */
    void setPreviewEntitiesEnabled(bool enabled);
    /** @brief Returns `true` when active VIC-II sprite entities are enabled on `previewState()`. */
    [[nodiscard]] bool previewEntitiesEnabled() const noexcept;

    /**
     * @brief Executes ONLY dirty stages in deterministic dependency order
     *        (`kCharset -> kTileset -> kMaterials -> kMap -> kPalette -> kSprites`)
     *        via non-undo direct `State` mutators, keeping `undoStack()->count() == 0`.
     *
     * Calls `tileAtlasCache().markAllDirty()` explicitly ONLY when tile appearance
     * changed (`kAll | kCharset | kTileset | kPalette`), because direct `State`
     * mutators emit zero signals and `TileAtlasCache::sync()` alone does not detect
     * in-place charset or tile-color overwrites. Pure `kMap` (non-`PER_TILE`-guessed),
     * `kMaterials`, and `kSprites` edits leave cached tile sheets untouched (`0` tiles
     * re-rasterized).
     *
     * @return Executed `RipDirtyStage` bitmask (`0` when no snapshot is loaded or no stage was dirty).
     */
    [[nodiscard]] uint32_t syncDirtyStages();

    /** @brief Returns `true` when a snapshot is bound and at least one dirty stage is pending. */
    [[nodiscard]] bool hasPendingDirtyStages() const noexcept;
    /** @brief Returns the raw pending `RipDirtyStage` bitmask. */
    [[nodiscard]] uint32_t pendingDirtyStages() const noexcept;

    /** @brief Returns the persistent preview `State` (null before first `syncDirtyStages()` with a snapshot). */
    [[nodiscard]] const State* previewState() const noexcept;
    /** @brief Returns the single persistent `TileAtlasCache` owned by this session. */
    [[nodiscard]] TileAtlasCache& tileAtlasCache() noexcept;
    /** @brief Const overload returning the session's `TileAtlasCache`. */
    [[nodiscard]] const TileAtlasCache& tileAtlasCache() const noexcept;

    /** @brief Returns the full (unfiltered) `SpriteBank` extracted by the latest `kSprites` stage. */
    [[nodiscard]] const SpriteBank& rippedSprites() const noexcept;
    /** @brief Returns hardware metadata parallel to `rippedSprites().sprites`. */
    [[nodiscard]] const std::vector<ViceSpriteMeta>& rippedSpriteMeta() const noexcept;
    /** @brief Returns unfiltered entity types extracted by the latest `kSprites` stage. */
    [[nodiscard]] const std::vector<EntityType>& rippedEntityTypes() const noexcept;
    /** @brief Returns unfiltered entity placements extracted by the latest `kSprites` stage. */
    [[nodiscard]] const MapEntityLayer& rippedEntityLayer() const noexcept;

    /** @brief Returns the snapshot's 64 VIC-II registers with active `paletteOverrides()` applied. */
    [[nodiscard]] std::array<uint8_t, 64> effectiveVicRegisters() const noexcept;

    /**
     * @brief Returns the normalized, map-clamped active crop rectangle, or `std::nullopt`
     *        if no crop is active, the crop is empty, or it covers the entire map.
     */
    [[nodiscard]] std::optional<QRect> effectiveMapCropRect() const noexcept;

    /**
     * @brief Builds a finalized standalone `State` for "Create New Project" mode.
     *
     * Preserves full selective-import parity (ROM charset fallback with headless
     * `State::makeDefaultCharsetBuffer()` fallback, blank `40x25` map when `!importMap`,
     * default VIC colors when `!importVicColors`, cherry-picked sprite/entity filtering)
     * and applies `config().mapCropRect` non-destructively while preserving shifted
     * cropped entity coordinates without overwriting from `meta.vicX`/`vicY`.
     */
    [[nodiscard]] Result<std::unique_ptr<State>> buildFinalizedNewProjectState(
        const ViceMergeSelection& selection) const;

    /**
     * @brief Builds a finalized `ViceMergePayload` for "Merge into Current Project" mode.
     *
     * When `selection.importMap` is true and a valid sub-region `mapCropRect` is active,
     * slices `mapCells`/`colorCells`, filters & shifts surviving entities by `(-crop.x, -crop.y)`,
     * and sets `payload.preservePreprojectedEntityCoords = true` so `PrepareEntityMerge()`
     * keeps cropped entity coordinates intact.
     */
    [[nodiscard]] ViceMergePayload buildFinalizedMergePayload(
        const ViceMergeSelection& selection) const;

private:
    struct FilteredSpritesResult {
        SpriteBank sprites;
        std::vector<ViceSpriteMeta> sprite_meta;
        std::vector<EntityType> entity_types;
        MapEntityLayer entity_layer;
    };

    void runFullRebuild(const uint8_t* ram_64k, const std::array<uint8_t, 64>& effective_vic);
    void runSpriteStage(const uint8_t* ram_64k, const std::array<uint8_t, 64>& effective_vic);
    void applyPreviewEntitiesToState();
    [[nodiscard]] std::vector<bool> resolvedSpriteSelectionMask() const;
    [[nodiscard]] FilteredSpritesResult buildFilteredSprites() const;

    std::shared_ptr<const ViceSnapshot> _snapshot;
    ViceRipConfig _config { };
    VicePaletteOverrides _paletteOverrides { };
    std::vector<bool> _spriteSelectionMask;
    bool _hasExplicitSpriteMask = false;
    bool _previewEntitiesEnabled = true;

    uint32_t _dirtyStages = static_cast<uint32_t>(RipDirtyStage::kNone);
    bool _needsFullReset = false;

    std::unique_ptr<State> _previewState;
    TileAtlasCache _tileAtlasCache;

    SpriteBank _rippedSprites;
    std::vector<ViceSpriteMeta> _rippedSpriteMeta;
    std::vector<EntityType> _rippedEntityTypes;
    MapEntityLayer _rippedEntityLayer;
};

} // namespace vchar64::vice
