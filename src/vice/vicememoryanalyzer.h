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

#ifndef VCHAR64_VICE_VICEMEMORYANALYZER_H_
#define VCHAR64_VICE_VICEMEMORYANALYZER_H_

// Stateless, thread-safe, cancelable static RAM analyzer for VICE C64/C128
// snapshots (vchar64_vice).
//
// Performs multi-stage structural discovery over a 64 KiB RAM bank without
// using QImage, Palette, Preferences, or Qt6::Widgets so it can run directly
// on background QThreadPool workers:
// - Pass A (AnalyzeViceSnapshot): active VIC-II pinning, register-safe 6502
//   static VIC-II write-cluster scanning ($D011/$D016/$D018/$DD00/$D021..$D024),
//   half/full 1bpp+2bpp charset detection with sprite & bitmap rejection, 8 KiB
//   bitmap detection, live-screen & dormant visual-seam tileset detection,
//   multi-threshold & reverse-lookup map discovery with visual-seam orientation
//   inference, cross-layer Scene Bundle synthesis, and 256-page classification.
// - Pass B (ScanViceTilesetDiscoveries / ScanViceMapDiscoveries): interactive
//   tileset and map rescans targeting the user's active charset, tileset, and
//   map layout, combining screen-anchored live matching with statistical fallback.

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <QRect>
#include <QSize>
#include <QString>

#include "state.h"
#include "vice/viceripper.h"
#include "vice/vicesnapshot.h"

namespace vchar64::vice {

// High-level semantic classification of a 256-byte page ($0000..$FFFF) for the
// 64 KiB Memory Map Bar.
enum class MemoryRegionKind : uint8_t {
    kEmpty = 0,
    kCode6502 = 1,
    kCharset = 2,
    kScreenRam = 3,
    kMapData = 4,
    kBitmap = 5,
    kUnknownData = 6,
    kTileTable = 7,
    kSpriteData = 8,
};

// Provenance of an auto-detected multi-character tileset.
enum class TilesetSourceKind : uint8_t {
    // Contiguous RAM tile table decoded directly from 64 KiB RAM.
    kRamTileTable = 0,
    // Unique multi-character blocks extracted directly from live Screen RAM.
    kLiveScreenBlocks = 1,
    // Structural Shoot-'Em-Up Construction Kit (SEUCK) block layout.
    kSeuckBlocks = 2,
    // Native VChar64 Formulaic charset (Linear, Interleaved, or 2D Sheet).
    kFormulaicCharset = 3,
};

// Active VIC-II hardware telemetry pinned directly from $D011, $D016,
// $D018, $D021..$D024, and $DD00.
struct ActiveVicSummary {
    uint8_t vicBank = 0U;
    uint16_t charsetAddress = 0x1000U;
    uint16_t bitmapAddress = 0x2000U;
    uint16_t screenRamAddress = 0x0400U;
    uint8_t characterMode = 0U;
    bool isBitmapMode = false;
    bool isSeuck = false;
    // $D021..$D024 masked with & 0x0FU.
    std::array<uint8_t, 4> vicBgColors { 0U, 0U, 0U, 0U };

    [[nodiscard]] bool operator==(const ActiveVicSummary&) const = default;
};

// Candidate 2 KiB charset slot ($0000..$F800) scored by 8-byte glyph
// periodicity (1bpp and 2bpp, full 2 KiB or half 1 KiB).
struct CharsetDiscovery {
    // 2 KiB aligned start address (slot * 2048).
    uint16_t address = 0x0000U;
    // Ranking score combining periodicity gap, $D018 ref boost, and code
    // penalty.
    double score = 0.0;
    // Normalized confidence in [0.0, 1.0] for UI badges.
    double confidence = 0.0;
    // Difference (intra_glyph_vertical_corr - inter_glyph_boundary_corr) across
    // non-uniform glyphs.
    double periodicityGap = 0.0;
    // Shannon byte entropy in bits (0..8).
    double entropy = 0.0;
    // Count of distinct byte values observed in the evaluated block (0..256).
    int distinctBytes = 0;
    // Maximum frequency ratio of any non-zero byte (0.0..1.0).
    double maxNonZeroByteRatio = 0.0;
    // True when 2-bit pair statistics suggest 4x8 Multicolor tiles over 1bpp
    // fonts.
    bool multicolorHint = false;
    // True when only the first 1 KiB (128 glyphs) contains clean charset data.
    bool isHalfCharset = false;
    // True when pinned as the live $D018/$DD00 VIC-II charset on RAM Bank 0.
    bool isActiveVic = false;
    // True when a 6502 $D018 write resolves to this 2 KiB slot.
    bool referencedBy6502 = false;
    // Suggested State::CharacterMode when applying this discovery.
    uint8_t suggestedCharacterMode = 0U;

