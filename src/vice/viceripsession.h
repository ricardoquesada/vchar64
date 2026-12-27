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

#ifndef VCHAR64_VICE_VICERIPSESSION_H_
#define VCHAR64_VICE_VICERIPSESSION_H_

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <QRect>

#include "core/result.h"
#include "core/tileatlascache.h"
#include "state.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/vicesnapshot.h"

namespace vchar64::vice {

// Bitmask flags identifying which incremental ripping stages need re-execution.
enum class RipDirtyStage : uint32_t {
    kNone = 0U,
    kCharset = 1U << 0U,
    kPalette = 1U << 1U,
    kTileset = 1U << 2U,
    kMaterials = 1U << 3U,
    kMap = 1U << 4U,
    kAll = 0x1FU,
};

// Converts a RipDirtyStage enumerator into its raw uint32_t bitmask.
[[nodiscard]] constexpr uint32_t StageMask(RipDirtyStage stage) noexcept
{
    return static_cast<uint32_t>(stage);
}

// Returns true when all bits of stage are present in mask.
[[nodiscard]] constexpr bool HasDirtyStage(uint32_t mask, RipDirtyStage stage) noexcept
{
    const uint32_t stage_bits = StageMask(stage);
    return (stage_bits != 0U) && ((mask & stage_bits) == stage_bits);
}

// Stateful dirty-stage incremental ripper driving the VICE Snapshot Studio.
//
// Owns a persistent preview State, a single TileAtlasCache, active
// ViceRipConfig, VicePaletteOverrides, and RipDirtyStage bitmask. Applies
// incremental mutations strictly through non-undo direct State mutators in
// deterministic stage order (kCharset -> kTileset -> kMaterials -> kMap ->
// kPalette), invalidates TileAtlasCache explicitly only when tile appearance
// changes, and finalizes non-destructively cropped New Project states and Merge
// payloads.
//
// Links strictly against vchar64_core, Qt6::Core, and Qt6::Gui (zero
// Qt6::Widgets, Qt6::Network, or Preferences dependencies). Never pushes onto
// previewState()->undoStack().
class ViceRipSession {
public:
    ViceRipSession() = default;

    // Not copyable or movable.
    ViceRipSession(const ViceRipSession&) = delete;
    ViceRipSession& operator=(const ViceRipSession&) = delete;

    // Builds the default VIC-II ViceRipConfig matching snapshot's live hardware
    // state.
    [[nodiscard]] static ViceRipConfig makeDefaultConfig(const ViceSnapshot& snapshot) noexcept;

    // Formats a VICE charset bank label as "$XXXX" (or "<prefix> $XXXX" when
    // `prefix` is non-empty), trimmed and capped to State::kMaxBankNameLength.
    [[nodiscard]] static QString formatCharsetBankName(
        uint16_t address,
        const QString& prefix = QString());

    // Binds a new immutable snapshot (or nullptr to reset) and marks kAll
    // dirty. Clears any session-only extra charset addresses.
    void setSnapshot(std::shared_ptr<const ViceSnapshot> snapshot);
    // Returns the currently bound immutable ViceSnapshot (may be null).
    [[nodiscard]] const std::shared_ptr<const ViceSnapshot>& snapshot() const noexcept;

    // Updates session-only extra charset RAM addresses to import as additional
    // banks alongside the primary charset (sorted ascending and deduplicated;
    // never persisted in ViceRipRecipe).
    void setExtraCharsetAddresses(const std::vector<uint16_t>& addresses);
    // Clears all session-only extra charset RAM addresses.
    void clearExtraCharsetAddresses() noexcept;
    // Returns the stored (sorted, deduplicated) extra charset RAM addresses.
    [[nodiscard]] const std::vector<uint16_t>& extraCharsetAddresses() const noexcept;
    // Returns the active extra charset RAM addresses that will be imported as
    // additional banks (empty in pictureRipMode or with no snapshot; excludes
    // the primary charset address; sorted ascending).
    [[nodiscard]] std::vector<uint16_t> effectiveExtraCharsetAddresses() const;

