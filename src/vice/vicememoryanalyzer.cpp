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

// Pure headless static RAM analyzer for VICE C64/C128 snapshots. Performs
// active VIC-II pinning, register-safe 6502 static VIC-II write clustering,
// 8-byte glyph periodicity charset detection, two-pass multi-threshold map
// discovery with non-dominant duplicate-half visual cropping, and 256-page
// memory classification.

#include "vice/vicememoryanalyzer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <QRect>

#include "state.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/vicesnapshot.h"

namespace {

constexpr int kRamSizeBytes = 65536;
constexpr int kPageCount = 256;
constexpr int kPageSizeBytes = 256;
constexpr int kCharsetSlotCount = 32;
constexpr int kCharsetSlotBytes = 2048;

// 6502 static scanner thresholds.
constexpr int kMaxLoadToStoreDistance = 16;
constexpr int kMaxClusterGapBytes = 48;

// 8-byte periodicity charset detector thresholds.
constexpr double kMinCharsetEntropy = 2.2;
constexpr int kMinCharsetDistinctBytes = 24;
constexpr double kMaxCharsetNonZeroByteRatio = 0.35;
constexpr double kMaxCharsetZeroByteRatio = 0.85;
constexpr double kMinCharsetPeriodicityGap = 0.045;
constexpr int kMaxCharset6502CodeHits = 12;
constexpr double kCharsetD018Boost = 0.08;
constexpr double kCharsetCodePenaltyPerHit = 0.01;

// Non-dominant duplicate-half map detector thresholds.
constexpr int kMinDuplicateHalfDimension = 16;
constexpr int kMinNonDominantPairs = 32;
constexpr double kMinNonDominantMatchRatio = 0.70;

// Pass-A multi-threshold tile ceilings and map exclusion heuristics.
constexpr std::array<int, 2> kPassAMapCeilings { 63, 79 };
constexpr int kPassAMaxMapCandidates = 12;

// Returns true when cooperative cancellation has been requested by the caller.
[[nodiscard]] inline bool IsCanceled(const std::atomic<bool>* cancel_flag) noexcept
{
    return cancel_flag != nullptr && cancel_flag->load(std::memory_order_relaxed);
}

// Returns true if `opcode` is a 6502 control-flow instruction (BRK, JSR, RTI,
// JMP abs/ind, RTS, or any conditional branch) that invalidates tracked
// immediate register values across linear scans.
[[nodiscard]] constexpr bool Is6502ControlFlowOpcode(uint8_t opcode) noexcept
{
    switch (opcode) {
    case 0x00U: // BRK
    case 0x10U: // BPL
    case 0x20U: // JSR
    case 0x30U: // BMI
    case 0x40U: // RTI
    case 0x4CU: // JMP abs
    case 0x50U: // BVC
    case 0x60U: // RTS
    case 0x6CU: // JMP (ind)
    case 0x70U: // BVS
    case 0x90U: // BCC
    case 0xB0U: // BCS
    case 0xD0U: // BNE
    case 0xF0U: // BEQ
        return true;
    default:
        return false;
    }
}

// Returns true if `opcode` mutates accumulator A (non-immediate LDA, PLA, TXA,
// TYA, ALU ops, or accumulator shifts/rotates).
[[nodiscard]] constexpr bool Clobbers6502Accumulator(uint8_t opcode) noexcept
{
    switch (opcode) {
    case 0x01U:
    case 0x05U:
    case 0x09U:
    case 0x0AU:
    case 0x0DU:
    case 0x11U:
    case 0x15U:
    case 0x19U:
    case 0x1DU:
    case 0x21U:
    case 0x25U:
    case 0x29U:
    case 0x2AU:
    case 0x2DU:
    case 0x31U:
    case 0x35U:
    case 0x39U:
    case 0x3DU:
    case 0x41U:
    case 0x45U:
    case 0x49U:
    case 0x4AU:
    case 0x4DU:
    case 0x51U:
    case 0x55U:
    case 0x59U:
    case 0x5DU:
    case 0x61U:
    case 0x65U:
    case 0x68U:
    case 0x69U:
    case 0x6AU:
    case 0x6DU:
    case 0x71U:
    case 0x75U:
    case 0x79U:
    case 0x7DU:
    case 0x8AU:
    case 0x98U:
    case 0xA1U:
    case 0xA5U:
    case 0xADU:
    case 0xB1U:
    case 0xB5U:
    case 0xB9U:
    case 0xBDU:
    case 0xE1U:
    case 0xE5U:
    case 0xE9U:
    case 0xEDU:
    case 0xF1U:
    case 0xF5U:
    case 0xF9U:
    case 0xFDU:
        return true;
    default:
        return false;
    }
}

// Returns true if `opcode` mutates index register X (non-immediate LDX, TAX,
// TSX, DEX, or INX).
[[nodiscard]] constexpr bool Clobbers6502RegisterX(uint8_t opcode) noexcept
{
    switch (opcode) {
    case 0xA6U:
    case 0xAAU:
    case 0xAEU:
    case 0xB6U:
    case 0xBAU:
    case 0xBEU:
    case 0xCAU:
    case 0xE8U:
        return true;
    default:
        return false;
    }
}

// Returns true if `opcode` mutates index register Y (non-immediate LDY, TAY,
// DEY, or INY).
[[nodiscard]] constexpr bool Clobbers6502RegisterY(uint8_t opcode) noexcept
{
    switch (opcode) {
    case 0x88U:
    case 0xA4U:
    case 0xA8U:
    case 0xACU:
    case 0xB4U:
    case 0xBCU:
    case 0xC8U:
        return true;
    default:
        return false;
    }
}

// Returns true if `target_address` is one of the tracked VIC-II / CIA2
// registers (`$D018`, `$DD00`, or `$D021`–`$D026`).
[[nodiscard]] constexpr bool IsTrackedVicOrCia2Register(uint16_t target_address) noexcept
{
    return (target_address == 0xD018U)
        || (target_address == 0xDD00U)
        || (target_address >= 0xD021U && target_address <= 0xD026U);
}

// Single tracked 6502 static write to a VIC-II or CIA2 hardware register.
struct StaticVicWrite {
    uint16_t code_address = 0x0000U;
    uint16_t target_register = 0x0000U;
    uint8_t value = 0x00U;
};

// Output of the 6502 static VIC-II scanner: filtered multi-register clusters
// plus a 32-slot bitmask of 2 KiB charset addresses referenced by `$D018`.
struct Static6502ScanOutput {
    std::vector<vchar64::vice::VicRegisterCluster> clusters;
    std::array<bool, kCharsetSlotCount> referenced_charset_slots { };
    bool canceled = false;
};

// Records one register write onto `cluster`, masking 4-bit color registers.
void ApplyWriteToCluster(
    vchar64::vice::VicRegisterCluster& cluster,
    uint16_t target_register,
    uint8_t value) noexcept
{
    switch (target_register) {
    case 0xD018U:
        cluster.d018 = value;
        break;
    case 0xDD00U:
        cluster.dd00 = value;
        break;
    case 0xD021U:
        cluster.d021 = static_cast<uint8_t>(value & 0x0FU);
        break;
    case 0xD022U:
        cluster.d022 = static_cast<uint8_t>(value & 0x0FU);
        break;
    case 0xD023U:
        cluster.d023 = static_cast<uint8_t>(value & 0x0FU);
        break;
    case 0xD024U:
        cluster.d024 = static_cast<uint8_t>(value & 0x0FU);
        break;
    case 0xD025U:
        cluster.d025 = static_cast<uint8_t>(value & 0x0FU);
        break;
    case 0xD026U:
        cluster.d026 = static_cast<uint8_t>(value & 0x0FU);
        break;
    default:
        break;
    }
}

// Performs a register-safe linear 6502 static scan over 64 KiB RAM. Tracks
// exact immediate load -> absolute store pairs ($A9->$8D, $A2->$8E, $A0->$8C),
// advancing +2 on immediate loads, +3 on absolute stores (with a strict
// `pc + 2 < 65536` bounds guard so trailing opcodes near $FFFF never read
// past RAM), and +1 on unknown bytes. Control-flow opcodes invalidate all
// three registers and register-clobbering loads/transfers/ALU ops invalidate
// their target register so stale immediates never leak across branches or
// subroutines. Clusters writes within 48 bytes and rejects single-register
// hits and standalone $DD00-only writes (Kernal/IEC noise). Returns the
// ranked register clusters, referenced charset slots, and cancellation status.
[[nodiscard]] Static6502ScanOutput Scan6502StaticVicClusters(
    const uint8_t* ram_64k,
    uint8_t fallback_vic_bank,
    const std::atomic<bool>* cancel_flag)
{
    Static6502ScanOutput output;
    if (ram_64k == nullptr) {
        return output;
    }

    std::optional<uint8_t> register_a;
    std::optional<uint8_t> register_x;
    std::optional<uint8_t> register_y;
    int load_pc_a = -kRamSizeBytes;
    int load_pc_x = -kRamSizeBytes;
    int load_pc_y = -kRamSizeBytes;

    std::vector<StaticVicWrite> writes;
    writes.reserve(64U);

    int pc = 0;
    while (pc < kRamSizeBytes) {
        if ((pc & 0xFF) == 0 && IsCanceled(cancel_flag)) {
            output.canceled = true;
            return output;
        }

        const uint8_t opcode = ram_64k[pc];
        if (opcode == 0xA9U && (pc + 1) < kRamSizeBytes) {
            register_a = ram_64k[pc + 1];
            load_pc_a = pc;
            pc += 2;
            continue;
        }
        if (opcode == 0xA2U && (pc + 1) < kRamSizeBytes) {
            register_x = ram_64k[pc + 1];
            load_pc_x = pc;
            pc += 2;
            continue;
        }
        if (opcode == 0xA0U && (pc + 1) < kRamSizeBytes) {
            register_y = ram_64k[pc + 1];
            load_pc_y = pc;
            pc += 2;
            continue;
        }

        if ((opcode == 0x8DU || opcode == 0x8EU || opcode == 0x8CU) && (pc + 2) < kRamSizeBytes) {
            const uint16_t target_address = static_cast<uint16_t>(
                static_cast<uint16_t>(ram_64k[pc + 1])
                | static_cast<uint16_t>(static_cast<uint16_t>(ram_64k[pc + 2]) << 8U));

            std::optional<uint8_t> matched_value;
            int matched_load_pc = -kRamSizeBytes;
            if (opcode == 0x8DU) {
                matched_value = register_a;
                matched_load_pc = load_pc_a;
            } else if (opcode == 0x8EU) {
                matched_value = register_x;
                matched_load_pc = load_pc_x;
            } else {
                matched_value = register_y;
                matched_load_pc = load_pc_y;
            }

            if (matched_value.has_value()
                && (pc - matched_load_pc) <= kMaxLoadToStoreDistance
                && IsTrackedVicOrCia2Register(target_address)) {
                writes.push_back(StaticVicWrite {
                    static_cast<uint16_t>(pc),
                    target_address,
                    *matched_value,
                });
            }
            pc += 3;
            continue;
        }

        if (Is6502ControlFlowOpcode(opcode)) {
            register_a.reset();
            register_x.reset();
            register_y.reset();
        } else {
            if (Clobbers6502Accumulator(opcode)) {
                register_a.reset();
            }
            if (Clobbers6502RegisterX(opcode)) {
                register_x.reset();
            }
            if (Clobbers6502RegisterY(opcode)) {
                register_y.reset();
            }
        }
        ++pc;
    }

    // Group nearby writes within `kMaxClusterGapBytes` (48 bytes).
    struct RawCluster {
        vchar64::vice::VicRegisterCluster cluster;
        int last_write_pc = 0;
    };
    std::vector<RawCluster> raw_clusters;
    for (const StaticVicWrite& write : writes) {
        if (!raw_clusters.empty()
            && (static_cast<int>(write.code_address) - raw_clusters.back().last_write_pc) <= kMaxClusterGapBytes) {
            ApplyWriteToCluster(raw_clusters.back().cluster, write.target_register, write.value);
            raw_clusters.back().last_write_pc = static_cast<int>(write.code_address);
        } else {
            RawCluster created;
            created.cluster.codeAddress = write.code_address;
            ApplyWriteToCluster(created.cluster, write.target_register, write.value);
            created.last_write_pc = static_cast<int>(write.code_address);
            raw_clusters.push_back(created);
        }
    }

    // Reject standalone `$DD00`-only clusters (Kernal/IEC noise) and single-register
    // isolated hits, while recording `$D018`-referenced charset slots for boosting.
    for (const RawCluster& raw : raw_clusters) {
        const vchar64::vice::VicRegisterCluster& cluster = raw.cluster;
        const std::optional<uint16_t> referenced_charset = cluster.resolvedCharsetAddress(fallback_vic_bank);
        if (referenced_charset.has_value()) {
            const size_t slot = static_cast<size_t>(*referenced_charset) / static_cast<size_t>(kCharsetSlotBytes);
            if (slot < output.referenced_charset_slots.size()) {
                output.referenced_charset_slots[slot] = true;
            }
        }

        const int register_count = cluster.registerCount();
        const bool is_dd00_only = cluster.dd00.has_value() && register_count == 1;
        if (is_dd00_only || register_count < 2) {
            continue;
        }
        output.clusters.push_back(cluster);
    }

    std::sort(
        output.clusters.begin(),
        output.clusters.end(),
        [](const vchar64::vice::VicRegisterCluster& left, const vchar64::vice::VicRegisterCluster& right) {
            const int left_count = left.registerCount();
            const int right_count = right.registerCount();
            if (left_count != right_count) {
                return left_count > right_count;
            }
            if (left.hasBgPalette() != right.hasBgPalette()) {
                return left.hasBgPalette() > right.hasBgPalette();
            }
            return left.codeAddress < right.codeAddress;
        });

    return output;
}

// Estimates whether a 2 KiB charset block is likely 2bpp 4x8 Multicolor tiles
// rather than a 1bpp Hi-Res font using 2-bit pair asymmetry (`01` vs `10`) and
// three-color pair richness (`01`, `10`, `11`).
[[nodiscard]] bool EstimateMulticolorCharsetHint(const uint8_t* block_2048) noexcept
{
    std::array<int, 4> pair_counts { };
    for (int byte_offset = 0; byte_offset < kCharsetSlotBytes; ++byte_offset) {
        const uint8_t glyph_byte = block_2048[byte_offset];
        ++pair_counts[static_cast<size_t>((glyph_byte >> 6U) & 0x03U)];
        ++pair_counts[static_cast<size_t>((glyph_byte >> 4U) & 0x03U)];
        ++pair_counts[static_cast<size_t>((glyph_byte >> 2U) & 0x03U)];
        ++pair_counts[static_cast<size_t>(glyph_byte & 0x03U)];
    }

    const int non_zero_pairs = pair_counts[1] + pair_counts[2] + pair_counts[3];
    if (non_zero_pairs < 128) {
        return false;
    }

    const double inverse_non_zero_pairs = 1.0 / static_cast<double>(non_zero_pairs);
    const double ratio_01 = static_cast<double>(pair_counts[1]) * inverse_non_zero_pairs;
    const double ratio_10 = static_cast<double>(pair_counts[2]) * inverse_non_zero_pairs;
    const double ratio_11 = static_cast<double>(pair_counts[3]) * inverse_non_zero_pairs;

    return (std::abs(ratio_01 - ratio_10) >= 0.10)
        || (ratio_01 >= 0.25 && ratio_10 >= 0.25 && ratio_11 >= 0.20);
}

// Statistical and structural metrics computed for a single 2 KiB charset slot.
struct CharsetSlotMetrics {
    double periodicity_gap = 0.0;
    double entropy = 0.0;
    int distinct_bytes = 0;
    double max_non_zero_ratio = 0.0;
    double zero_ratio = 0.0;
    int code_hits = 0;
    bool multicolor_hint = false;
};

// Evaluates one 2 KiB slot (`$0000`–`$F800`) and returns its 8-byte vertical
// periodicity gap across non-uniform glyphs, Shannon entropy, distinct byte
// count, non-zero byte dominance, 6502 code cadence, and multicolor hint.
[[nodiscard]] CharsetSlotMetrics ComputeCharsetSlotMetrics(const uint8_t* block_2048) noexcept
{
    CharsetSlotMetrics metrics;

    std::array<int, 256> byte_frequencies { };
    for (int byte_offset = 0; byte_offset < kCharsetSlotBytes; ++byte_offset) {
        ++byte_frequencies[block_2048[byte_offset]];
    }

    int max_non_zero_count = 0;
    constexpr double kInverseBlockLength = 1.0 / static_cast<double>(kCharsetSlotBytes);
    for (size_t value = 0U; value < byte_frequencies.size(); ++value) {
        const int count = byte_frequencies[value];
        if (count == 0) {
            continue;
        }
        ++metrics.distinct_bytes;
        if (value != 0U && count > max_non_zero_count) {
            max_non_zero_count = count;
        }
        const double probability = static_cast<double>(count) * kInverseBlockLength;
        metrics.entropy -= probability * std::log2(probability);
    }
    // Measure non-zero byte dominance separately from zero padding: sparse
    // zero-padded charsets (like Boulder Dash or Super Mario) have high zero
    // ratios yet low non-zero dominance (<= 0.35), whereas repetitive map or
    // fill runs concentrate on a single non-zero tile index and are rejected.
    metrics.max_non_zero_ratio = static_cast<double>(max_non_zero_count) * kInverseBlockLength;
    metrics.zero_ratio = static_cast<double>(byte_frequencies[0]) * kInverseBlockLength;

    // Compare vertical bit correlation inside each non-uniform 8-byte glyph
    // (row r vs row r+1 for r in 0..6) against the inter-glyph boundary
    // (row 7 vs next glyph row 0). Uniform glyphs (all 0x00 or solid bands)
    // are skipped because constant rows inflate both intra- and inter-glyph
    // similarity artificially. Real 8x8 charsets exhibit a strong positive
    // periodicity gap, while screen maps and tile tables have near-zero gap.
    int intra_same_bits = 0;
    int intra_total_bits = 0;
    int inter_same_bits = 0;
    int inter_total_bits = 0;

    for (int glyph = 0; glyph < 256; ++glyph) {
        const int glyph_base = glyph * 8;
        const uint8_t first_row = block_2048[glyph_base];
        bool all_same = true;
        bool any_non_zero = (first_row != 0U);
        for (int row = 1; row < 8; ++row) {
            const uint8_t row_byte = block_2048[glyph_base + row];
            if (row_byte != first_row) {
                all_same = false;
            }
            if (row_byte != 0U) {
                any_non_zero = true;
            }
        }
        if (!any_non_zero || all_same) {
            continue;
        }

        for (int row = 0; row < 7; ++row) {
            const uint8_t diff = static_cast<uint8_t>(
                block_2048[glyph_base + row] ^ block_2048[glyph_base + row + 1]);
            intra_same_bits += 8 - std::popcount(diff);
            intra_total_bits += 8;
        }
        if (glyph < 255) {
            const uint8_t boundary_diff = static_cast<uint8_t>(
                block_2048[glyph_base + 7] ^ block_2048[glyph_base + 8]);
            inter_same_bits += 8 - std::popcount(boundary_diff);
            inter_total_bits += 8;
        }
    }

    if (intra_total_bits > 0 && inter_total_bits > 0) {
        const double intra_correlation = static_cast<double>(intra_same_bits) / static_cast<double>(intra_total_bits);
        const double inter_correlation = static_cast<double>(inter_same_bits) / static_cast<double>(inter_total_bits);
        metrics.periodicity_gap = intra_correlation - inter_correlation;
    }

    // Count 6502 `LD{A,X,Y} #imm; ST{A,X,Y} abs/zp` cadences to penalize/reject code pages.
    for (int offset = 0; offset <= kCharsetSlotBytes - 3; ++offset) {
        const uint8_t first_opcode = block_2048[offset];
        if (first_opcode != 0xA9U && first_opcode != 0xA2U && first_opcode != 0xA0U) {
            continue;
        }
        const uint8_t next_opcode = block_2048[offset + 2];
        if (next_opcode == 0x8DU || next_opcode == 0x8EU || next_opcode == 0x8CU
            || next_opcode == 0x85U || next_opcode == 0x86U || next_opcode == 0x84U) {
            ++metrics.code_hits;
        }
    }

    metrics.multicolor_hint = EstimateMulticolorCharsetHint(block_2048);
    return metrics;
}

// Output of the 2 KiB charset slot detector, pairing ranked discoveries with
// cooperative cancellation status.
struct CharsetDetectionOutput {
    std::vector<vchar64::vice::CharsetDiscovery> discoveries;
    bool canceled = false;
};

// Scans all 32 2 KiB slots (`$0000`–`$F800`) for candidate charsets and pins
// the active VIC-II charset at index 0 when scanning RAM Bank 0 in Text/ECM
// mode. Returns ranked discoveries plus whether cancellation interrupted the
// scan.
[[nodiscard]] CharsetDetectionOutput DetectCharsets(
    const uint8_t* ram_64k,
    int ram_bank,
    const vchar64::vice::ActiveVicSummary& active_vic,
    const std::array<bool, kCharsetSlotCount>& referenced_charset_slots,
    const std::atomic<bool>* cancel_flag)
{
    CharsetDetectionOutput output;
    if (ram_64k == nullptr) {
        return output;
    }

    const bool pin_active_charset = (ram_bank == 0) && !active_vic.isBitmapMode;
    const uint16_t active_aligned_address = static_cast<uint16_t>(active_vic.charsetAddress & 0xF800U);

    for (int slot = 0; slot < kCharsetSlotCount; ++slot) {
        if (IsCanceled(cancel_flag)) {
            output.discoveries.clear();
            output.canceled = true;
            return output;
        }

        const uint16_t slot_address = static_cast<uint16_t>(slot * kCharsetSlotBytes);
        const bool is_active = pin_active_charset && (slot_address == active_aligned_address);
        const bool is_referenced_by_6502 = referenced_charset_slots[static_cast<size_t>(slot)];

        const CharsetSlotMetrics metrics = ComputeCharsetSlotMetrics(ram_64k + slot_address);
        const bool passes_heuristics = (metrics.entropy >= kMinCharsetEntropy)
            && (metrics.distinct_bytes >= kMinCharsetDistinctBytes)
            && (metrics.max_non_zero_ratio <= kMaxCharsetNonZeroByteRatio)
            && (metrics.zero_ratio <= kMaxCharsetZeroByteRatio)
            && (metrics.periodicity_gap >= kMinCharsetPeriodicityGap)
            && (metrics.code_hits < kMaxCharset6502CodeHits);

        if (!is_active && !passes_heuristics) {
            continue;
        }

        vchar64::vice::CharsetDiscovery discovery;
        discovery.address = is_active ? active_vic.charsetAddress : slot_address;
        discovery.periodicityGap = metrics.periodicity_gap;
        discovery.entropy = metrics.entropy;
        discovery.distinctBytes = metrics.distinct_bytes;
        discovery.maxNonZeroByteRatio = metrics.max_non_zero_ratio;
        discovery.multicolorHint = metrics.multicolor_hint;
        discovery.isActiveVic = is_active;
        discovery.referencedBy6502 = is_referenced_by_6502;
        discovery.score = metrics.periodicity_gap
            + (is_referenced_by_6502 ? kCharsetD018Boost : 0.0)
            - (static_cast<double>(metrics.code_hits) * kCharsetCodePenaltyPerHit);
        if (is_active) {
            discovery.suggestedCharacterMode = active_vic.characterMode;
        } else {
            discovery.suggestedCharacterMode = static_cast<uint8_t>(
                metrics.multicolor_hint ? State::CHARACTER_MODE_MULTICOLOR : State::CHARACTER_MODE_HIRES);
        }
        output.discoveries.push_back(discovery);
    }

    std::sort(
        output.discoveries.begin(),
        output.discoveries.end(),
        [](const vchar64::vice::CharsetDiscovery& left, const vchar64::vice::CharsetDiscovery& right) {
            if (left.isActiveVic != right.isActiveVic) {
                return left.isActiveVic > right.isActiveVic;
            }
            if (left.score != right.score) {
                return left.score > right.score;
            }
            return left.address < right.address;
        });

    return output;
}

// Annotates a raw `ViceMapCandidate` with non-dominant duplicate-half metrics
// and translates RAM half 0 into visual map coordinates for `kRowMajor`,
// `kRowMajorFlipY`, and `kColumnMajor`. Returns the annotated `MapDiscovery`.
[[nodiscard]] vchar64::vice::MapDiscovery AnnotateMapDiscovery(
    const uint8_t* ram_64k,
    const vchar64::ViceMapCandidate& candidate,
    int max_tile_index_used,
    vchar64::vice::ViceMapLayout map_layout) noexcept
{
    vchar64::vice::MapDiscovery discovery;
    discovery.address = candidate.address;
    discovery.width = candidate.width;
    discovery.height = candidate.height;
    discovery.byteLength = candidate.byteLength;
    discovery.distinctValues = candidate.distinctValues;
    discovery.score = candidate.score;
    discovery.maxTileIndexUsed = max_tile_index_used;

    if (ram_64k == nullptr || candidate.width < 1 || candidate.height < 1) {
        return discovery;
    }

    const bool is_column_major = (map_layout == vchar64::vice::ViceMapLayout::kColumnMajor);
    const int primary_dimension = is_column_major ? candidate.width : candidate.height;
    if (primary_dimension < kMinDuplicateHalfDimension) {
        return discovery;
    }

    const int half_primary = primary_dimension / 2;
    const int secondary_dimension = is_column_major ? candidate.height : candidate.width;
    const int half_cells = half_primary * secondary_dimension;
    const int full_cells = half_cells * 2;
    if (half_cells <= 0 || (static_cast<int>(candidate.address) + full_cells) > kRamSizeBytes) {
        return discovery;
    }

    const uint8_t* const map_base = ram_64k + candidate.address;
    std::array<int, 256> tile_frequencies { };
    for (int cell = 0; cell < full_cells; ++cell) {
        ++tile_frequencies[map_base[cell]];
    }

    uint8_t dominant = 0U;
    int max_frequency = -1;
    for (size_t tile_value = 0U; tile_value < tile_frequencies.size(); ++tile_value) {
        if (tile_frequencies[tile_value] > max_frequency) {
            max_frequency = tile_frequencies[tile_value];
            dominant = static_cast<uint8_t>(tile_value);
        }
    }
    discovery.dominantTile = dominant;

    // Count matching pairs strictly where at least one half differs from the
    // dominant background tile. Raw cell equality would falsely flag sparse
    // maps dominated by empty space, whereas requiring >= 32 non-dominant
    // pairs with >= 70% agreement isolates true mirrored/duplicated maps.
    int non_dominant_pairs = 0;
    int non_dominant_matches = 0;
    for (int cell = 0; cell < half_cells; ++cell) {
        const uint8_t first_half = map_base[cell];
        const uint8_t second_half = map_base[half_cells + cell];
        if (first_half != dominant || second_half != dominant) {
            ++non_dominant_pairs;
            if (first_half == second_half) {
                ++non_dominant_matches;
            }
        }
    }

    discovery.nonDominantPairs = non_dominant_pairs;
    discovery.nonDominantMatch = (non_dominant_pairs > 0)
        ? (static_cast<double>(non_dominant_matches) / static_cast<double>(non_dominant_pairs))
        : 0.0;

    if (non_dominant_pairs >= kMinNonDominantPairs
        && discovery.nonDominantMatch >= kMinNonDominantMatchRatio) {
        discovery.isDuplicateHalf = true;
        if (map_layout == vchar64::vice::ViceMapLayout::kRowMajorFlipY) {
            // Under RowMajorFlipY, visual row y reads RAM row (height - 1 - y),
            // so RAM half 0 occupies visual rows [height - halfH, height).
            discovery.suggestedUniqueCrop = QRect(
                0,
                candidate.height - half_primary,
                candidate.width,
                half_primary);
        } else if (map_layout == vchar64::vice::ViceMapLayout::kColumnMajor) {
            discovery.suggestedUniqueCrop = QRect(0, 0, half_primary, candidate.height);
        } else {
            discovery.suggestedUniqueCrop = QRect(0, 0, candidate.width, half_primary);
        }
    }

    return discovery;
}

// Marks all 256-byte pages overlapping `[start_address, start_address + byte_length)`
// with `kind`.
void MarkPages(
    std::array<vchar64::vice::MemoryRegionKind, kPageCount>& page_map,
    int start_address,
    int byte_length,
    vchar64::vice::MemoryRegionKind kind) noexcept
{
    if (byte_length <= 0) {
        return;
    }
    const int clamped_start = std::clamp(start_address, 0, kRamSizeBytes - 1);
    const int clamped_end = std::clamp(start_address + byte_length, clamped_start, kRamSizeBytes);
    if (clamped_end <= clamped_start) {
        return;
    }
    const int first_page = clamped_start / kPageSizeBytes;
    const int last_page = (clamped_end - 1) / kPageSizeBytes;
    for (int page = first_page; page <= last_page; ++page) {
        page_map[static_cast<size_t>(page)] = kind;
    }
}

// Classifies all 256 256-byte pages (`$0000`–`$FFFF`) from baseline byte and
// 6502 code heuristics overlaid with discovered maps, charsets, and active
// VIC-II regions. Returns the resulting 256-entry page map.
[[nodiscard]] std::array<vchar64::vice::MemoryRegionKind, kPageCount> ClassifyMemoryPages(
    const uint8_t* ram_64k,
    int ram_bank,
    const vchar64::vice::ViceAnalysisResult& analysis) noexcept
{
    std::array<vchar64::vice::MemoryRegionKind, kPageCount> page_map { };
    page_map.fill(vchar64::vice::MemoryRegionKind::kEmpty);
    if (ram_64k == nullptr) {
        return page_map;
    }

    // 1. Baseline per-page classification: Empty vs Code6502 vs UnknownData.
    for (int page = 0; page < kPageCount; ++page) {
        const uint8_t* const page_data = ram_64k + page * kPageSizeBytes;
        int non_zero_bytes = 0;
        int code_patterns = 0;
        for (int offset = 0; offset < kPageSizeBytes; ++offset) {
            const uint8_t byte_value = page_data[offset];
            if (byte_value != 0U) {
                ++non_zero_bytes;
            }
            if (offset <= kPageSizeBytes - 3) {
                if ((byte_value == 0xA9U || byte_value == 0xA2U || byte_value == 0xA0U)
                    && (page_data[offset + 2] == 0x8DU || page_data[offset + 2] == 0x8EU
                        || page_data[offset + 2] == 0x8CU || page_data[offset + 2] == 0x85U
                        || page_data[offset + 2] == 0x86U || page_data[offset + 2] == 0x84U)) {
                    ++code_patterns;
                } else if (byte_value == 0x20U || byte_value == 0x4CU) {
                    const uint8_t high_byte = page_data[offset + 2];
                    if (high_byte >= 0x08U && high_byte <= 0xF8U) {
                        ++code_patterns;
                    }
                }
            }
        }
        if (non_zero_bytes <= 4) {
            page_map[static_cast<size_t>(page)] = vchar64::vice::MemoryRegionKind::kEmpty;
        } else if (code_patterns >= 5) {
            page_map[static_cast<size_t>(page)] = vchar64::vice::MemoryRegionKind::kCode6502;
        } else {
            page_map[static_cast<size_t>(page)] = vchar64::vice::MemoryRegionKind::kUnknownData;
        }
    }

    // 2. Overlay discovered map candidates.
    for (const vchar64::vice::MapDiscovery& map_discovery : analysis.mapDiscoveries) {
        MarkPages(
            page_map,
            static_cast<int>(map_discovery.address),
            map_discovery.byteLength,
            vchar64::vice::MemoryRegionKind::kMapData);
    }

    // 3. Overlay discovered 2 KiB charsets.
    for (const vchar64::vice::CharsetDiscovery& charset_discovery : analysis.charsets) {
        MarkPages(
            page_map,
            static_cast<int>(charset_discovery.address),
            kCharsetSlotBytes,
            vchar64::vice::MemoryRegionKind::kCharset);
    }

    // 4. Pin active VIC-II Screen RAM and Charset/Bitmap on RAM Bank 0.
    if (ram_bank == 0) {
        MarkPages(
            page_map,
            static_cast<int>(analysis.activeVic.screenRamAddress),
            1024,
            vchar64::vice::MemoryRegionKind::kScreenRam);
        if (analysis.activeVic.isBitmapMode) {
            MarkPages(
                page_map,
                static_cast<int>(analysis.activeVic.bitmapAddress),
                8192,
                vchar64::vice::MemoryRegionKind::kBitmap);
        } else {
            MarkPages(
                page_map,
                static_cast<int>(analysis.activeVic.charsetAddress),
                kCharsetSlotBytes,
                vchar64::vice::MemoryRegionKind::kCharset);
        }
    }

    return page_map;
}

} // namespace