    [[nodiscard]] bool operator==(const CharsetDiscovery&) const = default;
};

// Candidate 8 KiB VIC-II bitmap slot ($0000..$E000) detected via active
// hardware state or stride-320 vertical continuity.
struct BitmapDiscovery {
    uint16_t address = 0x2000U;
    uint16_t screenRamAddress = 0x0400U;
    double score = 0.0;
    double stride320Correlation = 0.0;
    bool isActiveVic = false;
    bool suggestedMulticolor = false;

    [[nodiscard]] bool operator==(const BitmapDiscovery&) const = default;
};

// Candidate multi-character tileset detected from RAM or live Screen RAM.
struct TilesetDiscovery {
    TilesetSourceKind sourceKind = TilesetSourceKind::kRamTileTable;
    uint16_t address = 0x0000U;
    uint16_t charsetAddress = 0x1000U;
    QSize tileSize { 2, 2 };
    int tileCount = 64;
    ViceTileLayout layout = ViceTileLayout::kInterleavedRowMajor;
    // Formulaic layout variant and stride when sourceKind == kFormulaicCharset.
    State::TileLayoutMode formulaicLayoutMode = State::TILE_LAYOUT_FORMULA;
    int tileInterleaved = 1;
    // Optional RAM address (0..0xFFFF) of per-tile colors (e.g. SEUCK $B749).
    int32_t tileColorRamAddress = -1;
    double score = 0.0;
    double seamGap = 0.0;
    double mapCoherence = 0.0;
    // Top-row HUD skip (0..4) for kLiveScreenBlocks extractions.
    int screenOffsetY = 0;
    // True when live-screen blocks follow a regular charset stride pattern.
    bool isFormulaic = false;
    // True when discovered directly from live Screen RAM (Pass-A/Pass-B live scan).
    bool matchedLiveScreen = false;
    // Dimensions of extractedMapCells for kLiveScreenBlocks extractions.
    QSize extractedMapSize { 0, 0 };
    // Explicit row-major tile table for kLiveScreenBlocks extractions.
    std::vector<uint16_t> extractedTileTable;
    // Explicit tile-ID map buffer for kLiveScreenBlocks extractions.
    std::vector<uint16_t> extractedMapCells;
    // Explicit 4-bit color map buffer for kLiveScreenBlocks extractions.
    std::vector<uint8_t> extractedMapColors;

    [[nodiscard]] bool operator==(const TilesetDiscovery&) const = default;
};

// Clustered 6502 static immediate writes to VIC-II / CIA2 configuration
// registers within 48 bytes.
struct VicRegisterCluster {
    // Address of the first matched STA/STX/STY instruction in the cluster.
    uint16_t codeAddress = 0x0000U;
    // Raw 8-bit $D011 VIC control register 1 (ECM bit 6, BMM bit 5).
    std::optional<uint8_t> d011;
    // Raw 8-bit $D016 VIC control register 2 (MCM bit 4).
    std::optional<uint8_t> d016;
    // Raw 8-bit $D018 VIC memory pointer register.
    std::optional<uint8_t> d018;
    // Raw 8-bit $DD00 CIA2 VIC bank register.
    std::optional<uint8_t> dd00;
    // $D021 background color (0..15).
    std::optional<uint8_t> d021;
    // $D022 multicolor 1 / ECM BG1 (0..15).
    std::optional<uint8_t> d022;
    // $D023 multicolor 2 / ECM BG2 (0..15).
    std::optional<uint8_t> d023;
    // $D024 ECM BG3 (0..15).
    std::optional<uint8_t> d024;