    // Updates the active rip configuration and marks only affected
    // RipDirtyStage bits.
    //
    // Auto-clears a carried-over mapCropRect whenever map identity changes
    // (mapSize, mapRamAddress, screenRamAddress when mapRamAddress < 0,
    // map16BitLE when mapRamAddress >= 0, mapLayout, ramBank, or
    // pictureRipMode) so stale crops never bleed onto a different map.
    void setConfig(const ViceRipConfig& config);
    // Returns the active ViceRipConfig.
    [[nodiscard]] const ViceRipConfig& config() const noexcept;

    // Updates optional $D021..$D024 and global foreground overrides and marks
    // affected stages.
    void setPaletteOverrides(const VicePaletteOverrides& overrides);
    // Returns the active VicePaletteOverrides.
    [[nodiscard]] const VicePaletteOverrides& paletteOverrides() const noexcept;

    // Executes only dirty stages in deterministic dependency order
    // (kCharset -> kTileset -> kMaterials -> kMap -> kPalette) via non-undo
    // direct State mutators, keeping undoStack()->count() == 0.
    //
    // Calls tileAtlasCache().markAllDirty() explicitly only when tile
    // appearance changed (kAll | kCharset | kTileset | kPalette), because
    // direct State mutators emit zero signals and TileAtlasCache::sync() alone
    // does not detect in-place charset or tile-color overwrites. Pure kMap
    // (non-PER_TILE-guessed) and kMaterials edits leave cached tile sheets
    // untouched (0 tiles re-rasterized).
    //
    // Returns the executed RipDirtyStage bitmask, or 0 when no snapshot is
    // loaded or no stage was dirty.
    [[nodiscard]] uint32_t syncDirtyStages();

    // Returns true when a snapshot is bound and at least one dirty stage is
    // pending.
    [[nodiscard]] bool hasPendingDirtyStages() const noexcept;
    // Returns the raw pending RipDirtyStage bitmask.
    [[nodiscard]] uint32_t pendingDirtyStages() const noexcept;

    // Returns the persistent preview State (null before first syncDirtyStages()
    // with a snapshot).
    [[nodiscard]] const State* previewState() const noexcept;
    // Returns the single persistent TileAtlasCache owned by this session.
    [[nodiscard]] TileAtlasCache& tileAtlasCache() noexcept;
    // Returns a const reference to the session's TileAtlasCache.
    [[nodiscard]] const TileAtlasCache& tileAtlasCache() const noexcept;

    // Returns the snapshot's 64 VIC-II registers with active
    // paletteOverrides() applied.
    [[nodiscard]] std::array<uint8_t, 64> effectiveVicRegisters() const noexcept;

    // Returns the normalized, map-clamped active crop rectangle, or
    // std::nullopt if no crop is active, the crop is empty, or it covers the
    // entire map.
    [[nodiscard]] std::optional<QRect> effectiveMapCropRect() const noexcept;

    // Builds a finalized standalone State for "Create New Project" mode.
    //
    // Preserves selective-import parity (ROM charset fallback with headless
    // State::makeDefaultCharsetBuffer() fallback, blank 40x25 map when
    // !importMap, and default VIC colors when !importVicColors) and applies
    // config().mapCropRect non-destructively.
    [[nodiscard]] Result<std::unique_ptr<State>> buildFinalizedNewProjectState(
        const ViceMergeSelection& selection) const;

    // Builds a finalized ViceMergePayload for "Merge into Current Project"
    // mode. When selection.importMap is true and a valid sub-region
    // mapCropRect is active, slices mapCells and colorCells to the crop region.
    // `bankNamePrefix` (for example the snapshot filename stem) prefixes newly
    // created bank labels ("<prefix> $XXXX", falling back to "$XXXX").
    [[nodiscard]] ViceMergePayload buildFinalizedMergePayload(
        const ViceMergeSelection& selection,
        const QString& bankNamePrefix = QString()) const;

private:
    void runFullRebuild(const uint8_t* ram_64k, const std::array<uint8_t, 64>& effective_vic);

    std::shared_ptr<const ViceSnapshot> _snapshot;
    ViceRipConfig _config { };
    VicePaletteOverrides _paletteOverrides { };
    std::vector<uint16_t> _extraCharsetAddresses;

    uint32_t _dirtyStages = static_cast<uint32_t>(RipDirtyStage::kNone);
    bool _needsFullReset = false;

    std::unique_ptr<State> _previewState;
    TileAtlasCache _tileAtlasCache;
};

} // namespace vchar64::vice

#endif // VCHAR64_VICE_VICERIPSESSION_H_
