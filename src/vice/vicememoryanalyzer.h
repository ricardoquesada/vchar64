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
 * @file vicememoryanalyzer.h
 * @brief Pure, stateless, thread-safe, cancelable static RAM analyzer for VICE
 *        C64/C128 snapshots (`vchar64_vice`).
 *
 * Performs two-pass structural discovery over a 64 KiB RAM bank without using
 * `QImage`, `Palette`, `Preferences`, or `Qt6::Widgets`, making it safe to run
 * directly on background `QThreadPool` workers:
 * - **Pass A (`AnalyzeViceSnapshot`)**: Active VIC-II pinning, register-safe
 *   6502 static VIC-II write-cluster scanning, 8-byte periodicity charset
 *   detection, 21x3 spatial variance sprite-bank detection, multi-threshold
 *   compact map discovery (`<= 63` and `<= 79`), and 256-page classification.
 * - **Pass B (`ScanViceMapDiscoveries`)**: Interactive Tile-Table-aware map
 *   scanning with non-dominant duplicate-half detection and exact visual
 *   coordinate mapping for `kRowMajor`, `kRowMajorFlipY`, and `kColumnMajor`.
 */

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <QRect>

#include "vice/viceripper.h"
#include "vice/vicesnapshot.h"

namespace vchar64::vice {

/** @brief High-level semantic classification of a 256-byte page (`$0000`–`$FFFF`) for the 64 KiB Memory Map Bar. */
enum class MemoryRegionKind : uint8_t {
    kEmpty = 0,
    kCode6502 = 1,
    kCharset = 2,
    kScreenRam = 3,
    kTileTable = 4,
    kMapData = 5,
    kSpriteBank = 6,
    kBitmap = 7,
    kUnknownData = 8,
};

/** @brief Active VIC-II hardware telemetry pinned directly from `$D011`/`$D015`/`$D016`/`$D018`/`$D021`–`$D026`/`$DD00`. */
struct ActiveVicSummary {
    uint8_t vicBank = 0U;
    uint16_t charsetAddress = 0x1000U;
    uint16_t bitmapAddress = 0x2000U;
    uint16_t screenRamAddress = 0x0400U;
    uint8_t characterMode = 0U;
    bool isBitmapMode = false;
    bool isSeuck = false;
    std::array<uint8_t, 4> vicBgColors { 0U, 0U, 0U, 0U }; /**< `$D021`..`$D024` masked `& 0x0FU`. */
    std::array<uint8_t, 2> spriteMulticolors { 0U, 0U }; /**< `$D025`..`$D026` masked `& 0x0FU`. */
    uint8_t activeSpriteMask = 0U; /**< Raw `$D015` sprite enable bitmask. */
    int activeSpriteCount = 0; /**< Popcount of `$D015` (`0..8`). */

    [[nodiscard]] bool operator==(const ActiveVicSummary&) const = default;
};

/** @brief Candidate 2 KiB charset slot (`$0000`–`$F800`) scored by 8-byte glyph periodicity. */
struct CharsetDiscovery {
    uint16_t address = 0x0000U; /**< 2 KiB aligned start address (`slot * 2048`). */
    double score = 0.0; /**< Ranking score combining periodicity gap, `$D018` ref boost, and code penalty. */
    double periodicityGap = 0.0; /**< `intra_glyph_vertical_corr - inter_glyph_boundary_corr` across non-uniform glyphs. */
    double entropy = 0.0; /**< Shannon byte entropy in bits (`0..8`). */
    int distinctBytes = 0; /**< Count of distinct byte values observed in the 2 KiB block (`0..256`). */
    double maxNonZeroByteRatio = 0.0; /**< Maximum frequency ratio of any non-zero byte (`0.0..1.0`). */
    bool multicolorHint = false; /**< True when 2-bit pair statistics suggest 4x8 Multicolor tiles over 1bpp fonts. */
    bool isActiveVic = false; /**< True when pinned as the live `$D018`/`$DD00` VIC-II charset on RAM Bank 0. */
    bool referencedBy6502 = false; /**< True when a 6502 `$D018` write resolves to this 2 KiB slot. */
    uint8_t suggestedCharacterMode = 0U; /**< Suggested `State::CharacterMode` when applying this discovery. */

