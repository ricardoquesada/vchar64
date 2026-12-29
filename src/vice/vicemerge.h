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

#ifndef VCHAR64_VICE_VICEMERGE_H_
#define VCHAR64_VICE_VICEMERGE_H_

// Headless selective asset filtering, compatibility checks, and atomic undoable
// VICE snapshot merge engine (vchar64_vice).
//
// Links strictly against vchar64_core, Qt6::Core, and Qt6::Gui (zero
// Qt6::Widgets, Qt6::Network, or Preferences dependencies) so all merge
// invariants are testable under QTEST_GUILESS_MAIN.

#include <array>
#include <atomic>
#include <cstdint>
#include <utility>
#include <vector>

#include <QImage>
#include <QRgb>
#include <QSize>
#include <QString>

#include "core/result.h"
#include "state.h"
#include "vice/viceripper.h"

namespace vchar64 {

// Strategy for merging a VICE charset into an existing Character-mode project.
enum class ViceCharsetMergeMode : uint8_t {
    // Overwrite the active bank's charset bytes while preserving metadata.
    kReplaceActiveBank = 0,
    // Create a new Charset/Tileset bank for the ripped primary charset, switch
    // to it, apply any ripped tileset/materials to it, and bind any imported
    // map to it.
    kAddNewBank = 1,
};

// Strategy for merging a VICE screen map into an existing project.
enum class ViceMapMergeMode : uint8_t {
    // Append the ripped map as a new map tab and select it.
    kAddNewMapTab = 0,
    // Resize (if needed) and overwrite only the active map.
    kReplaceActiveMap = 1,
};

// Additional opt-in charset bank staged alongside the primary ripped charset.
struct ViceExtraCharsetBank {
    QString name;
    State::CharsetBuffer charset;
};

// User-selected asset subset and merge strategies for ApplyViceMergeToState().
struct ViceMergeSelection {
    // Merge the ripped primary charset (and any extraCharsetBanks) via charsetMode.
    bool importCharset = false;
    ViceCharsetMergeMode charsetMode = ViceCharsetMergeMode::kReplaceActiveBank;
    // Replace target's tileset composition (TileProperties, _tileTable, and
    // optional tile/char colors).
    bool importTileset = false;
    // Replace target's 256-entry 4-bit _charMaterials table.
    bool importMaterials = false;
    // Merge the ripped map via mapMode.
    bool importMap = false;
    ViceMapMergeMode mapMode = ViceMapMergeMode::kAddNewMapTab;
    // Optional custom tab name when mapMode == kAddNewMapTab (trimmed and
    // capped to State::kMaxMapNameLength).
    QString newMapName;
    // Update $D021..$D024 (or $D021 only in Bitmap Multicolor targets).
    bool importVicColors = false;
};

// Self-contained snapshot assets staged for incremental merge into a State.
struct ViceMergePayload {
    // 2,048 bytes in Text/ECM modes.
    State::CharsetBuffer charset;
    // Optional custom bank name used when charsetMode == kAddNewBank.
    QString primaryCharsetBankName;
    // Optional additional charsets appended as charset-only banks (Bank N+1..).
    std::vector<ViceExtraCharsetBank> extraCharsetBanks;
    QSize mapSize { 40, 25 };
    State::MapBuffer mapCells;
    // Optional $D800 4-bit colors parallel to mapCells; empty defaults to
    // State::TILE_COLORS_DEFAULT.
    State::ColorMapBuffer colorCells;
    // Optional Bitmap Screen RAM colors parallel to mapCells; empty defaults to
    // State::kDefaultScreenColor on Bitmap banks.
    State::ScreenColorMapBuffer screenColorCells;
    // Source tile dimensions and layout validated by
    // CheckViceMergeCompatibility().
    State::TileProperties tileProperties { };
    // Arbitrary tile-composition table (numTiles * W * H) when
    // tileProperties.layoutMode == TILE_LAYOUT_ARBITRARY.
    std::vector<uint16_t> tileTable;
    // Optional per-tile foreground colors (One Per Tile).
    State::TileColorsBuffer tileColors;
    // Optional per-char foreground colors (Per Char (Charset)).
    State::CharColorsBuffer charColors;
    State::ForegroundColorMode foregroundColorMode = State::FOREGROUND_COLOR_PER_CHAR;
    // True when tile/char colors came from an explicit RAM table or tile rip
    // and should be applied with importTileset.
    bool hasExplicitTileOrCharColors = false;
    // Optional 256-byte 4-bit character materials table.
    std::vector<uint8_t> charMaterials;
    // Source VIC-II character mode (Hi-Res, Multicolor, Extended Color, or Bitmap).
    State::CharacterMode characterMode = State::CHARACTER_MODE_HIRES;
    bool isBitmapSource = false;
    // $D021..$D024 background and multicolor register values.
    std::array<uint8_t, 4> vicBgColors { 0U, 0U, 0U, 0U };
};

// Asset-level compatibility report for merging a ViceMergePayload into a
// target State.
struct ViceMergeCompatibility {
    bool canMergeCharset = true;
    bool canMergeTileset = true;
    bool canMergeMaterials = true;
    bool canMergeMap = true;
    // True when importMap becomes compatible if importTileset is also selected.
    bool canMergeMapIfTilesetImported = true;
    bool canMergeVicColors = true;
    // True in Bitmap Multicolor targets ($D021 only).
    bool vicColorsBgOnly = false;
    QString incompatibilityReason;
    // Non-fatal compatibility warning (for example, merging C64 VIC-II assets
    // into a non-VIC-II HardwarePlatform project).
    QString compatibilityWarning;
};

// Candidate level-map hypothesis detected inside a 64 KiB C64 RAM dump.
struct ViceMapCandidate {
    // Start address in 64 KiB RAM ($0000..$FFFF).
    uint16_t address = 0x0000U;
    // Candidate map width in tiles or characters.
    int width = 16;
    // Candidate map height in tiles or characters.
    int height = 16;
    // Contiguous valid RAM run length in bytes.
    int byteLength = 0;
    // Distinct tile or character indices observed in the run.
    int distinctValues = 0;
    // Spatial coherence plus structural ranking score (higher is better).
    double score = 0.0;
};

// Cached micro-thumbnails (tileWidth x tileHeight px each) for fast map
// overview and candidate rendering.
struct ViceTileMicroAtlas {
    int tileWidth = 1;
    int tileHeight = 1;
    QRgb backgroundRgb = 0xFF000000U;
    std::vector<QImage> tiles;
};

// Checks compatibility of payload against target.
//
// - Bitmap source or Bitmap target yields canMergeCharset = false and
//   canMergeMap = false.
// - Bitmap Hi-Res target yields canMergeVicColors = false; Bitmap Multicolor
//   target yields canMergeVicColors = true and vicColorsBgOnly = true.
// - Text/ECM target: canMergeMap requires matching tile dimensions (W x H) and
//   requires target.isArbitraryTileLayout() for Arbitrary multi-char
//   (W * H > 1) Tile Table payloads.
[[nodiscard]] ViceMergeCompatibility CheckViceMergeCompatibility(
    const State& target,
    const ViceMergePayload& payload);

// Validates that target can accommodate any newly created Charset/Tileset banks
// requested by `selection` and `payload.extraCharsetBanks` without exceeding
// `State::kMaxCharsetBanks`.
[[nodiscard]] Result<void> CheckViceMergeBankCapacity(
    const State& target,
    const ViceMergePayload& payload,
    const ViceMergeSelection& selection);

// Lightweight overload of CheckViceMergeBankCapacity() accepting only the count
// of extra charset banks without requiring a materialized ViceMergePayload.
[[nodiscard]] Result<void> CheckViceMergeBankCapacity(
    const State& target,
    int extraBankCount,
    const ViceMergeSelection& selection);

// Validates that `target` can add a new map tab of size `mapSize` (when
// `mapMode == kAddNewMapTab`) or resize its active map to `mapSize` (when
// `mapMode == kReplaceActiveMap`) within project map/cell limits.
[[nodiscard]] Result<void> CheckViceMergeMapCapacity(
    const State& target,
    const QSize& mapSize,
    ViceMapMergeMode mapMode);

// Pre-validates all bounds, compatibility, and no-op conditions before opening
// a QUndoStack macro, then executes selected merges atomically.
//
// Fails with zero mutations if any constraint fails, and returns ok(report)
// without opening a macro if no selected section changes target (preventing
// empty Qt 6 undo macros that dirty clean documents and clear Redo history).
// Commands execute in deterministic order inside "Import from VICE Snapshot":
// importCharset -> importTileset -> importMaterials -> importMap ->
// importVicColors so tileset geometry updates before map insertion and newly
// added map tabs receive base VIC colors rather than editing an older map's
// MapColorOverride.
[[nodiscard]] Result<ImportReport> ApplyViceMergeToState(
    State& target,
    const ViceMergePayload& payload,
    const ViceMergeSelection& selection);

// Scans a 64 KiB C64 RAM dump for contiguous regions whose byte values lie
// within [0, maxTileIndex] and ranks candidate (address, width, height) map
// hypotheses by excess 2D spatial autocorrelation.
//
// Regions overlapping excludeRanges ({startAddress, byteLength} pairs, such as
// known charset or tile-table buffers) and long zero-padded gaps are skipped.
// When cancelFlag becomes true during execution, aborts cooperatively and
// returns an empty candidate list.
[[nodiscard]] std::vector<ViceMapCandidate> ScanViceMapCandidates(
    const uint8_t* ram64k,
    int maxTileIndex,
    const std::vector<std::pair<int, int>>& excludeRanges = { },
    int maxCandidates = 12,
    const std::atomic<bool>* cancelFlag = nullptr);

// Estimates how many consecutive rows of mapWidth cells starting at mapAddress
// stay within [0, maxTileIndex] without wrapping past $FFFF.
[[nodiscard]] int EstimateViceMapHeight(
    const uint8_t* ram64k,
    uint16_t mapAddress,
    int mapWidth,
    int maxTileIndex,
    bool map16BitLE = false);

// Precomputes one tileWidth x tileHeight micro-thumbnail per tile in state for
// fast map previews.
[[nodiscard]] ViceTileMicroAtlas BuildViceTileMicroAtlas(const State& state);

// Renders a fast aspect-preserving preview thumbnail of a candidate RAM map
// directly from ram64k using a precomputed ViceTileMicroAtlas.
[[nodiscard]] QImage RenderViceMapCandidateThumbnail(
    const ViceTileMicroAtlas& atlas,
    const uint8_t* ram64k,
    uint16_t mapAddress,
    int mapWidth,
    int mapHeight,
    vice::ViceMapLayout layout,
    bool map16BitLE,
    int maxThumbWidth = 144,
    int maxThumbHeight = 108);

} // namespace vchar64

#endif // VCHAR64_VICE_VICEMERGE_H_
