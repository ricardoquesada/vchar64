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

#include "vice/vicememoryanalyzer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <QLatin1Char>
#include <QRect>
#include <QSize>
#include <QString>
#include <QStringList>

#include "state.h"
#include "vice/vicemerge.h"
#include "vice/viceripper.h"
#include "vice/viceripsession.h"
#include "vice/vicesnapshot.h"
#include "vice/vicetilesetscanner.h"

namespace {

constexpr int kRamSizeBytes = 65536;
constexpr int kPageCount = 256;
constexpr int kPageSizeBytes = 256;
constexpr int kCharsetSlotCount = 32;
constexpr int kCharsetSlotBytes = 2048;
constexpr int kHalfCharsetBytes = 1024;
constexpr int kBitmapSlotCount = 8;
constexpr int kBitmapSlotBytes = 8192;

// 6502 static scanner thresholds.
constexpr int kMaxLoadToStoreDistance = 16;
constexpr int kMaxClusterGapBytes = 48;

// 8-byte periodicity charset detector thresholds.
constexpr double kMinCharsetEntropy = 2.2;
constexpr int kMinCharsetDistinctBytes = 24;
constexpr double kMaxCharsetNonZeroByteRatio = 0.35;
constexpr double kMaxCharsetZeroByteRatio = 0.85;
constexpr double kMinCharsetPeriodicityGap = 0.048;
constexpr double kCharsetD018Boost = 0.08;
constexpr double kCharsetCodePenaltyPerHit = 0.012;

// Non-dominant duplicate-half map detector thresholds.
constexpr int kMinDuplicateHalfDimension = 16;
constexpr int kMinNonDominantPairs = 32;
constexpr double kMinNonDominantMatchRatio = 0.70;

// Pass-A multi-threshold tile ceilings and map exclusion heuristics.
constexpr std::array<int, 4> kPassAMapCeilings { 31, 63, 79, 127 };
constexpr int kPassAMaxMapCandidates = 12;
constexpr int kMaxDormantTablesPerCharset = 4;
constexpr int kMaxFormulaicCandidatesPerCharset = 2;
constexpr size_t kMaxPassACharsetsToProbe = 3U;
constexpr size_t kMaxPassATilesets = 8U;
constexpr size_t kMaxSceneBundles = 4U;

// Structural Shoot-'Em-Up Construction Kit (SEUCK) fixed RAM addresses and dimensions.
constexpr uint16_t kSeuckCharsetAddress = 0xF800U;
constexpr uint16_t kSeuckBlocksAddress = 0x1A00U;
constexpr int kSeuckBlockCount = 128;
constexpr int kSeuckBlockBytes = kSeuckBlockCount * 25;
constexpr int32_t kSeuckBlockColorsAddress = 0xB749;
constexpr uint16_t kSeuckMapAddress = 0x0900U;
constexpr int kSeuckMapWidth = 8;
constexpr int kSeuckMapHeight = 544;
constexpr int kSeuckMapBytes = kSeuckMapWidth * kSeuckMapHeight;

// Returns true when cooperative cancellation has been requested by the caller.
[[nodiscard]] inline bool IsCanceled(const std::atomic<bool>* cancel_flag) noexcept
{
    return cancel_flag != nullptr && cancel_flag->load(std::memory_order_relaxed);
}

// Formats a 16-bit C64 address as `$XXXX` for Scene Bundle titles/subtitles.
[[nodiscard]] QString FormatHex4(uint16_t address)
{
    return QStringLiteral("$%1").arg(static_cast<unsigned int>(address), 4, 16, QLatin1Char('0')).toUpper();
}

// Returns a concise mode tag for Scene Bundle descriptions.
[[nodiscard]] QString ShortModeTag(uint8_t mode)
{
    switch (static_cast<State::CharacterMode>(mode)) {
    case State::CHARACTER_MODE_MULTICOLOR:
        return QStringLiteral("MC");
    case State::CHARACTER_MODE_EXTENDED_COLOR:
        return QStringLiteral("ECM");
    case State::CHARACTER_MODE_BITMAP_HIRES:
        return QStringLiteral("Bitmap HR");
    case State::CHARACTER_MODE_BITMAP_MULTICOLOR:
        return QStringLiteral("Bitmap MC");
    case State::CHARACTER_MODE_HIRES:
    default:
        return QStringLiteral("HR");
    }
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
// registers (`$D011`, `$D016`, `$D018`, `$DD00`, or `$D021`–`$D024`).
[[nodiscard]] constexpr bool IsTrackedVicOrCia2Register(uint16_t target_address) noexcept
{
    return (target_address == 0xD011U)
        || (target_address == 0xD016U)
        || (target_address == 0xD018U)
        || (target_address == 0xDD00U)
        || (target_address >= 0xD021U && target_address <= 0xD024U);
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
    case 0xD011U:
        cluster.d011 = value;
        break;
    case 0xD016U:
        cluster.d016 = value;
        break;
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
    default:
        break;
    }
}

// Performs a register-safe linear 6502 static scan over 64 KiB RAM.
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
        const bool has_palette_or_memory = cluster.hasBgPalette() || cluster.d018.has_value();
        if (!has_palette_or_memory || register_count < 2) {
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

// Estimates whether a charset block is likely 2bpp 4x8 Multicolor tiles
// rather than a 1bpp Hi-Res font using 2-bit pair asymmetry (`01` vs `10`) and
// three-color pair richness (`01`, `10`, `11`).
[[nodiscard]] bool EstimateMulticolorCharsetHint(const uint8_t* block, int byte_count) noexcept
{
    std::array<int, 4> pair_counts { };
    for (int byte_offset = 0; byte_offset < byte_count; ++byte_offset) {
        const uint8_t glyph_byte = block[byte_offset];
        ++pair_counts[static_cast<size_t>((glyph_byte >> 6U) & 0x03U)];
        ++pair_counts[static_cast<size_t>((glyph_byte >> 4U) & 0x03U)];
        ++pair_counts[static_cast<size_t>((glyph_byte >> 2U) & 0x03U)];
        ++pair_counts[static_cast<size_t>(glyph_byte & 0x03U)];
    }

    const int min_pairs = std::max(64, byte_count / 16);
    const int non_zero_pairs = pair_counts[1] + pair_counts[2] + pair_counts[3];
    if (non_zero_pairs < min_pairs) {
        return false;
    }

    const double inverse_non_zero_pairs = 1.0 / static_cast<double>(non_zero_pairs);
    const double ratio_01 = static_cast<double>(pair_counts[1]) * inverse_non_zero_pairs;
    const double ratio_10 = static_cast<double>(pair_counts[2]) * inverse_non_zero_pairs;
    const double ratio_11 = static_cast<double>(pair_counts[3]) * inverse_non_zero_pairs;

    return (std::abs(ratio_01 - ratio_10) >= 0.10)
        || (ratio_01 >= 0.25 && ratio_10 >= 0.25 && ratio_11 >= 0.20);
}

// Statistical and structural metrics computed for a 1 KiB (128 glyphs) or
// 2 KiB (256 glyphs) charset block.
struct CharsetSlotMetrics {
    double periodicity_gap = 0.0;
    double gap_1bpp = 0.0;
    double gap_2bpp = 0.0;
    double entropy = 0.0;
    int distinct_bytes = 0;
    double max_non_zero_ratio = 0.0;
    double zero_ratio = 0.0;
    double stride1_corr = 0.0;
    double stride3_corr = 0.0;
    double sprite_pad63_ratio = 0.0;
    int abs_load_store_hits = 0;
    int control_flow_hits = 0;
    bool is_sprite_block = false;
    bool is_code_block = false;
    bool multicolor_hint = false;
};

// Evaluates a 1 KiB or 2 KiB candidate charset block and computes combined
// 1bpp + 2bpp 8-byte periodicity, stride-1 vs stride-3 sprite discrimination,
// and instruction-coherent 6502 code metrics.
[[nodiscard]] CharsetSlotMetrics ComputeCharsetBlockMetrics(
    const uint8_t* block,
    int byte_count) noexcept
{
    CharsetSlotMetrics metrics;
    const int glyph_count = byte_count / 8;

    std::array<int, 256> byte_frequencies { };
    for (int byte_offset = 0; byte_offset < byte_count; ++byte_offset) {
        ++byte_frequencies[block[byte_offset]];
    }

    int max_non_zero_count = 0;
    const double inverse_block_length = 1.0 / static_cast<double>(byte_count);
    for (size_t value = 0U; value < byte_frequencies.size(); ++value) {
        const int count = byte_frequencies[value];
        if (count == 0) {
            continue;
        }
        ++metrics.distinct_bytes;
        if (value != 0U && count > max_non_zero_count) {
            max_non_zero_count = count;
        }
        const double probability = static_cast<double>(count) * inverse_block_length;
        metrics.entropy -= probability * std::log2(probability);
    }
    metrics.max_non_zero_ratio = static_cast<double>(max_non_zero_count) * inverse_block_length;
    metrics.zero_ratio = static_cast<double>(byte_frequencies[0]) * inverse_block_length;

    // Stride-1 (8x8 charset row) vs Stride-3 (24x21 hardware sprite row)
    // bit correlation over non-empty byte pairs.
    int stride1_same = 0;
    int stride1_total = 0;
    int stride3_same = 0;
    int stride3_total = 0;
    for (int byte_offset = 0; byte_offset < byte_count - 3; ++byte_offset) {
        const uint8_t current_byte = block[byte_offset];
        const uint8_t next1 = block[byte_offset + 1];
        if (current_byte != 0U || next1 != 0U) {
            stride1_same += 8 - std::popcount(static_cast<uint8_t>(current_byte ^ next1));
            stride1_total += 8;
        }
        const uint8_t next3 = block[byte_offset + 3];
        if (current_byte != 0U || next3 != 0U) {
            stride3_same += 8 - std::popcount(static_cast<uint8_t>(current_byte ^ next3));
            stride3_total += 8;
        }
    }
    metrics.stride1_corr = (stride1_total > 0) ? (static_cast<double>(stride1_same) / static_cast<double>(stride1_total)) : 0.0;
    metrics.stride3_corr = (stride3_total > 0) ? (static_cast<double>(stride3_same) / static_cast<double>(stride3_total)) : 0.0;

    // 64-byte hardware sprite padding check (every 64th byte offset 63 is unused).
    const int sprite_slots = byte_count / 64;
    if (sprite_slots >= 16) {
        std::array<int, 256> pad_frequencies { };
        int max_pad = 0;
        for (int slot = 0; slot < sprite_slots; ++slot) {
            const uint8_t pad = block[slot * 64 + 63];
            max_pad = std::max(max_pad, ++pad_frequencies[pad]);
        }
        metrics.sprite_pad63_ratio = static_cast<double>(max_pad) / static_cast<double>(sprite_slots);
    }
    metrics.is_sprite_block = (metrics.distinct_bytes >= 16)
        && ((metrics.stride3_corr > metrics.stride1_corr + 0.015)
            || (metrics.stride3_corr > metrics.stride1_corr - 0.005
                && metrics.sprite_pad63_ratio >= 0.85
                && metrics.zero_ratio > 0.35));

    // Compare 1bpp and 2bpp vertical continuity inside each non-uniform 8-byte
    // glyph against the inter-glyph boundary (row 7 -> next glyph row 0).
    int intra_same_1bpp = 0;
    int intra_same_2bpp = 0;
    int intra_pairs = 0;
    int inter_same_1bpp = 0;
    int inter_same_2bpp = 0;
    int inter_pairs = 0;

    for (int glyph = 0; glyph < glyph_count; ++glyph) {
        const int glyph_base = glyph * 8;
        const uint8_t first_row = block[glyph_base];
        bool all_same = true;
        bool any_non_zero = (first_row != 0U);
        for (int row = 1; row < 8; ++row) {
            const uint8_t row_byte = block[glyph_base + row];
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
            const uint8_t diff = static_cast<uint8_t>(block[glyph_base + row] ^ block[glyph_base + row + 1]);
            intra_same_1bpp += 8 - std::popcount(diff);
            const uint8_t pair_diff = static_cast<uint8_t>((diff | (diff >> 1U)) & 0x55U);
            intra_same_2bpp += 4 - std::popcount(pair_diff);
            ++intra_pairs;
        }
        if (glyph < glyph_count - 1) {
            const uint8_t boundary_diff = static_cast<uint8_t>(block[glyph_base + 7] ^ block[glyph_base + 8]);
            inter_same_1bpp += 8 - std::popcount(boundary_diff);
            const uint8_t pair_diff = static_cast<uint8_t>((boundary_diff | (boundary_diff >> 1U)) & 0x55U);
            inter_same_2bpp += 4 - std::popcount(pair_diff);
            ++inter_pairs;
        }
    }

    if (intra_pairs > 0 && inter_pairs > 0) {
        metrics.gap_1bpp = (static_cast<double>(intra_same_1bpp) / static_cast<double>(intra_pairs * 8))
            - (static_cast<double>(inter_same_1bpp) / static_cast<double>(inter_pairs * 8));
        metrics.gap_2bpp = (static_cast<double>(intra_same_2bpp) / static_cast<double>(intra_pairs * 4))
            - (static_cast<double>(inter_same_2bpp) / static_cast<double>(inter_pairs * 4));
        metrics.periodicity_gap = std::max(metrics.gap_1bpp, metrics.gap_2bpp * 0.72);
    }

    // Instruction-coherent 6502 code check: requires valid RAM/I/O target
    // high bytes on `LD{A,X,Y} #imm; ST{A,X,Y} abs` and valid `JSR/JMP/RTS/RTI`
    // control-flow density rather than matching dithered pixel pairs.
    for (int offset = 0; offset <= byte_count - 5; ++offset) {
        const uint8_t opcode = block[offset];
        if (opcode == 0x20U || opcode == 0x4CU) {
            const uint8_t target_high_byte = block[offset + 2];
            if (target_high_byte >= 0x08U && target_high_byte <= 0xFBU) {
                ++metrics.control_flow_hits;
            }
        } else if (opcode == 0x60U || opcode == 0x40U) {
            ++metrics.control_flow_hits;
        } else if (opcode == 0xA9U || opcode == 0xA2U || opcode == 0xA0U) {
            const uint8_t store_opcode = block[offset + 2];
            if (store_opcode == 0x8DU || store_opcode == 0x8EU || store_opcode == 0x8CU) {
                const uint8_t target_high_byte = block[offset + 4];
                if (target_high_byte >= 0x02U) {
                    ++metrics.abs_load_store_hits;
                }
            }
        }
    }
    const int scale_div = (byte_count >= kCharsetSlotBytes) ? 1 : 2;
    metrics.is_code_block = (metrics.abs_load_store_hits >= (8 / scale_div))
        || (metrics.abs_load_store_hits >= (4 / scale_div) && metrics.control_flow_hits >= (35 / scale_div))
        || (metrics.control_flow_hits >= (180 / scale_div));

    metrics.multicolor_hint = EstimateMulticolorCharsetHint(block, byte_count);
    return metrics;
}

// Evaluates whether `metrics` satisfies charset structural thresholds.
[[nodiscard]] bool PassesCharsetHeuristics(const CharsetSlotMetrics& metrics, int min_distinct) noexcept
{
    return (metrics.entropy >= kMinCharsetEntropy)
        && (metrics.distinct_bytes >= min_distinct)
        && (metrics.max_non_zero_ratio <= kMaxCharsetNonZeroByteRatio)
        && (metrics.zero_ratio <= kMaxCharsetZeroByteRatio)
        && (metrics.periodicity_gap >= kMinCharsetPeriodicityGap)
        && !metrics.is_code_block
        && !metrics.is_sprite_block;
}

// Output of the 8 KiB bitmap detector.
struct BitmapDetectionOutput {
    std::vector<vchar64::vice::BitmapDiscovery> discoveries;
    std::array<bool, kBitmapSlotCount> detected_bitmap_slots { };
    bool canceled = false;
};

// Scans all 8 VIC-II-aligned 8 KiB bitmap slots (`$0000..$E000`) for active or
// dormant C64 40x25 bitmaps using intra-cell continuity and stride-320
// vertical row-7 -> row-0 continuity across the 40-column screen matrix.
[[nodiscard]] BitmapDetectionOutput DetectBitmaps(
    const uint8_t* ram_64k,
    int ram_bank,
    const vchar64::vice::ActiveVicSummary& active_vic,
    const std::vector<vchar64::vice::VicRegisterCluster>& vic_clusters,
    const std::atomic<bool>* cancel_flag)
{
    BitmapDetectionOutput output;
    if (ram_64k == nullptr) {
        return output;
    }

    const bool pin_active_bitmap = (ram_bank == 0) && active_vic.isBitmapMode;
    const uint16_t active_bitmap_aligned = static_cast<uint16_t>(active_vic.bitmapAddress & 0xE000U);

    for (int slot = 0; slot < kBitmapSlotCount; ++slot) {
        if (IsCanceled(cancel_flag)) {
            output.discoveries.clear();
            output.canceled = true;
            return output;
        }
        const uint16_t slot_address = static_cast<uint16_t>(slot * kBitmapSlotBytes);
        const bool is_active = pin_active_bitmap && (slot_address == active_bitmap_aligned);
        if (slot == 0 && !is_active) {
            continue;
        }

        const uint8_t* const block = ram_64k + slot_address;
        std::array<int, 256> byte_frequencies { };
        int non_zero_bytes = 0;
        for (int i = 0; i < 8000; ++i) {
            ++byte_frequencies[block[i]];
            if (block[i] != 0U) {
                ++non_zero_bytes;
            }
        }
        int distinct = 0;
        double entropy = 0.0;
        constexpr double kInv8000 = 1.0 / 8000.0;
        for (int count : byte_frequencies) {
            if (count > 0) {
                ++distinct;
                const double probability = static_cast<double>(count) * kInv8000;
                entropy -= probability * std::log2(probability);
            }
        }

        // Measure intra-cell vertical correlation vs stride-320 (next screen row)
        // continuity vs horizontal cell-edge continuity across the 1,000 cells.
        int intra_same = 0;
        int intra_total = 0;
        int stride320_same = 0;
        int stride320_total = 0;
        int stride8_same = 0;
        int stride8_total = 0;

        for (int cell = 0; cell < 1000; ++cell) {
            const int base = cell * 8;
            for (int row = 0; row < 7; ++row) {
                if (block[base + row] != 0U || block[base + row + 1] != 0U) {
                    intra_same += 8 - std::popcount(static_cast<uint8_t>(block[base + row] ^ block[base + row + 1]));
                    intra_total += 8;
                }
            }
            if (cell + 40 < 1000) {
                const uint8_t bottom_row = block[base + 7];
                const uint8_t next_row0 = block[(cell + 40) * 8];
                if (bottom_row != 0U || next_row0 != 0U) {
                    stride320_same += 8 - std::popcount(static_cast<uint8_t>(bottom_row ^ next_row0));
                    stride320_total += 8;
                }
            }
            if (cell + 1 < 1000) {
                const uint8_t bottom_row = block[base + 7];
                const uint8_t next_cell_row0 = block[(cell + 1) * 8];
                if (bottom_row != 0U || next_cell_row0 != 0U) {
                    stride8_same += 8 - std::popcount(static_cast<uint8_t>(bottom_row ^ next_cell_row0));
                    stride8_total += 8;
                }
            }
        }

        const double intra_corr = (intra_total > 0) ? (static_cast<double>(intra_same) / static_cast<double>(intra_total)) : 0.0;
        const double stride320_corr = (stride320_total > 0) ? (static_cast<double>(stride320_same) / static_cast<double>(stride320_total)) : 0.0;
        const double stride8_corr = (stride8_total > 0) ? (static_cast<double>(stride8_same) / static_cast<double>(stride8_total)) : 0.0;

        // A true 320x200 / 160x200 bitmap has strong vertical continuity both
        // within cells AND across 320-byte screen-row boundaries, significantly
        // exceeding random cell-to-cell boundary correlation (stride8_corr).
        const bool passes = (non_zero_bytes >= 1600)
            && (distinct >= 32)
            && (entropy >= 2.5)
            && (intra_corr >= 0.72)
            && (stride320_corr >= 0.68)
            && ((stride320_corr - stride8_corr) >= 0.065);

        if (!is_active && !passes) {
            continue;
        }

        vchar64::vice::BitmapDiscovery discovery;
        discovery.address = is_active ? active_vic.bitmapAddress : slot_address;
        discovery.isActiveVic = is_active;
        discovery.stride320Correlation = stride320_corr;
        discovery.score = is_active ? 2.0 : (stride320_corr + (stride320_corr - stride8_corr) * 2.0);
        if (is_active) {
            discovery.screenRamAddress = active_vic.screenRamAddress;
            discovery.suggestedMulticolor = (active_vic.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR));
        } else {
            // Look for a 6502 cluster targeting the same 16 KiB VIC bank.
            // Lower-half bitmaps ($4000/$8000/$C000) default Screen RAM to
            // +$2000 so it never overlaps the 8 KiB bitmap payload.
            const uint8_t target_bank = static_cast<uint8_t>((slot_address >> 14U) & 0x03U);
            const bool is_lower_half = ((slot_address & 0x2000U) == 0U);
            const uint32_t slot_start = static_cast<uint32_t>(slot_address);
            const uint32_t slot_end = slot_start + static_cast<uint32_t>(kBitmapSlotBytes);
            const uint32_t default_screen_offset = is_lower_half ? 0x2000U : 0x0400U;
            discovery.screenRamAddress = static_cast<uint16_t>(
                static_cast<uint32_t>(target_bank) * 0x4000U + default_screen_offset);
            discovery.suggestedMulticolor = EstimateMulticolorCharsetHint(block, 4096);

            const vchar64::vice::VicRegisterCluster* best_cluster = nullptr;
            std::optional<uint16_t> best_screen_address;
            std::optional<uint8_t> best_mode;
            int best_rank = 0;
            for (const vchar64::vice::VicRegisterCluster& cluster : vic_clusters) {
                if (cluster.resolvedVicBank(active_vic.vicBank) != target_bank) {
                    continue;
                }
                // Skip clusters that explicitly configure a displayed text/ECM
                // screen (DEN=1, BMM=0), while retaining screen-blanked setup
                // clusters ($D011=$0B) whose $D018/$D016 belong to the bitmap.
                if (cluster.d011.has_value() && ((*cluster.d011 & 0x30U) == 0x10U)) {
                    continue;
                }
                std::optional<uint16_t> non_overlapping_screen;
                if (const std::optional<uint16_t> resolved_screen = cluster.resolvedScreenAddress(active_vic.vicBank)) {
                    const uint32_t screen_start = static_cast<uint32_t>(*resolved_screen);
                    if (screen_start < slot_start || screen_start >= slot_end) {
                        non_overlapping_screen = *resolved_screen;
                    }
                }
                const std::optional<uint8_t> resolved_mode = cluster.resolvedCharacterMode();
                if (!non_overlapping_screen.has_value() && !resolved_mode.has_value()) {
                    continue;
                }

                int rank = 0;
                if (resolved_mode.has_value()
                    && State::isBitmapMode(static_cast<State::CharacterMode>(*resolved_mode))) {
                    rank += 8;
                }
                if (cluster.d018.has_value()
                    && (((*cluster.d018 & 0x08U) != 0U) != is_lower_half)) {
                    rank += 4;
                }
                if (non_overlapping_screen.has_value()) {
                    rank += 2;
                }
                if (resolved_mode.has_value()) {
                    rank += 1;
                }

                if (best_cluster == nullptr || rank > best_rank) {
                    best_cluster = &cluster;
                    best_screen_address = non_overlapping_screen;
                    best_mode = resolved_mode;
                    best_rank = rank;
                }
            }
            if (best_cluster != nullptr) {
                if (best_screen_address.has_value()) {
                    discovery.screenRamAddress = *best_screen_address;
                }
                if (best_mode.has_value()) {
                    discovery.suggestedMulticolor = (*best_mode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR))
                        || (*best_mode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
                }
            }
        }

        output.detected_bitmap_slots[static_cast<size_t>(slot)] = true;
        output.discoveries.push_back(discovery);
    }

    std::sort(
        output.discoveries.begin(),
        output.discoveries.end(),
        [](const vchar64::vice::BitmapDiscovery& lhs, const vchar64::vice::BitmapDiscovery& rhs) {
            if (lhs.isActiveVic != rhs.isActiveVic) {
                return lhs.isActiveVic > rhs.isActiveVic;
            }
            if (lhs.score != rhs.score) {
                return lhs.score > rhs.score;
            }
            return lhs.address < rhs.address;
        });

    return output;
}

// Output of the 2 KiB charset slot detector, pairing ranked discoveries with
// detected sprite slots and cancellation status.
struct CharsetDetectionOutput {
    std::vector<vchar64::vice::CharsetDiscovery> discoveries;
    std::array<bool, kCharsetSlotCount> sprite_slots { };
    bool canceled = false;
};

// Scans all 32 2 KiB slots (`$0000`–`$F800`) for candidate charsets and pins
// the active VIC-II charset at index 0 when scanning RAM Bank 0 in Text/ECM
// mode.
[[nodiscard]] CharsetDetectionOutput DetectCharsets(
    const uint8_t* ram_64k,
    int ram_bank,
    const vchar64::vice::ActiveVicSummary& active_vic,
    const std::array<bool, kCharsetSlotCount>& referenced_charset_slots,
    const std::array<bool, kBitmapSlotCount>& detected_bitmap_slots,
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

        // Never treat Zero Page / Stack / Screen ($0000-$07FF) as a charset unless active VIC.
        if (slot == 0 && !is_active) {
            continue;
        }

        // Exclude slots inside a strongly detected 8 KiB bitmap unless active text charset.
        const size_t bitmap_slot = static_cast<size_t>(slot / 4);
        if (!is_active && detected_bitmap_slots[bitmap_slot]) {
            continue;
        }

        const CharsetSlotMetrics full_metrics = ComputeCharsetBlockMetrics(ram_64k + slot_address, kCharsetSlotBytes);
        if (full_metrics.is_sprite_block && !is_active) {
            output.sprite_slots[static_cast<size_t>(slot)] = true;
            continue;
        }

        const bool passes_full = PassesCharsetHeuristics(full_metrics, kMinCharsetDistinctBytes);
        bool is_half_charset = false;
        CharsetSlotMetrics chosen_metrics = full_metrics;

        if (!passes_full) {
            // Check the first 1 KiB (128 glyphs) for games that pack 128 chars
            // in the first half and 6502 code/tables in the second half (e.g., Boulder Dash $3000).
            const CharsetSlotMetrics half_metrics = ComputeCharsetBlockMetrics(ram_64k + slot_address, kHalfCharsetBytes);
            if (PassesCharsetHeuristics(half_metrics, 20) && half_metrics.periodicity_gap >= 0.065) {
                chosen_metrics = half_metrics;
                is_half_charset = true;
            }
        }

        const bool passes_heuristics = passes_full || is_half_charset;
        if (!is_active && !passes_heuristics) {
            continue;
        }

        vchar64::vice::CharsetDiscovery discovery;
        discovery.address = is_active ? active_vic.charsetAddress : slot_address;
        discovery.periodicityGap = chosen_metrics.periodicity_gap;
        discovery.entropy = chosen_metrics.entropy;
        discovery.distinctBytes = chosen_metrics.distinct_bytes;
        discovery.maxNonZeroByteRatio = chosen_metrics.max_non_zero_ratio;
        discovery.multicolorHint = chosen_metrics.multicolor_hint;
        discovery.isHalfCharset = is_half_charset;
        discovery.isActiveVic = is_active;
        discovery.referencedBy6502 = is_referenced_by_6502;
        discovery.score = chosen_metrics.periodicity_gap
            + (is_referenced_by_6502 ? kCharsetD018Boost : 0.0)
            - (static_cast<double>(chosen_metrics.abs_load_store_hits) * kCharsetCodePenaltyPerHit);
        discovery.confidence = std::clamp(
            is_active ? 1.0 : (discovery.score / 0.25),
            0.15,
            1.0);
        if (is_active) {
            discovery.suggestedCharacterMode = active_vic.characterMode;
        } else {
            discovery.suggestedCharacterMode = static_cast<uint8_t>(
                chosen_metrics.multicolor_hint ? State::CHARACTER_MODE_MULTICOLOR : State::CHARACTER_MODE_HIRES);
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

// Re-computes `suggestedUniqueCrop` on an existing `MapDiscovery` after
// duplicate-half detection or visual-seam orientation inference updates
// `suggestedLayout`.
void RefreshDuplicateHalfCropForLayout(vchar64::vice::MapDiscovery& discovery) noexcept
{
    if (!discovery.isDuplicateHalf) {
        return;
    }
    const bool is_column_major = (discovery.suggestedLayout == vchar64::vice::ViceMapLayout::kColumnMajor);
    const int primary_dimension = is_column_major ? discovery.width : discovery.height;
    const int half_primary = primary_dimension / 2;
    if (half_primary < 1) {
        return;
    }
    if (discovery.suggestedLayout == vchar64::vice::ViceMapLayout::kRowMajorFlipY) {
        discovery.suggestedUniqueCrop = QRect(
            0,
            discovery.height - half_primary,
            discovery.width,
            half_primary);
    } else if (is_column_major) {
        discovery.suggestedUniqueCrop = QRect(0, 0, half_primary, discovery.height);
    } else {
        discovery.suggestedUniqueCrop = QRect(0, 0, discovery.width, half_primary);
    }
}

// Annotates an existing 8-bit `MapDiscovery` in place with non-dominant
// duplicate-half metrics and a layout-aware `suggestedUniqueCrop`. Skips
// 16-bit LE maps because duplicate-half analysis operates on single-byte cells.
void AnnotateDuplicateHalf(
    const uint8_t* ram_64k,
    vchar64::vice::MapDiscovery& discovery) noexcept
{
    discovery.isDuplicateHalf = false;
    discovery.nonDominantMatch = 0.0;
    discovery.nonDominantPairs = 0;
    discovery.dominantTile = 0U;
    discovery.suggestedUniqueCrop.reset();

    if (ram_64k == nullptr || discovery.is16BitLE || discovery.width < 1 || discovery.height < 1) {
        return;
    }

    const vchar64::vice::ViceMapLayout map_layout = discovery.suggestedLayout;
    const bool is_column_major = (map_layout == vchar64::vice::ViceMapLayout::kColumnMajor);
    const int primary_dimension = is_column_major ? discovery.width : discovery.height;
    if (primary_dimension < kMinDuplicateHalfDimension) {
        return;
    }

    const int half_primary = primary_dimension / 2;
    const int secondary_dimension = is_column_major ? discovery.height : discovery.width;
    const int half_cells = half_primary * secondary_dimension;
    const int full_cells = half_cells * 2;
    if (half_cells <= 0 || (static_cast<int>(discovery.address) + full_cells) > kRamSizeBytes) {
        return;
    }

    const uint8_t* const map_base = ram_64k + discovery.address;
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
        RefreshDuplicateHalfCropForLayout(discovery);
    }
}

// Annotates a raw `ViceMapCandidate` with non-dominant duplicate-half metrics
// and translates RAM half 0 into visual map coordinates for `kRowMajor`,
// `kRowMajorFlipY`, and `kColumnMajor`.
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
    discovery.suggestedLayout = map_layout;
    AnnotateDuplicateHalf(ram_64k, discovery);
    return discovery;
}

// Returns true when two RAM map spans overlap by at least 50% of the shorter
// span's byte length.
[[nodiscard]] bool MapsSignificantlyOverlap(
    uint16_t first_address,
    int first_length,
    uint16_t second_address,
    int second_length) noexcept
{
    const int first_start = static_cast<int>(first_address);
    const int clamped_first_length = std::max(1, first_length);
    const int first_end = first_start + clamped_first_length;

    const int second_start = static_cast<int>(second_address);
    const int clamped_second_length = std::max(1, second_length);
    const int second_end = second_start + clamped_second_length;

    const int overlap = std::min(first_end, second_end) - std::max(first_start, second_start);
    return overlap > 0 && overlap * 2 >= std::min(clamped_first_length, clamped_second_length);
}

// Probes the fixed SEUCK 5x5 block table at `$1A00` and returns a
// `TilesetDiscovery` paired with `charset_address` when any block byte is
// non-zero.
[[nodiscard]] std::optional<vchar64::vice::TilesetDiscovery> ProbeSeuckTileset(
    const uint8_t* ram_64k,
    uint16_t charset_address)
{
    bool any_non_zero_block = false;
    for (int i = 0; i < kSeuckBlockBytes; ++i) {
        if (ram_64k[kSeuckBlocksAddress + i] != 0U) {
            any_non_zero_block = true;
            break;
        }
    }
    if (!any_non_zero_block) {
        return std::nullopt;
    }

    vchar64::vice::TilesetDiscovery seuck_tileset;
    seuck_tileset.sourceKind = vchar64::vice::TilesetSourceKind::kSeuckBlocks;
    seuck_tileset.address = kSeuckBlocksAddress;
    seuck_tileset.charsetAddress = charset_address;
    seuck_tileset.tileSize = QSize(5, 5);
    seuck_tileset.tileCount = kSeuckBlockCount;
    seuck_tileset.layout = vchar64::vice::ViceTileLayout::kInterleavedRowMajor;
    seuck_tileset.tileColorRamAddress = kSeuckBlockColorsAddress;
    seuck_tileset.score = 1.0;
    return seuck_tileset;
}

// Marks all 256-byte pages overlapping `[start_address, start_address + byte_length)`
// with `kind`.
void MarkPages(
    std::array<vchar64::vice::MemoryRegionKind, kPageCount>& page_map,
    int start_address,
    int byte_length,
    vchar64::vice::MemoryRegionKind kind) noexcept
{
    if (byte_length <= 0 || start_address >= kRamSizeBytes) {
        return;
    }
    const int64_t raw_start = static_cast<int64_t>(start_address);
    const int64_t raw_end = raw_start + static_cast<int64_t>(byte_length);
    if (raw_end <= 0) {
        return;
    }
    const int clamped_start = static_cast<int>(std::clamp<int64_t>(raw_start, 0, kRamSizeBytes));
    const int clamped_end = static_cast<int>(std::clamp<int64_t>(raw_end, clamped_start, kRamSizeBytes));
    if (clamped_end <= clamped_start) {
        return;
    }
    const int first_page = clamped_start / kPageSizeBytes;
    const int last_page = (clamped_end - 1) / kPageSizeBytes;
    for (int page = first_page; page <= last_page; ++page) {
        page_map[static_cast<size_t>(page)] = kind;
    }
}

// Classifies all 256 256-byte pages (`$0000`–`$FFFF`) from baseline occupancy
// and `CollectBaselineCodeRanges()` 6502 code ranges overlaid with sprites,
// maps, tile tables, charsets, bitmaps, and active VIC-II regions.
[[nodiscard]] std::array<vchar64::vice::MemoryRegionKind, kPageCount> ClassifyMemoryPages(
    const uint8_t* ram_64k,
    int ram_bank,
    const vchar64::vice::ViceAnalysisResult& analysis,
    const std::array<bool, kCharsetSlotCount>& sprite_slots,
    const std::vector<std::pair<int, int>>& code_ranges) noexcept
{
    std::array<vchar64::vice::MemoryRegionKind, kPageCount> page_map { };
    page_map.fill(vchar64::vice::MemoryRegionKind::kEmpty);
    if (ram_64k == nullptr) {
        return page_map;
    }

    // 1. Baseline per-page classification: Empty vs UnknownData, overlaid with
    //    CollectBaselineCodeRanges() so PETSCII 0x20 space pages are never
    //    misclassified as 6502 code.
    for (int page = 0; page < kPageCount; ++page) {
        const uint8_t* const page_data = ram_64k + page * kPageSizeBytes;
        int non_zero_bytes = 0;
        for (int offset = 0; offset < kPageSizeBytes; ++offset) {
            if (page_data[offset] != 0U) {
                ++non_zero_bytes;
                if (non_zero_bytes > 4) {
                    break;
                }
            }
        }
        page_map[static_cast<size_t>(page)] = (non_zero_bytes <= 4)
            ? vchar64::vice::MemoryRegionKind::kEmpty
            : vchar64::vice::MemoryRegionKind::kUnknownData;
    }
    for (const std::pair<int, int>& code_range : code_ranges) {
        MarkPages(
            page_map,
            code_range.first,
            code_range.second,
            vchar64::vice::MemoryRegionKind::kCode6502);
    }

    // 2. Overlay detected sprite blocks.
    for (int slot = 0; slot < kCharsetSlotCount; ++slot) {
        if (sprite_slots[static_cast<size_t>(slot)]) {
            MarkPages(
                page_map,
                slot * kCharsetSlotBytes,
                kCharsetSlotBytes,
                vchar64::vice::MemoryRegionKind::kSpriteData);
        }
    }

    // 3. Overlay discovered map candidates.
    for (const vchar64::vice::MapDiscovery& map_discovery : analysis.mapDiscoveries) {
        MarkPages(
            page_map,
            static_cast<int>(map_discovery.address),
            map_discovery.byteLength,
            vchar64::vice::MemoryRegionKind::kMapData);
    }

    // 4. Overlay discovered RAM tile tables (including SEUCK 5x5 block tables).
    for (const vchar64::vice::TilesetDiscovery& tileset_discovery : analysis.tilesets) {
        if (tileset_discovery.sourceKind == vchar64::vice::TilesetSourceKind::kRamTileTable
            || tileset_discovery.sourceKind == vchar64::vice::TilesetSourceKind::kSeuckBlocks) {
            const int bytes = tileset_discovery.tileCount
                * std::max(1, tileset_discovery.tileSize.width())
                * std::max(1, tileset_discovery.tileSize.height());
            MarkPages(
                page_map,
                static_cast<int>(tileset_discovery.address),
                bytes,
                vchar64::vice::MemoryRegionKind::kTileTable);
        }
    }

    // 5. Overlay discovered 8 KiB bitmaps.
    for (const vchar64::vice::BitmapDiscovery& bitmap_discovery : analysis.bitmaps) {
        MarkPages(
            page_map,
            static_cast<int>(bitmap_discovery.address),
            kBitmapSlotBytes,
            vchar64::vice::MemoryRegionKind::kBitmap);
    }

    // 6. Overlay discovered 2 KiB charsets.
    for (const vchar64::vice::CharsetDiscovery& charset_discovery : analysis.charsets) {
        MarkPages(
            page_map,
            static_cast<int>(charset_discovery.address),
            kCharsetSlotBytes,
            vchar64::vice::MemoryRegionKind::kCharset);
    }

    // 7. Pin active VIC-II Screen RAM and Charset/Bitmap on RAM Bank 0.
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
                kBitmapSlotBytes,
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

// Attaches the first live-screen-matched map from `maps` compatible with
// `tileset` onto `scene`, setting `scene.hasCustomMap` when a match is found.
void AttachMatchedLiveScreenMap(
    const std::vector<vchar64::vice::MapDiscovery>& maps,
    const vchar64::vice::TilesetDiscovery& tileset,
    vchar64::vice::ViceSceneDiscovery& scene) noexcept
{
    const int max_allowed_tile = (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset
                                     || tileset.sourceKind == vchar64::vice::TilesetSourceKind::kSeuckBlocks)
        ? std::max(0, tileset.tileCount - 1)
        : (tileset.tileCount + 16);
    for (const vchar64::vice::MapDiscovery& map_discovery : maps) {
        if (!map_discovery.matchedLiveScreen) {
            continue;
        }
        if (map_discovery.maxTileIndexUsed > max_allowed_tile) {
            continue;
        }
        scene.hasCustomMap = true;
        scene.recipe.config.mapRamAddress = static_cast<int32_t>(map_discovery.address);
        scene.recipe.config.mapSize = QSize(map_discovery.width, map_discovery.height);
        scene.recipe.config.mapLayout = map_discovery.suggestedLayout;
        scene.recipe.config.map16BitLE = map_discovery.is16BitLE;
        scene.recipe.config.mapCropRect = map_discovery.suggestedUniqueCrop;
        return;
    }
}

// Builds the pinned Live VIC-II Screen (or Bitmap) Scene Bundle at index 0.
[[nodiscard]] vchar64::vice::ViceSceneDiscovery BuildLiveVicScene(
    const vchar64::vice::ViceSnapshot& snapshot,
    const vchar64::vice::ViceAnalysisResult& analysis)
{
    vchar64::vice::ViceSceneDiscovery live_scene;
    live_scene.isLiveVic = true;
    live_scene.isBitmap = analysis.activeVic.isBitmapMode;
    live_scene.confidence = 1.0;
    live_scene.recipe.config = vchar64::vice::ViceRipSession::makeDefaultConfig(snapshot);
    live_scene.recipe.config.ramBank = analysis.ramBank;
    if (analysis.activeVic.isBitmapMode) {
        live_scene.title = QStringLiteral("Live VIC-II Bitmap");
        live_scene.subtitle = QStringLiteral("%1 · BM %2 · SR %3")
                                  .arg(
                                      ShortModeTag(analysis.activeVic.characterMode),
                                      FormatHex4(analysis.activeVic.bitmapAddress),
                                      FormatHex4(analysis.activeVic.screenRamAddress));
    } else {
        live_scene.title = analysis.activeVic.isSeuck
            ? QStringLiteral("Live SEUCK Screen")
            : QStringLiteral("Live VIC-II Screen");
        live_scene.subtitle = QStringLiteral("%1 · CS %2 · SR %3")
                                  .arg(
                                      ShortModeTag(analysis.activeVic.characterMode),
                                      FormatHex4(analysis.activeVic.charsetAddress),
                                      FormatHex4(analysis.activeVic.screenRamAddress));
    }
    return live_scene;
}

// Selects the highest-priority tileset matching the active VIC-II charset for
// an upgraded live-screen scene, or returns nullptr when none qualifies.
// Live-screen-matched tilesets always outrank dormant charset probes so a
// dormant Formulaic candidate never hijacks a live Arbitrary map/tileset.
[[nodiscard]] const vchar64::vice::TilesetDiscovery* FindBestLiveTileset(
    const vchar64::vice::ViceAnalysisResult& analysis) noexcept
{
    for (const vchar64::vice::TilesetDiscovery& tileset : analysis.tilesets) {
        if (tileset.charsetAddress == analysis.activeVic.charsetAddress
            && tileset.sourceKind == vchar64::vice::TilesetSourceKind::kSeuckBlocks) {
            return &tileset;
        }
    }
    for (const vchar64::vice::TilesetDiscovery& tileset : analysis.tilesets) {
        if (tileset.charsetAddress == analysis.activeVic.charsetAddress
            && tileset.matchedLiveScreen
            && tileset.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
            return &tileset;
        }
    }
    const bool has_live_reverse_map = std::any_of(
        analysis.mapDiscoveries.begin(),
        analysis.mapDiscoveries.end(),
        [](const vchar64::vice::MapDiscovery& map_discovery) {
            return map_discovery.matchedLiveScreen;
        });
    if (has_live_reverse_map) {
        for (const vchar64::vice::TilesetDiscovery& tileset : analysis.tilesets) {
            if (tileset.charsetAddress == analysis.activeVic.charsetAddress
                && tileset.matchedLiveScreen
                && tileset.sourceKind == vchar64::vice::TilesetSourceKind::kRamTileTable) {
                return &tileset;
            }
        }
    }
    for (const vchar64::vice::TilesetDiscovery& tileset : analysis.tilesets) {
        if (tileset.charsetAddress == analysis.activeVic.charsetAddress
            && tileset.matchedLiveScreen
            && tileset.sourceKind == vchar64::vice::TilesetSourceKind::kLiveScreenBlocks) {
            return &tileset;
        }
    }
    for (const vchar64::vice::TilesetDiscovery& tileset : analysis.tilesets) {
        if (tileset.charsetAddress == analysis.activeVic.charsetAddress
            && tileset.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
            return &tileset;
        }
    }
    if (!has_live_reverse_map) {
        return nullptr;
    }
    for (const vchar64::vice::TilesetDiscovery& tileset : analysis.tilesets) {
        if (tileset.charsetAddress == analysis.activeVic.charsetAddress
            && tileset.sourceKind == vchar64::vice::TilesetSourceKind::kRamTileTable) {
            return &tileset;
        }
    }
    return nullptr;
}

// Builds an upgraded live-screen tileset scene (SEUCK 5x5 blocks, native
// Formulaic layout, live-screen arbitrary blocks, or RAM tile table paired with
// a live-screen map) when the active VIC-II charset on RAM Bank 0 has a
// matching tileset. Records the emitted tileset pointer in `*emitted_tileset`
// when a scene is produced.
[[nodiscard]] std::optional<vchar64::vice::ViceSceneDiscovery> BuildUpgradedLiveScene(
    const vchar64::vice::ViceSnapshot& snapshot,
    const vchar64::vice::ViceAnalysisResult& analysis,
    const vchar64::vice::TilesetDiscovery** emitted_tileset)
{
    if (emitted_tileset != nullptr) {
        *emitted_tileset = nullptr;
    }
    if (analysis.ramBank != 0 || analysis.activeVic.isBitmapMode) {
        return std::nullopt;
    }
    const vchar64::vice::TilesetDiscovery* const best_live_tileset = FindBestLiveTileset(analysis);
    if (best_live_tileset == nullptr) {
        return std::nullopt;
    }

    const vchar64::vice::TilesetDiscovery& tileset = *best_live_tileset;
    vchar64::vice::ViceSceneDiscovery upgraded;
    upgraded.isLiveVic = false;
    upgraded.hasTileset = true;
    upgraded.confidence = std::clamp(tileset.score, 0.5, 0.99);
    upgraded.recipe.config = vchar64::vice::ViceRipSession::makeDefaultConfig(snapshot);
    upgraded.recipe.config.ramBank = analysis.ramBank;
    vchar64::vice::ApplyTilesetDiscoveryToConfig(tileset, upgraded.recipe.config);

    if (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kSeuckBlocks) {
        AttachMatchedLiveScreenMap(analysis.mapDiscoveries, tileset, upgraded);
        upgraded.title = QStringLiteral("SEUCK Level (5x5 Blocks)");
        upgraded.subtitle = upgraded.hasCustomMap
            ? QStringLiteral("CS %1 · TL %2 (128x 5x5) · Map %3x%4")
                  .arg(FormatHex4(tileset.charsetAddress), FormatHex4(tileset.address))
                  .arg(upgraded.recipe.config.mapSize.width())
                  .arg(upgraded.recipe.config.mapSize.height())
            : QStringLiteral("CS %1 · TL %2 (128x 5x5)")
                  .arg(FormatHex4(tileset.charsetAddress), FormatHex4(tileset.address));
        if (emitted_tileset != nullptr) {
            *emitted_tileset = best_live_tileset;
        }
        return upgraded;
    }
    if (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
        AttachMatchedLiveScreenMap(analysis.mapDiscoveries, tileset, upgraded);
        if (!upgraded.hasCustomMap && !tileset.extractedMapCells.empty()) {
            if (tileset.screenOffsetY > 0) {
                upgraded.recipe.config.customMapCellsOverride = tileset.extractedMapCells;
                upgraded.recipe.config.customMapColorsOverride = tileset.extractedMapColors;
            }
            upgraded.recipe.config.mapSize = tileset.extractedMapSize;
            upgraded.recipe.config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
        } else if (!upgraded.hasCustomMap) {
            upgraded.recipe.config.mapSize = QSize(
                std::max(1, 40 / std::max(1, tileset.tileSize.width())),
                std::max(1, 25 / std::max(1, tileset.tileSize.height())));
        }
        const QString pattern_tag = (tileset.formulaicLayoutMode == State::TILE_LAYOUT_FORMULA_SHEET)
            ? QStringLiteral("%1-col Sheet").arg(tileset.tileInterleaved)
            : ((tileset.tileInterleaved <= 1)
                      ? QStringLiteral("Linear")
                      : QStringLiteral("Interleaved +%1").arg(tileset.tileInterleaved));
        upgraded.title = upgraded.hasCustomMap
            ? QStringLiteral("Live Level + %1x%2 Formulaic").arg(tileset.tileSize.width()).arg(tileset.tileSize.height())
            : QStringLiteral("Live Screen + %1x%2 Formulaic").arg(tileset.tileSize.width()).arg(tileset.tileSize.height());
        upgraded.subtitle = QStringLiteral("CS %1 · %2 · %3x%4")
                                .arg(FormatHex4(tileset.charsetAddress), pattern_tag)
                                .arg(upgraded.recipe.config.mapSize.width())
                                .arg(upgraded.recipe.config.mapSize.height());
        if (emitted_tileset != nullptr) {
            *emitted_tileset = best_live_tileset;
        }
        return upgraded;
    }
    if (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kLiveScreenBlocks) {
        upgraded.recipe.config.customTileTableOverride = tileset.extractedTileTable;
        upgraded.recipe.config.customMapCellsOverride = tileset.extractedMapCells;
        upgraded.recipe.config.customMapColorsOverride = tileset.extractedMapColors;
        upgraded.recipe.config.mapSize = tileset.extractedMapSize;
        upgraded.recipe.config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
        upgraded.title = QStringLiteral("Live Screen + %1x%2 Tileset")
                             .arg(tileset.tileSize.width())
                             .arg(tileset.tileSize.height());
        upgraded.subtitle = QStringLiteral("CS %1 · %2 unique tiles · %3x%4")
                                .arg(FormatHex4(tileset.charsetAddress))
                                .arg(tileset.tileCount)
                                .arg(tileset.extractedMapSize.width())
                                .arg(tileset.extractedMapSize.height());
        if (emitted_tileset != nullptr) {
            *emitted_tileset = best_live_tileset;
        }
        return upgraded;
    }
    if (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kRamTileTable) {
        AttachMatchedLiveScreenMap(analysis.mapDiscoveries, tileset, upgraded);
        upgraded.title = upgraded.hasCustomMap
            ? QStringLiteral("Live Level + %1x%2 Tiles").arg(tileset.tileSize.width()).arg(tileset.tileSize.height())
            : QStringLiteral("Live Screen + %1x%2 Table").arg(tileset.tileSize.width()).arg(tileset.tileSize.height());
        upgraded.subtitle = QStringLiteral("CS %1 · TL %2 (%3x %4x%5)")
                                .arg(FormatHex4(tileset.charsetAddress), FormatHex4(tileset.address))
                                .arg(tileset.tileCount)
                                .arg(tileset.tileSize.width())
                                .arg(tileset.tileSize.height());
        if (emitted_tileset != nullptr) {
            *emitted_tileset = best_live_tileset;
        }
        return upgraded;
    }
    return std::nullopt;
}

// Formats the dot-separated subtitle shared by dormant tileset and formulaic
// Scene Bundles.
[[nodiscard]] QString BuildDormantSceneSubtitle(
    uint16_t charset_address,
    uint8_t character_mode,
    const QString& tileset_summary,
    const QSize* effective_map_size)
{
    QStringList subtitle_parts;
    subtitle_parts.append(QStringLiteral("CS %1 %2")
            .arg(FormatHex4(charset_address), ShortModeTag(character_mode)));
    subtitle_parts.append(tileset_summary);
    if (effective_map_size != nullptr) {
        subtitle_parts.append(QStringLiteral("Map %1x%2")
                .arg(effective_map_size->width())
                .arg(effective_map_size->height()));
    }
    return subtitle_parts.join(QStringLiteral(" · "));
}

// Appends dormant / hidden level scenes for discovered RAM tilesets or
// Formulaic charsets not already emitted by BuildUpgradedLiveScene().
void AppendDormantTilesetScenes(
    const vchar64::vice::ViceSnapshot& snapshot,
    const vchar64::vice::ViceAnalysisResult& analysis,
    const vchar64::vice::TilesetDiscovery* emitted_live_tileset,
    std::vector<vchar64::vice::ViceSceneDiscovery>& scenes)
{
    for (const vchar64::vice::TilesetDiscovery& tileset : analysis.tilesets) {
        if (scenes.size() >= kMaxSceneBundles) {
            break;
        }
        if (tileset.sourceKind != vchar64::vice::TilesetSourceKind::kRamTileTable
            && tileset.sourceKind != vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
            continue;
        }
        if (emitted_live_tileset != nullptr && &tileset == emitted_live_tileset) {
            continue;
        }

        const vchar64::vice::CharsetDiscovery* matched_charset = nullptr;
        for (const vchar64::vice::CharsetDiscovery& charset : analysis.charsets) {
            if (charset.address == tileset.charsetAddress) {
                matched_charset = &charset;
                break;
            }
        }
        if (matched_charset == nullptr) {
            continue;
        }

        const int max_allowed_tile = (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset)
            ? std::max(0, tileset.tileCount - 1)
            : (tileset.tileCount + 16);
        const int tileset_start = static_cast<int>(tileset.address);
        const int tileset_bytes = std::max(1, tileset.tileCount)
            * std::max(1, tileset.tileSize.width())
            * std::max(1, tileset.tileSize.height());
        const int tileset_end = tileset_start + tileset_bytes;
        const vchar64::vice::MapDiscovery* matched_map = nullptr;
        for (const vchar64::vice::MapDiscovery& map_discovery : analysis.mapDiscoveries) {
            if (map_discovery.matchedLiveScreen) {
                continue;
            }
            if (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kRamTileTable) {
                const int map_start = static_cast<int>(map_discovery.address);
                const int map_end = map_start + std::max(1, map_discovery.byteLength);
                if (map_start < tileset_end && map_end > tileset_start) {
                    continue;
                }
            }
            if (map_discovery.maxTileIndexUsed <= max_allowed_tile && map_discovery.byteLength >= 256) {
                matched_map = &map_discovery;
                break;
            }
        }
        if (matched_map == nullptr && tileset.score < 0.50) {
            continue;
        }

        vchar64::vice::ViceSceneDiscovery dormant;
        dormant.isLiveVic = false;
        dormant.hasTileset = true;
        dormant.hasCustomMap = (matched_map != nullptr);
        dormant.confidence = std::clamp(tileset.score, 0.35, 0.99);

        dormant.recipe.config = vchar64::vice::ViceRipSession::makeDefaultConfig(snapshot);
        dormant.recipe.config.ramBank = analysis.ramBank;
        dormant.recipe.config.pictureRipMode = false;
        dormant.recipe.config.characterMode = matched_charset->suggestedCharacterMode;
        dormant.recipe.config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);
        vchar64::vice::ApplyTilesetDiscoveryToConfig(tileset, dormant.recipe.config);

        // Attach best 6502 palette cluster (preferring one with >= 3 BG colors).
        for (const vchar64::vice::VicRegisterCluster& cluster : analysis.vicClusters) {
            if (cluster.hasBgPalette()) {
                std::array<uint8_t, 4> bg_colors = analysis.activeVic.vicBgColors;
                if (cluster.d021.has_value()) {
                    bg_colors[0] = *cluster.d021;
                }
                if (cluster.d022.has_value()) {
                    bg_colors[1] = *cluster.d022;
                }
                if (cluster.d023.has_value()) {
                    bg_colors[2] = *cluster.d023;
                }
                if (cluster.d024.has_value()) {
                    bg_colors[3] = *cluster.d024;
                }
                dormant.recipe.paletteOverrides.vicBgColors = bg_colors;
                if (const std::optional<uint8_t> cluster_mode = cluster.resolvedCharacterMode()) {
                    const State::CharacterMode mode = static_cast<State::CharacterMode>(*cluster_mode);
                    const bool downgrade_multicolor = matched_charset->multicolorHint
                        && (mode == State::CHARACTER_MODE_HIRES);
                    if (!State::isBitmapMode(mode) && !downgrade_multicolor) {
                        dormant.recipe.config.characterMode = *cluster_mode;
                    }
                }
                break;
            }
        }

        if (matched_map != nullptr) {
            dormant.recipe.config.mapRamAddress = static_cast<int32_t>(matched_map->address);
            dormant.recipe.config.mapSize = QSize(matched_map->width, matched_map->height);
            dormant.recipe.config.mapLayout = matched_map->suggestedLayout;
            dormant.recipe.config.map16BitLE = matched_map->is16BitLE;
            dormant.recipe.config.mapCropRect = matched_map->suggestedUniqueCrop;
        } else {
            const int tile_width = std::max(1, dormant.recipe.config.tileSize.width());
            const int tile_height = std::max(1, dormant.recipe.config.tileSize.height());
            dormant.recipe.config.mapSize = QSize(
                std::max(1, 40 / tile_width),
                std::max(1, 25 / tile_height));
        }

        const QSize effective_map_size = (matched_map != nullptr && matched_map->suggestedUniqueCrop.has_value())
            ? matched_map->suggestedUniqueCrop->size()
            : ((matched_map != nullptr) ? QSize(matched_map->width, matched_map->height) : dormant.recipe.config.mapSize);
        const QSize* const map_size_for_subtitle = (matched_map != nullptr) ? &effective_map_size : nullptr;

        if (tileset.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
            const QString pattern_tag = (tileset.formulaicLayoutMode == State::TILE_LAYOUT_FORMULA_SHEET)
                ? QStringLiteral("%1-col Sheet").arg(tileset.tileInterleaved)
                : ((tileset.tileInterleaved <= 1)
                          ? QStringLiteral("Linear")
                          : QStringLiteral("+%1").arg(tileset.tileInterleaved));
            dormant.title = dormant.hasCustomMap
                ? QStringLiteral("Detected Formulaic Level @ %1").arg(FormatHex4(matched_map->address))
                : QStringLiteral("Detected Formulaic %1x%2 @ %3")
                      .arg(tileset.tileSize.width())
                      .arg(tileset.tileSize.height())
                      .arg(FormatHex4(tileset.charsetAddress));
            const QString tileset_summary = QStringLiteral("%1x%2 %3")
                                                .arg(tileset.tileSize.width())
                                                .arg(tileset.tileSize.height())
                                                .arg(pattern_tag);
            dormant.subtitle = BuildDormantSceneSubtitle(
                matched_charset->address,
                dormant.recipe.config.characterMode,
                tileset_summary,
                map_size_for_subtitle);
        } else {
            dormant.title = dormant.hasCustomMap
                ? QStringLiteral("Detected Level @ %1").arg(FormatHex4(matched_map->address))
                : QStringLiteral("Detected Tileset @ %1").arg(FormatHex4(tileset.address));
            const QString tileset_summary = QStringLiteral("%1x %2x%3 @ %4")
                                                .arg(tileset.tileCount)
                                                .arg(tileset.tileSize.width())
                                                .arg(tileset.tileSize.height())
                                                .arg(FormatHex4(tileset.address));
            dormant.subtitle = BuildDormantSceneSubtitle(
                matched_charset->address,
                dormant.recipe.config.characterMode,
                tileset_summary,
                map_size_for_subtitle);
        }
        scenes.push_back(std::move(dormant));
    }
}

// Appends dormant 8 KiB bitmap scenes until `kMaxSceneBundles` is reached.
void AppendDormantBitmapScenes(
    const vchar64::vice::ViceSnapshot& snapshot,
    const vchar64::vice::ViceAnalysisResult& analysis,
    std::vector<vchar64::vice::ViceSceneDiscovery>& scenes)
{
    for (const vchar64::vice::BitmapDiscovery& bitmap : analysis.bitmaps) {
        if (bitmap.isActiveVic || scenes.size() >= kMaxSceneBundles) {
            continue;
        }
        vchar64::vice::ViceSceneDiscovery bitmap_scene;
        bitmap_scene.isBitmap = true;
        bitmap_scene.confidence = std::clamp(bitmap.score * 0.5, 0.3, 0.95);
        bitmap_scene.recipe.config = vchar64::vice::ViceRipSession::makeDefaultConfig(snapshot);
        bitmap_scene.recipe.config.ramBank = analysis.ramBank;
        bitmap_scene.recipe.config.pictureRipMode = true;
        bitmap_scene.recipe.config.charsetOrBitmapAddress = bitmap.address;
        bitmap_scene.recipe.config.screenRamAddress = bitmap.screenRamAddress;
        bitmap_scene.recipe.config.characterMode = static_cast<uint8_t>(
            bitmap.suggestedMulticolor ? State::CHARACTER_MODE_BITMAP_MULTICOLOR : State::CHARACTER_MODE_BITMAP_HIRES);
        bitmap_scene.title = QStringLiteral("Detected Bitmap @ %1").arg(FormatHex4(bitmap.address));
        bitmap_scene.subtitle = QStringLiteral("%1 · SR %2")
                                    .arg(ShortModeTag(bitmap_scene.recipe.config.characterMode), FormatHex4(bitmap.screenRamAddress));
        scenes.push_back(std::move(bitmap_scene));
    }
}

// Synthesizes 1-click Scene Bundles pairing coherent Charset + Palette/Mode +
// Tileset + Map (or Bitmap) discoveries. Scene #0 is always the pinned Live
// VIC-II Screen.
[[nodiscard]] std::vector<vchar64::vice::ViceSceneDiscovery> SynthesizeSceneBundles(
    const vchar64::vice::ViceSnapshot& snapshot,
    const vchar64::vice::ViceAnalysisResult& analysis)
{
    std::vector<vchar64::vice::ViceSceneDiscovery> scenes;
    scenes.push_back(BuildLiveVicScene(snapshot, analysis));
    const vchar64::vice::TilesetDiscovery* emitted_live_tileset = nullptr;
    if (std::optional<vchar64::vice::ViceSceneDiscovery> upgraded
        = BuildUpgradedLiveScene(snapshot, analysis, &emitted_live_tileset)) {
        scenes.push_back(std::move(*upgraded));
    }
    AppendDormantTilesetScenes(snapshot, analysis, emitted_live_tileset, scenes);
    AppendDormantBitmapScenes(snapshot, analysis, scenes);
    return scenes;
}

// Runs Pass-A multi-threshold compact map discovery (`<= 31, 63, 79, 127`)
// across `ram_64k`, deduplicating and ranking up to `kPassAMaxMapCandidates`.
// Returns false if canceled.
[[nodiscard]] bool CollectPassAMapDiscoveries(
    const uint8_t* ram_64k,
    const std::vector<std::pair<int, int>>& pass_a_excludes,
    const std::atomic<bool>* cancel_flag,
    std::vector<vchar64::vice::MapDiscovery>& merged_maps)
{
    for (const int ceiling : kPassAMapCeilings) {
        if (IsCanceled(cancel_flag)) {
            return false;
        }
        const std::vector<vchar64::ViceMapCandidate> raw_candidates = vchar64::ScanViceMapCandidates(
            ram_64k,
            ceiling,
            pass_a_excludes,
            kPassAMaxMapCandidates,
            cancel_flag);
        if (IsCanceled(cancel_flag)) {
            return false;
        }

        for (const vchar64::ViceMapCandidate& candidate : raw_candidates) {
            const vchar64::vice::MapDiscovery annotated = AnnotateMapDiscovery(
                ram_64k,
                candidate,
                ceiling,
                vchar64::vice::ViceMapLayout::kRowMajor);

            bool found_duplicate = false;
            for (vchar64::vice::MapDiscovery& existing : merged_maps) {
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
        [](const vchar64::vice::MapDiscovery& left, const vchar64::vice::MapDiscovery& right) {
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
    return true;
}

// Probes structural SEUCK 5x5 blocks (`$1A00`) and background map (`$0900`),
// appending the tileset and pinning the verified map onto `merged_maps`.
// Returns true when valid SEUCK blocks were detected.
[[nodiscard]] bool AnalyzeSeuckAssets(
    const uint8_t* ram_64k,
    uint16_t charset_address,
    std::vector<vchar64::vice::TilesetDiscovery>& all_tilesets,
    std::vector<vchar64::vice::MapDiscovery>& merged_maps)
{
    std::optional<vchar64::vice::TilesetDiscovery> seuck_tileset = ProbeSeuckTileset(
        ram_64k,
        charset_address);
    if (!seuck_tileset.has_value()) {
        return false;
    }
    all_tilesets.push_back(std::move(*seuck_tileset));

    // Verify SEUCK background map at $0900..$19FF (8x544 Flip-Y, tile IDs 0..127).
    bool valid_seuck_map = true;
    bool any_non_zero_map = false;
    int max_seuck_tile_id = 0;
    for (int cell_index = 0; cell_index < kSeuckMapBytes; ++cell_index) {
        const uint8_t tile_id = ram_64k[kSeuckMapAddress + cell_index];
        if (tile_id >= static_cast<uint8_t>(kSeuckBlockCount)) {
            valid_seuck_map = false;
            break;
        }
        if (tile_id != 0U) {
            any_non_zero_map = true;
            max_seuck_tile_id = std::max(max_seuck_tile_id, static_cast<int>(tile_id));
        }
    }
    if (valid_seuck_map && any_non_zero_map) {
        vchar64::vice::MapDiscovery seuck_map;
        seuck_map.address = kSeuckMapAddress;
        seuck_map.width = kSeuckMapWidth;
        seuck_map.height = kSeuckMapHeight;
        seuck_map.byteLength = kSeuckMapBytes;
        seuck_map.maxTileIndexUsed = max_seuck_tile_id;
        seuck_map.suggestedLayout = vchar64::vice::ViceMapLayout::kRowMajorFlipY;
        seuck_map.layoutInferred = true;
        seuck_map.matchedLiveScreen = true;
        seuck_map.score = 24.0;
        std::erase_if(merged_maps, [](const vchar64::vice::MapDiscovery& existing) {
            return existing.address >= kSeuckMapAddress
                && existing.address < (kSeuckMapAddress + kSeuckMapBytes);
        });
        merged_maps.insert(merged_maps.begin(), std::move(seuck_map));
    }
    return true;
}

// Runs live-screen tileset and reverse-lookup map detection on Bank 0 Text/ECM
// snapshots, pinning verified reverse-lookup maps above overlapping statistical
// candidates. Returns false if canceled.
[[nodiscard]] bool AnalyzeLiveScreenAssets(
    const uint8_t* ram_64k,
    const uint8_t* color_ram_1024,
    const vchar64::vice::ActiveVicSummary& active_vic,
    const std::vector<std::pair<int, int>>& pass_a_excludes,
    const std::atomic<bool>* cancel_flag,
    std::vector<vchar64::vice::TilesetDiscovery>& all_tilesets,
    std::vector<vchar64::vice::MapDiscovery>& merged_maps)
{
    vchar64::vice::LiveScreenTilesetOutput live_tiles = vchar64::vice::DetectLiveScreenTilesets(
        ram_64k,
        color_ram_1024,
        active_vic.screenRamAddress,
        active_vic.charsetAddress,
        pass_a_excludes,
        cancel_flag,
        active_vic.characterMode);
    if (live_tiles.canceled) {
        return false;
    }
    for (vchar64::vice::TilesetDiscovery& tileset : live_tiles.tilesets) {
        tileset.matchedLiveScreen = true;
        all_tilesets.push_back(std::move(tileset));
    }
    if (!live_tiles.reverseLookupMaps.empty()) {
        for (vchar64::vice::MapDiscovery& reverse_map : live_tiles.reverseLookupMaps) {
            AnnotateDuplicateHalf(ram_64k, reverse_map);
        }
        // Drop statistical candidates that duplicate or strongly overlap
        // (>= 50% byte span) a verified live-screen map before pinning.
        std::erase_if(merged_maps, [&live_tiles](const vchar64::vice::MapDiscovery& existing) {
            for (const vchar64::vice::MapDiscovery& pinned : live_tiles.reverseLookupMaps) {
                if (existing.address == pinned.address && existing.width == pinned.width) {
                    return true;
                }
                if (MapsSignificantlyOverlap(
                        existing.address,
                        existing.byteLength,
                        pinned.address,
                        pinned.byteLength)) {
                    return true;
                }
            }
            return false;
        });
        merged_maps.insert(
            merged_maps.begin(),
            std::make_move_iterator(live_tiles.reverseLookupMaps.begin()),
            std::make_move_iterator(live_tiles.reverseLookupMaps.end()));
    }
    return true;
}

// Refines un-inferred map orientations in `merged_maps` whose tile ceiling does
// not exceed `max_allowed_tile_index` using visual pixel-seam continuity against
// `tileset`.
void RefineMapLayoutsForTileset(
    const uint8_t* ram_64k,
    const vchar64::vice::TilesetDiscovery& tileset,
    const vchar64::vice::CharsetSeamLuts& seam_luts,
    int max_allowed_tile_index,
    std::vector<vchar64::vice::MapDiscovery>& merged_maps) noexcept
{
    for (vchar64::vice::MapDiscovery& map_discovery : merged_maps) {
        if (!map_discovery.layoutInferred && map_discovery.maxTileIndexUsed <= max_allowed_tile_index) {
            const vchar64::vice::InferredMapLayout inferred = vchar64::vice::InferMapLayoutByVisualSeams(
                ram_64k,
                map_discovery,
                tileset,
                seam_luts);
            if (inferred.confident) {
                map_discovery.suggestedLayout = inferred.layout;
                map_discovery.layoutInferred = true;
                AnnotateDuplicateHalf(ram_64k, map_discovery);
            }
        }
    }
}

// Scans top discovered charsets for dormant RAM tile tables and Formulaic
// layouts, refining paired map orientations along the way. Returns false if
// canceled.
[[nodiscard]] bool ProbeDormantCharsetTables(
    const uint8_t* ram_64k,
    const std::vector<vchar64::vice::CharsetDiscovery>& charsets,
    const std::vector<std::pair<int, int>>& dormant_excludes,
    const std::atomic<bool>* cancel_flag,
    std::vector<vchar64::vice::TilesetDiscovery>& all_tilesets,
    std::vector<vchar64::vice::MapDiscovery>& merged_maps)
{
    const size_t charsets_to_probe = std::min<size_t>(charsets.size(), kMaxPassACharsetsToProbe);
    for (size_t charset_index = 0U; charset_index < charsets_to_probe; ++charset_index) {
        if (IsCanceled(cancel_flag)) {
            return false;
        }
        const vchar64::vice::CharsetDiscovery& charset = charsets[charset_index];
        const bool is_multicolor = (charset.suggestedCharacterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
        const std::unique_ptr<vchar64::vice::CharsetSeamLuts> seam_luts = vchar64::vice::BuildCharsetSeamLuts(
            ram_64k + charset.address,
            is_multicolor);
        const std::vector<vchar64::vice::TilesetDiscovery> dormant_tables = vchar64::vice::DetectDormantTileTables(
            ram_64k,
            charset.address,
            *seam_luts,
            merged_maps,
            dormant_excludes,
            cancel_flag,
            kMaxDormantTablesPerCharset);
        if (IsCanceled(cancel_flag)) {
            return false;
        }
        for (const vchar64::vice::TilesetDiscovery& tileset : dormant_tables) {
            RefineMapLayoutsForTileset(
                ram_64k,
                tileset,
                *seam_luts,
                tileset.tileCount + 16,
                merged_maps);
            all_tilesets.push_back(tileset);
        }

        // Probe dormant Formulaic charset layouts (Linear, Interleaved, 2D Sheet)
        // when this charset does not already have a stronger live/SEUCK discovery.
        const bool has_live_for_charset = std::any_of(
            all_tilesets.begin(),
            all_tilesets.end(),
            [&charset](const vchar64::vice::TilesetDiscovery& existing) {
                return existing.charsetAddress == charset.address
                    && (existing.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset
                        || existing.sourceKind == vchar64::vice::TilesetSourceKind::kSeuckBlocks);
            });
        if (!has_live_for_charset) {
            const std::vector<vchar64::vice::TilesetDiscovery> formulaic_candidates = vchar64::vice::DetectFormulaicCharsets(
                ram_64k,
                charset.address,
                charset.suggestedCharacterMode,
                *seam_luts,
                merged_maps,
                cancel_flag,
                kMaxFormulaicCandidatesPerCharset);
            if (IsCanceled(cancel_flag)) {
                return false;
            }
            for (const vchar64::vice::TilesetDiscovery& tileset : formulaic_candidates) {
                RefineMapLayoutsForTileset(
                    ram_64k,
                    tileset,
                    *seam_luts,
                    tileset.tileCount - 1,
                    merged_maps);
                all_tilesets.push_back(tileset);
            }
        }
    }
    return true;
}

// Sorts Pass-A tilesets by descending score, keeps only the highest-scoring
// charset pairing per RAM tile table or Formulaic geometry, and caps the list
// at `kMaxPassATilesets`.
void DeduplicateAndSortPassATilesets(std::vector<vchar64::vice::TilesetDiscovery>& all_tilesets)
{
    std::sort(
        all_tilesets.begin(),
        all_tilesets.end(),
        [](const vchar64::vice::TilesetDiscovery& left, const vchar64::vice::TilesetDiscovery& right) {
            if (left.score != right.score) {
                return left.score > right.score;
            }
            return left.address < right.address;
        });

    std::vector<vchar64::vice::TilesetDiscovery> deduped_tilesets;
    deduped_tilesets.reserve(all_tilesets.size());
    for (vchar64::vice::TilesetDiscovery& candidate : all_tilesets) {
        bool duplicate = false;
        if (candidate.sourceKind == vchar64::vice::TilesetSourceKind::kRamTileTable) {
            for (const vchar64::vice::TilesetDiscovery& kept : deduped_tilesets) {
                if (kept.sourceKind == vchar64::vice::TilesetSourceKind::kRamTileTable
                    && kept.address == candidate.address
                    && kept.tileSize == candidate.tileSize) {
                    duplicate = true;
                    break;
                }
            }
        } else if (candidate.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
            for (const vchar64::vice::TilesetDiscovery& kept : deduped_tilesets) {
                if (kept.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset
                    && kept.charsetAddress == candidate.charsetAddress
                    && kept.tileSize == candidate.tileSize
                    && kept.formulaicLayoutMode == candidate.formulaicLayoutMode
                    && kept.tileInterleaved == candidate.tileInterleaved) {
                    duplicate = true;
                    break;
                }
            }
        }
        if (!duplicate) {
            deduped_tilesets.push_back(std::move(candidate));
        }
    }
    all_tilesets = std::move(deduped_tilesets);
    if (all_tilesets.size() > kMaxPassATilesets) {
        all_tilesets.resize(kMaxPassATilesets);
    }
}

} // namespace

namespace vchar64::vice {

int VicRegisterCluster::registerCount() const noexcept
{
    int count = 0;
    if (d011.has_value()) {
        ++count;
    }
    if (d016.has_value()) {
        ++count;
    }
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

std::optional<uint8_t> VicRegisterCluster::resolvedCharacterMode() const noexcept
{
    if (!d011.has_value() && !d016.has_value()) {
        return std::nullopt;
    }
    const bool is_ecm = d011.has_value() && (((*d011 >> 6U) & 0x01U) != 0U);
    const bool is_bmm = d011.has_value() && (((*d011 >> 5U) & 0x01U) != 0U);
    const bool is_mcm = d016.has_value() && (((*d016 >> 4U) & 0x01U) != 0U);

    if (is_ecm) {
        return static_cast<uint8_t>(State::CHARACTER_MODE_EXTENDED_COLOR);
    }
    if (is_bmm) {
        return static_cast<uint8_t>(
            is_mcm ? State::CHARACTER_MODE_BITMAP_MULTICOLOR : State::CHARACTER_MODE_BITMAP_HIRES);
    }
    if (!d016.has_value()) {
        return std::nullopt;
    }
    return static_cast<uint8_t>(
        is_mcm ? State::CHARACTER_MODE_MULTICOLOR : State::CHARACTER_MODE_HIRES);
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

void ApplyTilesetDiscoveryToConfig(
    const TilesetDiscovery& discovery,
    ViceRipConfig& config) noexcept
{
    config.charsetOrBitmapAddress = discovery.charsetAddress;
    config.tileSize = discovery.tileSize;
    config.tileCount = discovery.tileCount;
    config.tileLayout = discovery.layout;

    if (discovery.sourceKind == TilesetSourceKind::kFormulaicCharset) {
        config.tilesetMode = ViceTilesetMode::kFormulaic;
        config.formulaicLayoutMode = discovery.formulaicLayoutMode;
        config.tileInterleaved = discovery.tileInterleaved;
        return;
    }

    config.tilesetMode = ViceTilesetMode::kTileTable;
    config.tileTableAddress = discovery.address;
    if (discovery.tileColorRamAddress >= 0) {
        config.tileOrCharColorRamAddress = discovery.tileColorRamAddress;
        config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
    }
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

    // Step 2: 8 KiB bitmap detector (active VIC-II + stride-320 dormant scan).
    BitmapDetectionOutput bitmap_detection = DetectBitmaps(
        ram_64k,
        result.ramBank,
        result.activeVic,
        result.vicClusters,
        cancel_flag);
    if (bitmap_detection.canceled) {
        result.wasCanceled = true;
        return result;
    }
    result.bitmaps = std::move(bitmap_detection.discoveries);

    // Step 3: Half/Full 1bpp+2bpp charset detector with sprite & bitmap rejection.
    CharsetDetectionOutput charset_detection = DetectCharsets(
        ram_64k,
        result.ramBank,
        result.activeVic,
        scan_6502.referenced_charset_slots,
        bitmap_detection.detected_bitmap_slots,
        cancel_flag);
    if (charset_detection.canceled) {
        result.wasCanceled = true;
        return result;
    }
    result.charsets = std::move(charset_detection.discoveries);

    // Step 4: Pass-A multi-threshold compact map discovery (`<= 31, 63, 79, 127`),
    // excluding discovered charsets, sprites, and bitmaps.
    std::vector<std::pair<int, int>> pass_a_excludes;
    for (const CharsetDiscovery& charset_discovery : result.charsets) {
        pass_a_excludes.emplace_back(static_cast<int>(charset_discovery.address), kCharsetSlotBytes);
    }
    for (int slot = 0; slot < kCharsetSlotCount; ++slot) {
        if (charset_detection.sprite_slots[static_cast<size_t>(slot)]) {
            pass_a_excludes.emplace_back(slot * kCharsetSlotBytes, kCharsetSlotBytes);
        }
    }
    for (const BitmapDiscovery& bitmap_discovery : result.bitmaps) {
        pass_a_excludes.emplace_back(static_cast<int>(bitmap_discovery.address), kBitmapSlotBytes);
    }

    std::vector<MapDiscovery> merged_maps;
    if (!CollectPassAMapDiscoveries(ram_64k, pass_a_excludes, cancel_flag, merged_maps)) {
        result.wasCanceled = true;
        return result;
    }

    // Step 5a: Structural SEUCK 5x5 Block Table ($1A00) + Background Map ($0900)
    // and Live-Screen Tileset & Reverse-Lookup Map Detection (Bank 0, Text/ECM).
    std::vector<TilesetDiscovery> all_tilesets;
    const bool has_seuck_blocks = (result.ramBank == 0)
        && result.activeVic.isSeuck
        && AnalyzeSeuckAssets(ram_64k, result.activeVic.charsetAddress, all_tilesets, merged_maps);

    if (result.ramBank == 0 && !result.activeVic.isBitmapMode && !has_seuck_blocks) {
        if (!AnalyzeLiveScreenAssets(
                ram_64k,
                snapshot.colorRam().data(),
                result.activeVic,
                pass_a_excludes,
                cancel_flag,
                all_tilesets,
                merged_maps)) {
            result.wasCanceled = true;
            return result;
        }
    }

    // Step 5b: Dormant RAM Tile Table & Formulaic Charset Scanner against top
    // discovered charsets (skipping code pages, charsets, bitmaps, SEUCK tables,
    // and active screen).
    std::vector<std::pair<int, int>> dormant_excludes = pass_a_excludes;
    const std::vector<std::pair<int, int>> code_ranges = CollectBaselineCodeRanges(ram_64k);
    dormant_excludes.insert(dormant_excludes.end(), code_ranges.begin(), code_ranges.end());
    if (result.ramBank == 0) {
        dormant_excludes.emplace_back(static_cast<int>(result.activeVic.screenRamAddress), 1024);
    }
    if (has_seuck_blocks) {
        dormant_excludes.emplace_back(static_cast<int>(kSeuckBlocksAddress), kSeuckBlockBytes);
        dormant_excludes.emplace_back(static_cast<int>(kSeuckMapAddress), kSeuckMapBytes);
    }

    if (!ProbeDormantCharsetTables(
            ram_64k,
            result.charsets,
            dormant_excludes,
            cancel_flag,
            all_tilesets,
            merged_maps)) {
        result.wasCanceled = true;
        return result;
    }

    DeduplicateAndSortPassATilesets(all_tilesets);
    result.tilesets = std::move(all_tilesets);
    result.mapDiscoveries = std::move(merged_maps);

    // Step 6: Cross-layer Scene Bundle synthesis.
    result.scenes = SynthesizeSceneBundles(snapshot, result);

    // Step 7: 256-page classification (`$0000`–`$FFFF`).
    result.pageMap = ClassifyMemoryPages(ram_64k, result.ramBank, result, charset_detection.sprite_slots, code_ranges);
    return result;
}

ViceTilesetScanResult ScanViceTilesetDiscoveries(
    const ViceSnapshot& snapshot,
    int ram_bank,
    uint16_t charset_address,
    uint16_t screen_ram_address,
    bool is_multicolor,
    const std::vector<MapDiscovery>& paired_maps,
    const std::vector<std::pair<int, int>>& exclude_ranges,
    const std::atomic<bool>* cancel_flag,
    int max_candidates,
    bool is_ecm)
{
    ViceTilesetScanResult result;
    const int bank_count = std::max(1, snapshot.ramBankCount());
    result.ramBank = std::clamp(ram_bank, 0, bank_count - 1);
    result.charsetAddress = charset_address;

    if (IsCanceled(cancel_flag)) {
        result.wasCanceled = true;
        return result;
    }

    const uint8_t* const ram_64k = snapshot.ramBankData(result.ramBank);
    if (ram_64k == nullptr) {
        return result;
    }

    const uint8_t character_mode = static_cast<uint8_t>(
        is_ecm
            ? State::CHARACTER_MODE_EXTENDED_COLOR
            : (is_multicolor ? State::CHARACTER_MODE_MULTICOLOR : State::CHARACTER_MODE_HIRES));
    const bool seam_multicolor = !is_ecm && is_multicolor;

    std::vector<std::pair<int, int>> all_excludes = exclude_ranges;
    all_excludes.emplace_back(static_cast<int>(charset_address), kCharsetSlotBytes);

    // Skip reverse map lookup because Pass-B tileset scans discard reverseLookupMaps.
    LiveScreenTilesetOutput live_tiles = DetectLiveScreenTilesets(
        ram_64k,
        snapshot.colorRam().data(),
        screen_ram_address,
        charset_address,
        all_excludes,
        cancel_flag,
        character_mode,
        ReverseMapSearch::kDisabled);
    if (live_tiles.canceled) {
        result.wasCanceled = true;
        return result;
    }

    const std::vector<std::pair<int, int>> code_ranges = CollectBaselineCodeRanges(ram_64k);
    all_excludes.insert(all_excludes.end(), code_ranges.begin(), code_ranges.end());
    all_excludes.emplace_back(static_cast<int>(screen_ram_address), 1024);

    // Read the unmasked 2 KiB charset block (wrapping cleanly at 64 KiB when
    // an unaligned address straddles $FFFF) instead of truncating to 2 KiB slots.
    std::array<uint8_t, kCharsetSlotBytes> wrapped_charset { };
    const uint8_t* charset_ptr = nullptr;
    if (static_cast<uint32_t>(charset_address) + static_cast<uint32_t>(kCharsetSlotBytes) <= 65536U) {
        charset_ptr = ram_64k + charset_address;
    } else {
        for (size_t offset = 0U; offset < static_cast<size_t>(kCharsetSlotBytes); ++offset) {
            wrapped_charset[offset] = ram_64k[(static_cast<size_t>(charset_address) + offset) & 0xFFFFU];
        }
        charset_ptr = wrapped_charset.data();
    }
    const std::unique_ptr<CharsetSeamLuts> seam_luts = BuildCharsetSeamLuts(
        charset_ptr,
        seam_multicolor);
    std::vector<TilesetDiscovery> dormant = DetectDormantTileTables(
        ram_64k,
        charset_address,
        *seam_luts,
        paired_maps,
        all_excludes,
        cancel_flag,
        std::max(1, max_candidates));
    if (IsCanceled(cancel_flag)) {
        result.wasCanceled = true;
        return result;
    }

    std::vector<TilesetDiscovery> formulaic = DetectFormulaicCharsets(
        ram_64k,
        charset_address,
        character_mode,
        *seam_luts,
        paired_maps,
        cancel_flag,
        kMaxFormulaicCandidatesPerCharset);
    if (IsCanceled(cancel_flag)) {
        result.wasCanceled = true;
        return result;
    }

    for (TilesetDiscovery& tileset : live_tiles.tilesets) {
        tileset.matchedLiveScreen = true;
    }
    result.tilesets = std::move(live_tiles.tilesets);
    if (result.ramBank == 0 && snapshot.info().isSeuck && charset_address == kSeuckCharsetAddress) {
        if (std::optional<TilesetDiscovery> seuck_tileset = ProbeSeuckTileset(ram_64k, kSeuckCharsetAddress)) {
            result.tilesets.insert(result.tilesets.begin(), std::move(*seuck_tileset));
        }
    }
    for (TilesetDiscovery& tileset : formulaic) {
        const bool already_present = std::any_of(
            result.tilesets.begin(),
            result.tilesets.end(),
            [&tileset](const TilesetDiscovery& existing) {
                return existing.sourceKind == TilesetSourceKind::kFormulaicCharset
                    && existing.tileSize == tileset.tileSize
                    && existing.formulaicLayoutMode == tileset.formulaicLayoutMode
                    && existing.tileInterleaved == tileset.tileInterleaved;
            });
        if (!already_present) {
            result.tilesets.push_back(std::move(tileset));
        }
    }
    for (TilesetDiscovery& tileset : dormant) {
        const bool already_present = std::any_of(
            result.tilesets.begin(),
            result.tilesets.end(),
            [&tileset](const TilesetDiscovery& existing) {
                return existing.sourceKind == TilesetSourceKind::kRamTileTable
                    && existing.address == tileset.address
                    && existing.tileSize == tileset.tileSize;
            });
        if (!already_present) {
            result.tilesets.push_back(std::move(tileset));
        }
    }
    std::sort(
        result.tilesets.begin(),
        result.tilesets.end(),
        [](const TilesetDiscovery& left, const TilesetDiscovery& right) {
            if (left.score != right.score) {
                return left.score > right.score;
            }
            return left.address < right.address;
        });
    if (static_cast<int>(result.tilesets.size()) > std::max(1, max_candidates)) {
        result.tilesets.resize(static_cast<size_t>(std::max(1, max_candidates)));
    }
    return result;
}

ViceMapScanResult ScanViceMapDiscoveries(
    const ViceSnapshot& snapshot,
    int ram_bank,
    int max_tile_index,
    ViceMapLayout map_layout,
    const std::vector<std::pair<int, int>>& exclude_ranges,
    const std::atomic<bool>* cancel_flag,
    int max_candidates,
    const ViceRipConfig* active_config)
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

    // Run screen-anchored discovery first when an active non-bitmap config is
    // available, pinning verified live-screen matches above statistical hits.
    std::vector<MapDiscovery> live_matches;
    if (active_config != nullptr && !active_config->pictureRipMode) {
        live_matches = FindMapsMatchingLiveScreen(
            ram_64k,
            snapshot.colorRam().data(),
            *active_config,
            exclude_ranges,
            cancel_flag,
            std::min(4, capped_candidates));
        if (IsCanceled(cancel_flag)) {
            result.wasCanceled = true;
            return result;
        }
        for (MapDiscovery& live_map : live_matches) {
            AnnotateDuplicateHalf(ram_64k, live_map);
        }
    }

    // Skip 8-bit statistical scanning when a >256-tile config already found
    // live matches, preventing noisy 1-byte fragments from crowding 16-bit hits.
    const bool skip_8bit_statistical = (active_config != nullptr)
        && (EffectiveMaxTilesForConfig(*active_config) > 256)
        && !live_matches.empty();

    result.mapDiscoveries.reserve(static_cast<size_t>(capped_candidates));
    for (MapDiscovery& live_map : live_matches) {
        if (static_cast<int>(result.mapDiscoveries.size()) >= capped_candidates) {
            break;
        }
        result.mapDiscoveries.push_back(std::move(live_map));
    }

    if (!skip_8bit_statistical && static_cast<int>(result.mapDiscoveries.size()) < capped_candidates) {
        const std::vector<ViceMapCandidate> raw_candidates = ScanViceMapCandidates(
            ram_64k,
            result.maxTileIndex,
            exclude_ranges,
            capped_candidates,
            cancel_flag);
        if (IsCanceled(cancel_flag)) {
            result.mapDiscoveries.clear();
            result.wasCanceled = true;
            return result;
        }

        // Append non-overlapping statistical candidates as fallback; deduplicate
        // against pinned maps by (address, width) and >= 50% overlap on 16-bit hits.
        const size_t pinned_count = result.mapDiscoveries.size();
        for (const ViceMapCandidate& candidate : raw_candidates) {
            if (IsCanceled(cancel_flag)) {
                result.mapDiscoveries.clear();
                result.wasCanceled = true;
                return result;
            }
            if (static_cast<int>(result.mapDiscoveries.size()) >= capped_candidates) {
                break;
            }

            bool overlaps_pinned = false;
            for (size_t pinned_index = 0U; pinned_index < pinned_count; ++pinned_index) {
                const MapDiscovery& pinned = result.mapDiscoveries[pinned_index];
                if (candidate.address == pinned.address && candidate.width == pinned.width) {
                    overlaps_pinned = true;
                    break;
                }
                if (pinned.is16BitLE
                    && MapsSignificantlyOverlap(
                        candidate.address,
                        candidate.byteLength,
                        pinned.address,
                        pinned.byteLength)) {
                    overlaps_pinned = true;
                    break;
                }
            }
            if (overlaps_pinned) {
                continue;
            }
            result.mapDiscoveries.push_back(
                AnnotateMapDiscovery(ram_64k, candidate, result.maxTileIndex, map_layout));
        }
    }
    return result;
}

} // namespace vchar64::vice