    // Returns the number of distinct target VIC-II / CIA2 registers captured in
    // this cluster.
    [[nodiscard]] int registerCount() const noexcept;
    // Returns true if any background or multicolor register ($D021..$D024) is
    // present.
    [[nodiscard]] bool hasBgPalette() const noexcept;
    // Resolves the 16 KiB VIC bank (0..3), falling back to fallbackVicBank if
    // $DD00 is absent.
    [[nodiscard]] uint8_t resolvedVicBank(uint8_t fallbackVicBank) const noexcept;
    // Resolves the 2 KiB charset address if $D018 is present.
    [[nodiscard]] std::optional<uint16_t> resolvedCharsetAddress(uint8_t fallbackVicBank) const noexcept;
    // Resolves the 1 KiB screen RAM address if $D018 is present.
    [[nodiscard]] std::optional<uint16_t> resolvedScreenAddress(uint8_t fallbackVicBank) const noexcept;
    // Resolves State::CharacterMode when $D011 and/or $D016 are captured.
    [[nodiscard]] std::optional<uint8_t> resolvedCharacterMode() const noexcept;

    [[nodiscard]] bool operator==(const VicRegisterCluster&) const = default;
};

// Candidate level-map hypothesis augmented with orientation inference and
// non-dominant duplicate-half crop detection.
struct MapDiscovery {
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
    // Ranking score from ScanViceMapCandidates() or FindMapsMatchingLiveScreen().
    double score = 0.0;
    // Ceiling maxTileIndex that isolated this candidate.
    int maxTileIndexUsed = 255;
    // Suggested map layout inferred from visual seams or live Screen RAM.
    ViceMapLayout suggestedLayout = ViceMapLayout::kRowMajor;
    // True when visual seam scoring or live-screen matching verified suggestedLayout.
    bool layoutInferred = false;
    // True when live-screen tile-ID reverse lookup found this map in RAM.
    bool matchedLiveScreen = false;
    // True when the discovered map stores 2-byte little-endian tile indices.
    bool is16BitLE = false;
    // Fraction [0.0, 1.0] of decoded visible screen tiles verified in RAM.
    // Set when matchedLiveScreen is true; remains 0.0 for structural SEUCK maps.
    double screenMatchRatio = 0.0;
    // True when RAM half 0 and RAM half 1 share >= 70% of non-dominant cells
    // (>= 32 pairs).
    bool isDuplicateHalf = false;
    // Fraction of non-dominant half-to-half cell pairs that match (0.0..1.0).
    double nonDominantMatch = 0.0;
    // Count of half-to-half cell pairs where a != dominantTile ||
    // b != dominantTile.
    int nonDominantPairs = 0;
    // Most frequent byte in the candidate map region.
    uint8_t dominantTile = 0U;
    // Visual tile-coordinate crop isolating RAM half 0: QRect(0, 0, W, H/2) for
    // kRowMajor, QRect(0, H - H/2, W, H/2) for kRowMajorFlipY, and
    // QRect(0, 0, W/2, H) for kColumnMajor.
    std::optional<QRect> suggestedUniqueCrop;

    [[nodiscard]] bool operator==(const MapDiscovery&) const = default;
};

// Cross-linked 1-click Scene Bundle pairing a coherent Charset, Palette/Mode,
// optional Tileset, and optional Map (or Bitmap) into an actionable recipe.
struct ViceSceneDiscovery {
    QString title;
    QString subtitle;
    bool isLiveVic = false;
    bool isBitmap = false;
    bool hasTileset = false;
    bool hasCustomMap = false;
    double confidence = 0.0;
    ViceRipRecipe recipe { };