namespace vchar64::vice {

int VicRegisterCluster::registerCount() const noexcept
{
    int count = 0;
    if (d018.has_value()) {
        ++count;
    }
    if (dd00.has_value()) {
        ++count;
    }
    if (d021.has_value()) {
        ++count;
    }
    if (d022.has_value()) {
        ++count;
    }
    if (d023.has_value()) {
        ++count;
    }
    if (d024.has_value()) {
        ++count;
    }
    if (d025.has_value()) {
        ++count;
    }
    if (d026.has_value()) {
        ++count;
    }
    return count;
}

bool VicRegisterCluster::hasBgPalette() const noexcept
{
    return d021.has_value() || d022.has_value() || d023.has_value() || d024.has_value();
}

uint8_t VicRegisterCluster::resolvedVicBank(uint8_t fallback_vic_bank) const noexcept
{
    if (dd00.has_value()) {
        return static_cast<uint8_t>(3U - (*dd00 & 0x03U));
    }
    return static_cast<uint8_t>(fallback_vic_bank & 0x03U);
}

std::optional<uint16_t> VicRegisterCluster::resolvedCharsetAddress(
    uint8_t fallback_vic_bank) const noexcept
{
    if (!d018.has_value()) {
        return std::nullopt;
    }
    const uint16_t bank_base = static_cast<uint16_t>(
        static_cast<uint32_t>(resolvedVicBank(fallback_vic_bank)) * 0x4000U);
    const uint16_t offset = static_cast<uint16_t>(((*d018 & 0x0EU) >> 1U) * 0x0800U);
    return static_cast<uint16_t>(bank_base + offset);
}

std::optional<uint16_t> VicRegisterCluster::resolvedScreenAddress(
    uint8_t fallback_vic_bank) const noexcept
{
    if (!d018.has_value()) {
        return std::nullopt;
    }
    const uint16_t bank_base = static_cast<uint16_t>(
        static_cast<uint32_t>(resolvedVicBank(fallback_vic_bank)) * 0x4000U);
    const uint16_t offset = static_cast<uint16_t>(((*d018 >> 4U) & 0x0FU) * 0x0400U);
    return static_cast<uint16_t>(bank_base + offset);
}

ActiveVicSummary BuildActiveVicSummary(const ViceSnapshot& snapshot) noexcept
{
    const ViceSnapshotInfo& info = snapshot.info();
    const std::array<uint8_t, 64>& vic_registers = snapshot.rawVicRegisters();

    ActiveVicSummary summary;
    summary.vicBank = info.vicBank;
    summary.charsetAddress = info.detectedCharsetAddress;
    summary.bitmapAddress = info.detectedBitmapAddress;
    summary.screenRamAddress = info.detectedScreenRamAddress;
    summary.characterMode = info.detectedVideoMode;
    summary.isBitmapMode = info.detectedBitmapMode;
    summary.isSeuck = info.isSeuck;
    summary.vicBgColors = {
        static_cast<uint8_t>(vic_registers[0x21U] & 0x0FU),
        static_cast<uint8_t>(vic_registers[0x22U] & 0x0FU),
        static_cast<uint8_t>(vic_registers[0x23U] & 0x0FU),
        static_cast<uint8_t>(vic_registers[0x24U] & 0x0FU),
    };
    return summary;
}

ViceAnalysisResult AnalyzeViceSnapshot(
    const ViceSnapshot& snapshot,
    int ram_bank,
    const std::atomic<bool>* cancel_flag)
{
    ViceAnalysisResult result;
    const int bank_count = std::max(1, snapshot.ramBankCount());
    result.ramBank = std::clamp(ram_bank, 0, bank_count - 1);
    result.activeVic = BuildActiveVicSummary(snapshot);

    if (IsCanceled(cancel_flag)) {
        result.wasCanceled = true;
        return result;
    }

    const uint8_t* const ram_64k = snapshot.ramBankData(result.ramBank);
    if (ram_64k == nullptr) {
        return result;
    }

    // Step 1: Register-safe 6502 static VIC-II write scanner.
    Static6502ScanOutput scan_6502 = Scan6502StaticVicClusters(
        ram_64k,
        result.activeVic.vicBank,
        cancel_flag);
    if (scan_6502.canceled) {
        result.wasCanceled = true;
        return result;
    }
    result.vicClusters = std::move(scan_6502.clusters);

    // Step 2: 8-byte periodicity charset detector across all 32 2 KiB slots.
    CharsetDetectionOutput charset_detection = DetectCharsets(
        ram_64k,
        result.ramBank,
        result.activeVic,
        scan_6502.referenced_charset_slots,
        cancel_flag);
    if (charset_detection.canceled) {
        result.wasCanceled = true;
        return result;
    }
    result.charsets = std::move(charset_detection.discoveries);

    // Step 3: Pass-A multi-threshold compact map discovery (`<= 63` and `<= 79`),
    // excluding discovered charsets.
    std::vector<std::pair<int, int>> pass_a_excludes;
    for (const CharsetDiscovery& charset_discovery : result.charsets) {
        pass_a_excludes.emplace_back(static_cast<int>(charset_discovery.address), kCharsetSlotBytes);
    }
    if (result.ramBank == 0 && result.activeVic.isBitmapMode) {
        pass_a_excludes.emplace_back(static_cast<int>(result.activeVic.bitmapAddress), 8192);
    }

    std::vector<MapDiscovery> merged_maps;
    for (const int ceiling : kPassAMapCeilings) {
        if (IsCanceled(cancel_flag)) {
            result.wasCanceled = true;
            return result;
        }
        const std::vector<ViceMapCandidate> raw_candidates = ScanViceMapCandidates(
            ram_64k,
            ceiling,
            pass_a_excludes,
            kPassAMaxMapCandidates,
            cancel_flag);
        if (IsCanceled(cancel_flag)) {
            result.wasCanceled = true;
            return result;
        }

        for (const ViceMapCandidate& candidate : raw_candidates) {
            const MapDiscovery annotated = AnnotateMapDiscovery(
                ram_64k,
                candidate,
                ceiling,
                ViceMapLayout::kRowMajor);

            bool found_duplicate = false;
            for (MapDiscovery& existing : merged_maps) {
                if (existing.address == annotated.address
                    && existing.width == annotated.width
                    && existing.height == annotated.height) {
                    if (annotated.score > existing.score) {
                        existing = annotated;
                    }
                    found_duplicate = true;
                    break;
                }
            }
            if (!found_duplicate) {
                merged_maps.push_back(annotated);
            }
        }
    }

    std::sort(
        merged_maps.begin(),
        merged_maps.end(),
        [](const MapDiscovery& left, const MapDiscovery& right) {
            if (left.score != right.score) {
                return left.score > right.score;
            }
            if (left.address != right.address) {
                return left.address < right.address;
            }
            return left.width < right.width;
        });
    if (static_cast<int>(merged_maps.size()) > kPassAMaxMapCandidates) {
        merged_maps.resize(static_cast<size_t>(kPassAMaxMapCandidates));
    }
    result.mapDiscoveries = std::move(merged_maps);

    // Step 4: 256-page classification (`$0000`–`$FFFF`).
    result.pageMap = ClassifyMemoryPages(ram_64k, result.ramBank, result);
    return result;
}

ViceMapScanResult ScanViceMapDiscoveries(
    const ViceSnapshot& snapshot,
    int ram_bank,
    int max_tile_index,
    ViceMapLayout map_layout,
    const std::vector<std::pair<int, int>>& exclude_ranges,
    const std::atomic<bool>* cancel_flag,
    int max_candidates)
{
    ViceMapScanResult result;
    const int bank_count = std::max(1, snapshot.ramBankCount());
    result.ramBank = std::clamp(ram_bank, 0, bank_count - 1);
    result.maxTileIndex = std::clamp(max_tile_index, 0, 255);
    result.mapLayout = map_layout;

    if (IsCanceled(cancel_flag)) {
        result.wasCanceled = true;
        return result;
    }

    const uint8_t* const ram_64k = snapshot.ramBankData(result.ramBank);
    if (ram_64k == nullptr) {
        return result;
    }

    const int capped_candidates = std::max(1, max_candidates);
    const std::vector<ViceMapCandidate> raw_candidates = ScanViceMapCandidates(
        ram_64k,
        result.maxTileIndex,
        exclude_ranges,
        capped_candidates,
        cancel_flag);
    if (IsCanceled(cancel_flag)) {
        result.wasCanceled = true;
        return result;
    }

    result.mapDiscoveries.reserve(raw_candidates.size());
    for (const ViceMapCandidate& candidate : raw_candidates) {
        if (IsCanceled(cancel_flag)) {
            result.mapDiscoveries.clear();
            result.wasCanceled = true;
            return result;
        }
        result.mapDiscoveries.push_back(
            AnnotateMapDiscovery(ram_64k, candidate, result.maxTileIndex, map_layout));
    }
    return result;
}

} // namespace vchar64::vice