    [[nodiscard]] bool operator==(const CharsetDiscovery&) const = default;
};

/** @brief Clustered 6502 static immediate writes to VIC-II / CIA2 configuration registers within 48 bytes. */
struct VicRegisterCluster {
    uint16_t codeAddress = 0x0000U; /**< Address of the first matched `STA`/`STX`/`STY` instruction in the cluster. */
    std::optional<uint8_t> d018; /**< Raw 8-bit `$D018` VIC memory pointer register. */
    std::optional<uint8_t> dd00; /**< Raw 8-bit `$DD00` CIA2 VIC bank register. */
    std::optional<uint8_t> d021; /**< `$D021` background color (`0..15`). */
    std::optional<uint8_t> d022; /**< `$D022` multicolor 1 / ECM BG1 (`0..15`). */
    std::optional<uint8_t> d023; /**< `$D023` multicolor 2 / ECM BG2 (`0..15`). */
    std::optional<uint8_t> d024; /**< `$D024` ECM BG3 (`0..15`). */
    std::optional<uint8_t> d025; /**< `$D025` sprite multicolor 0 (`0..15`). */
    std::optional<uint8_t> d026; /**< `$D026` sprite multicolor 1 (`0..15`). */

    /** @brief Number of distinct target VIC-II / CIA2 registers captured in this cluster. */
    [[nodiscard]] int registerCount() const noexcept;
    /** @brief Returns `true` if any background/multicolor register (`$D021`–`$D024`) is present. */
    [[nodiscard]] bool hasBgPalette() const noexcept;
    /** @brief Returns `true` if either sprite multicolor register (`$D025`–`$D026`) is present. */
    [[nodiscard]] bool hasSpriteMulticolors() const noexcept;
    /** @brief Resolves the 16 KiB VIC bank (`0..3`), falling back to `fallbackVicBank` if `$DD00` is absent. */
    [[nodiscard]] uint8_t resolvedVicBank(uint8_t fallbackVicBank) const noexcept;
    /** @brief Resolves the 2 KiB charset address if `$D018` is present. */
    [[nodiscard]] std::optional<uint16_t> resolvedCharsetAddress(uint8_t fallbackVicBank) const noexcept;
    /** @brief Resolves the 1 KiB screen RAM address if `$D018` is present. */
    [[nodiscard]] std::optional<uint16_t> resolvedScreenAddress(uint8_t fallbackVicBank) const noexcept;

    [[nodiscard]] bool operator==(const VicRegisterCluster&) const = default;
};

/** @brief Contiguous 64-byte aligned hardware sprite bank discovered by 21x3 spatial variance analysis. */
struct SpriteBankDiscovery {
    uint16_t startAddress = 0x0000U; /**< Start address in 64 KiB RAM (multiple of 64). */
    uint32_t endAddress = 0U; /**< Exclusive end address (`startAddress + spriteCount * 64`, up to `65536`). */
    int spriteCount = 0; /**< Total 64-byte sprite slots in the run (including merged empty spacers). */
    int matchedSlotCount = 0; /**< Number of non-empty slots passing the 21x3 spatial variance predicate. */
    double padZeroRatio = 0.0; /**< Fraction of matched slots whose trailing pad byte (offset 63) is `0x00`. */
    double score = 0.0; /**< Ranking score combining run length and byte-63 zero-padding confidence. */