    [[nodiscard]] bool operator==(const ViceSceneDiscovery&) const = default;
};

// Complete Pass-A static RAM analysis output for one 64 KiB bank of a
// ViceSnapshot.
struct ViceAnalysisResult {
    int ramBank = 0;
    bool wasCanceled = false;
    ActiveVicSummary activeVic { };
    std::vector<CharsetDiscovery> charsets;
    std::vector<BitmapDiscovery> bitmaps;
    std::vector<TilesetDiscovery> tilesets;
    std::vector<VicRegisterCluster> vicClusters;
    std::vector<MapDiscovery> mapDiscoveries;
    std::vector<ViceSceneDiscovery> scenes;
    std::array<MemoryRegionKind, 256> pageMap { };
};

// Pass-B interactive tileset discovery output targeting an explicit charset and
// optional map context.
struct ViceTilesetScanResult {
    int ramBank = 0;
    uint16_t charsetAddress = 0x1000U;
    bool wasCanceled = false;
    std::vector<TilesetDiscovery> tilesets;
};

// Pass-B interactive map discovery output for a caller-specified tile ceiling
// and layout.
struct ViceMapScanResult {
    int ramBank = 0;
    int maxTileIndex = 255;
    ViceMapLayout mapLayout = ViceMapLayout::kRowMajor;
    bool wasCanceled = false;
    std::vector<MapDiscovery> mapDiscoveries;
};

// Builds the pinned active VIC-II hardware telemetry summary directly from
// snapshot's parsed telemetry and raw $D000..$D03F register file.
[[nodiscard]] ActiveVicSummary BuildActiveVicSummary(const ViceSnapshot& snapshot) noexcept;

// Copies `discovery`'s charset address, tile dimensions, count, layout, mode,
// formulaic parameters, table address, and optional per-tile color RAM onto
// `config` without modifying map or screen-override buffers.
void ApplyTilesetDiscoveryToConfig(
    const TilesetDiscovery& discovery,
    ViceRipConfig& config) noexcept;

// Pass A (Snapshot Open): performs active VIC-II pinning, register-safe 6502
// VIC-II scanning, half/full 1bpp+2bpp charset detection with sprite & bitmap
// rejection, 8 KiB bitmap detection, live-screen & dormant tileset detection,
// multi-threshold map discovery with visual-seam orientation inference, Scene
// Bundle synthesis, and 256-page classification on ramBank.
//
// Pure, stateless, and thread-safe; checks cancelFlag cooperatively in every
// loop and returns immediately with wasCanceled == true when canceled.
[[nodiscard]] ViceAnalysisResult AnalyzeViceSnapshot(
    const ViceSnapshot& snapshot,
    int ramBank = 0,
    const std::atomic<bool>* cancelFlag = nullptr);

// Pass B (Interactive Tileset Rescan): scans ramBank for live-screen and RAM
// tile tables paired against charsetAddress (and optional pairedMaps) using
// visual pixel-seam continuity.
[[nodiscard]] ViceTilesetScanResult ScanViceTilesetDiscoveries(
    const ViceSnapshot& snapshot,
    int ramBank,
    uint16_t charsetAddress,
    uint16_t screenRamAddress,
    bool isMulticolor,
    const std::vector<MapDiscovery>& pairedMaps = { },
    const std::vector<std::pair<int, int>>& excludeRanges = { },
    const std::atomic<bool>* cancelFlag = nullptr,
    int maxCandidates = 8,
    bool isEcm = false);

// Pass B (Interactive Map Rescan): scans ramBank for world maps using
// maxTileIndex, mapLayout, and excludeRanges, then annotates duplicate halves.
//
// When activeConfig is non-null and not in pictureRipMode, runs
// FindMapsMatchingLiveScreen() first and pins verified matches at the top.
// Appends deduplicated statistical candidates from ScanViceMapCandidates() as
// fallback, skipping 8-bit statistical scanning when a >256-tile config finds
// live matches.
//
// Pure, stateless, and thread-safe; checks cancelFlag cooperatively in every
// loop and returns immediately with wasCanceled == true when canceled.
[[nodiscard]] ViceMapScanResult ScanViceMapDiscoveries(
    const ViceSnapshot& snapshot,
    int ramBank,
    int maxTileIndex,
    ViceMapLayout mapLayout,
    const std::vector<std::pair<int, int>>& excludeRanges = { },
    const std::atomic<bool>* cancelFlag = nullptr,
    int maxCandidates = 12,
    const ViceRipConfig* activeConfig = nullptr);

} // namespace vchar64::vice

#endif // VCHAR64_VICE_VICEMEMORYANALYZER_H_