    [[nodiscard]] bool operator==(const SpriteBankDiscovery&) const = default;
};

/** @brief Candidate level-map hypothesis augmented with non-dominant duplicate-half crop detection. */
struct MapDiscovery {
    uint16_t address = 0x0000U; /**< Start address in 64 KiB RAM (`$0000`–`$FFFF`). */
    int width = 16; /**< Candidate map width in tiles/characters. */
    int height = 16; /**< Candidate map height in tiles/characters. */
    int byteLength = 0; /**< Contiguous valid RAM run length in bytes. */
    int distinctValues = 0; /**< Distinct tile/character indices observed in the run. */
    double score = 0.0; /**< Spatial coherence ranking score from `ScanViceMapCandidates()`. */
    int maxTileIndexUsed = 255; /**< Ceiling `maxTileIndex` that isolated this candidate. */
    bool isDuplicateHalf = false; /**< True when RAM half 0 and RAM half 1 share `>= 70%` of non-dominant cells (`>= 32` pairs). */
    double nonDominantMatch = 0.0; /**< Fraction of non-dominant half-to-half cell pairs that match (`0.0..1.0`). */
    int nonDominantPairs = 0; /**< Count of half-to-half cell pairs where `a != dominantTile || b != dominantTile`. */
    uint8_t dominantTile = 0U; /**< Most frequent byte in the candidate map region. */
    std::optional<QRect> suggestedUniqueCrop; /**< Visual tile-coordinate crop isolating RAM half 0 (`QRect(0, 0, W, H/2)` for `kRowMajor`, `QRect(0, H - H/2, W, H/2)` for `kRowMajorFlipY`, `QRect(0, 0, W/2, H)` for `kColumnMajor`). */

    [[nodiscard]] bool operator==(const MapDiscovery&) const = default;
};

/** @brief Complete Pass-A static RAM analysis output for one 64 KiB bank of a `ViceSnapshot`. */
struct ViceAnalysisResult {
    int ramBank = 0;
    bool wasCanceled = false;
    ActiveVicSummary activeVic { };
    std::vector<CharsetDiscovery> charsets;
    std::vector<VicRegisterCluster> vicClusters;
    std::vector<SpriteBankDiscovery> spriteBanks;
    std::vector<MapDiscovery> mapDiscoveries;
    std::array<MemoryRegionKind, 256> pageMap { };
};

/** @brief Pass-B interactive map discovery output for a caller-specified tile ceiling and layout. */
struct ViceMapScanResult {
    int ramBank = 0;
    int maxTileIndex = 255;
    ViceMapLayout mapLayout = ViceMapLayout::kRowMajor;
    bool wasCanceled = false;
    std::vector<MapDiscovery> mapDiscoveries;
};

/**
 * @brief Builds the pinned active VIC-II hardware telemetry summary directly from
 *        `snapshot`'s parsed telemetry and raw `$D000`–`$D03F` register file.
 */
[[nodiscard]] ActiveVicSummary BuildActiveVicSummary(const ViceSnapshot& snapshot) noexcept;

/**
 * @brief Pass A (Snapshot Open): Performs active VIC-II pinning, register-safe
 *        6502 VIC-II scanning, 8-byte periodicity charset detection, 21x3
 *        spatial variance sprite-bank detection, multi-threshold map discovery
 *        (`<= 63` and `<= 79`), and 256-page classification on `ramBank`.
 *
 * Pure, stateless, and thread-safe; checks `cancelFlag` cooperatively in every
 * loop and returns immediately with `wasCanceled == true` when canceled.
 */
[[nodiscard]] ViceAnalysisResult AnalyzeViceSnapshot(
    const ViceSnapshot& snapshot,
    int ramBank = 0,
    const std::atomic<bool>* cancelFlag = nullptr);

/**
 * @brief Pass B (Interactive Tile-Table Refresh): Re-scans `ramBank` for map
 *        candidates using the user's exact `maxTileIndex`, `mapLayout`, and
 *        `excludeRanges`, annotating each candidate with non-dominant
 *        duplicate-half detection and layout-aware `suggestedUniqueCrop`.
 *
 * Pure, stateless, and thread-safe; checks `cancelFlag` cooperatively in every
 * loop and returns immediately with `wasCanceled == true` when canceled.
 */
[[nodiscard]] ViceMapScanResult ScanViceMapDiscoveries(
    const ViceSnapshot& snapshot,
    int ramBank,
    int maxTileIndex,
    ViceMapLayout mapLayout,
    const std::vector<std::pair<int, int>>& excludeRanges = { },
    const std::atomic<bool>* cancelFlag = nullptr,
    int maxCandidates = 12);

} // namespace vchar64::vice
