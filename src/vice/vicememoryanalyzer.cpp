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
    int s1_same = 0;
    int s1_total = 0;
    int s3_same = 0;
    int s3_total = 0;
    for (int i = 0; i < byte_count - 3; ++i) {
        const uint8_t cur = block[i];
        const uint8_t next1 = block[i + 1];
        if (cur != 0U || next1 != 0U) {
            s1_same += 8 - std::popcount(static_cast<uint8_t>(cur ^ next1));
            s1_total += 8;
        }
        const uint8_t next3 = block[i + 3];
        if (cur != 0U || next3 != 0U) {
            s3_same += 8 - std::popcount(static_cast<uint8_t>(cur ^ next3));
            s3_total += 8;
        }
    }
    metrics.stride1_corr = (s1_total > 0) ? (static_cast<double>(s1_same) / static_cast<double>(s1_total)) : 0.0;
    metrics.stride3_corr = (s3_total > 0) ? (static_cast<double>(s3_same) / static_cast<double>(s3_total)) : 0.0;

    // 64-byte hardware sprite padding check (every 64th byte offset 63 is unused).
    const int sprite_slots = byte_count / 64;
    if (sprite_slots >= 16) {
        std::array<int, 256> pad_freq { };
        int max_pad = 0;
        for (int s = 0; s < sprite_slots; ++s) {
            const uint8_t pad = block[s * 64 + 63];
            max_pad = std::max(max_pad, ++pad_freq[pad]);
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
            const uint8_t bdiff = static_cast<uint8_t>(block[glyph_base + 7] ^ block[glyph_base + 8]);
            inter_same_1bpp += 8 - std::popcount(bdiff);
            const uint8_t pair_diff = static_cast<uint8_t>((bdiff | (bdiff >> 1U)) & 0x55U);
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

        const uint8_t* const blk = ram_64k + slot_address;
        std::array<int, 256> freq { };
        int non_zero_bytes = 0;
        for (int i = 0; i < 8000; ++i) {
            ++freq[blk[i]];
            if (blk[i] != 0U) {
                ++non_zero_bytes;
            }
        }
        int distinct = 0;
        double entropy = 0.0;
        constexpr double kInv8000 = 1.0 / 8000.0;
        for (int count : freq) {
            if (count > 0) {
                ++distinct;
                const double p = static_cast<double>(count) * kInv8000;
                entropy -= p * std::log2(p);
            }
        }

        // Measure intra-cell vertical correlation vs stride-320 (next screen row)
        // continuity vs horizontal cell-edge continuity across the 1,000 cells.
        int intra_same = 0;
        int intra_total = 0;
        int s320_same = 0;
        int s320_total = 0;
        int s8_same = 0;
        int s8_total = 0;

        for (int cell = 0; cell < 1000; ++cell) {
            const int base = cell * 8;
            for (int r = 0; r < 7; ++r) {
                if (blk[base + r] != 0U || blk[base + r + 1] != 0U) {
                    intra_same += 8 - std::popcount(static_cast<uint8_t>(blk[base + r] ^ blk[base + r + 1]));
                    intra_total += 8;
                }
            }
            if (cell + 40 < 1000) {
                const uint8_t b7 = blk[base + 7];
                const uint8_t next_row0 = blk[(cell + 40) * 8];
                if (b7 != 0U || next_row0 != 0U) {
                    s320_same += 8 - std::popcount(static_cast<uint8_t>(b7 ^ next_row0));
                    s320_total += 8;
                }
            }
            if (cell + 1 < 1000) {
                const uint8_t b7 = blk[base + 7];
                const uint8_t next_c0 = blk[(cell + 1) * 8];
                if (b7 != 0U || next_c0 != 0U) {
                    s8_same += 8 - std::popcount(static_cast<uint8_t>(b7 ^ next_c0));
                    s8_total += 8;
                }
            }
        }

        const double intra_corr = (intra_total > 0) ? (static_cast<double>(intra_same) / static_cast<double>(intra_total)) : 0.0;
        const double s320_corr = (s320_total > 0) ? (static_cast<double>(s320_same) / static_cast<double>(s320_total)) : 0.0;
        const double s8_corr = (s8_total > 0) ? (static_cast<double>(s8_same) / static_cast<double>(s8_total)) : 0.0;

        // A true 320x200 / 160x200 bitmap has strong vertical continuity both
        // within cells AND across 320-byte screen-row boundaries, significantly
        // exceeding random cell-to-cell boundary correlation (s8_corr).
        const bool passes = (non_zero_bytes >= 1600)
            && (distinct >= 32)
            && (entropy >= 2.5)
            && (intra_corr >= 0.72)
            && (s320_corr >= 0.68)
            && ((s320_corr - s8_corr) >= 0.065);

        if (!is_active && !passes) {
            continue;
        }

        vchar64::vice::BitmapDiscovery discovery;
        discovery.address = is_active ? active_vic.bitmapAddress : slot_address;
        discovery.isActiveVic = is_active;
        discovery.stride320Correlation = s320_corr;
        discovery.score = is_active ? 2.0 : (s320_corr + (s320_corr - s8_corr) * 2.0);
        if (is_active) {
            discovery.screenRamAddress = active_vic.screenRamAddress;
            discovery.suggestedMulticolor = (active_vic.characterMode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR));
        } else {
            // Look for a 6502 cluster targeting the same 16 KiB VIC bank.
            const uint8_t target_bank = static_cast<uint8_t>((slot_address >> 14U) & 0x03U);
            discovery.screenRamAddress = static_cast<uint16_t>(static_cast<uint32_t>(target_bank) * 0x4000U + 0x0400U);
            discovery.suggestedMulticolor = EstimateMulticolorCharsetHint(blk, 4096);
            for (const vchar64::vice::VicRegisterCluster& cluster : vic_clusters) {
                if (cluster.resolvedVicBank(active_vic.vicBank) == target_bank) {
                    if (const std::optional<uint16_t> sr = cluster.resolvedScreenAddress(active_vic.vicBank)) {
                        discovery.screenRamAddress = *sr;
                    }
                    if (const std::optional<uint8_t> mode = cluster.resolvedCharacterMode()) {
                        discovery.suggestedMulticolor = (*mode == static_cast<uint8_t>(State::CHARACTER_MODE_BITMAP_MULTICOLOR))
                            || (*mode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR));
                    }
                    break;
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
        if (map_layout == vchar64::vice::ViceMapLayout::kRowMajorFlipY) {
            discovery.suggestedUniqueCrop = QRect(
                0,
                discovery.height - half_primary,
                discovery.width,
                half_primary);
        } else if (map_layout == vchar64::vice::ViceMapLayout::kColumnMajor) {
            discovery.suggestedUniqueCrop = QRect(0, 0, half_primary, discovery.height);
        } else {
            discovery.suggestedUniqueCrop = QRect(0, 0, discovery.width, half_primary);
        }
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

// Re-computes `suggestedUniqueCrop` on an existing `MapDiscovery` after
// visual-seam orientation inference updates `suggestedLayout`.
void RefreshDuplicateHalfCropForLayout(vchar64::vice::MapDiscovery& discovery) noexcept
{
    if (!discovery.isDuplicateHalf) {
        return;
    }
    const bool is_col_major = (discovery.suggestedLayout == vchar64::vice::ViceMapLayout::kColumnMajor);
    const int primary_dim = is_col_major ? discovery.width : discovery.height;
    const int half_primary = primary_dim / 2;
    if (half_primary < 1) {
        return;
    }
    if (discovery.suggestedLayout == vchar64::vice::ViceMapLayout::kRowMajorFlipY) {
        discovery.suggestedUniqueCrop = QRect(0, discovery.height - half_primary, discovery.width, half_primary);
    } else if (is_col_major) {
        discovery.suggestedUniqueCrop = QRect(0, 0, half_primary, discovery.height);
    } else {
        discovery.suggestedUniqueCrop = QRect(0, 0, discovery.width, half_primary);
    }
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
// 6502 code heuristics overlaid with sprites, maps, tile tables, charsets,
// bitmaps, and active VIC-II regions.
[[nodiscard]] std::array<vchar64::vice::MemoryRegionKind, kPageCount> ClassifyMemoryPages(
    const uint8_t* ram_64k,
    int ram_bank,
    const vchar64::vice::ViceAnalysisResult& analysis,
    const std::array<bool, kCharsetSlotCount>& sprite_slots) noexcept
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

// Synthesizes 1-click Scene Bundles pairing coherent Charset + Palette/Mode +
// Tileset + Map (or Bitmap) discoveries. Scene #0 is always the pinned Live
// VIC-II Screen.
[[nodiscard]] std::vector<vchar64::vice::ViceSceneDiscovery> SynthesizeSceneBundles(
    const vchar64::vice::ViceSnapshot& snapshot,
    const vchar64::vice::ViceAnalysisResult& analysis)
{
    std::vector<vchar64::vice::ViceSceneDiscovery> scenes;

    // Scene 0: Always pin Live VIC-II Screen.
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
        scenes.push_back(std::move(live_scene));
    }

    // Check for an upgraded live-screen tileset scene (SEUCK 5x5 blocks,
    // native Formulaic Linear/Interleaved/2D-Sheet such as Boulder Dash,
    // live-screen arbitrary blocks, or a RAM table paired with a live-screen map).
    if (!analysis.activeVic.isBitmapMode) {
        const vchar64::vice::TilesetDiscovery* best_live_tileset = nullptr;
        for (const vchar64::vice::TilesetDiscovery& ts : analysis.tilesets) {
            if (ts.charsetAddress != analysis.activeVic.charsetAddress) {
                continue;
            }
            if (ts.sourceKind == vchar64::vice::TilesetSourceKind::kSeuckBlocks) {
                best_live_tileset = &ts;
                break;
            }
        }
        if (best_live_tileset == nullptr) {
            for (const vchar64::vice::TilesetDiscovery& ts : analysis.tilesets) {
                if (ts.charsetAddress != analysis.activeVic.charsetAddress) {
                    continue;
                }
                if (ts.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset
                    || ts.sourceKind == vchar64::vice::TilesetSourceKind::kLiveScreenBlocks) {
                    best_live_tileset = &ts;
                    break;
                }
            }
        }
        if (best_live_tileset == nullptr) {
            bool has_live_reverse_map = false;
            for (const vchar64::vice::MapDiscovery& mp : analysis.mapDiscoveries) {
                if (mp.matchedLiveScreen) {
                    has_live_reverse_map = true;
                    break;
                }
            }
            if (has_live_reverse_map) {
                for (const vchar64::vice::TilesetDiscovery& ts : analysis.tilesets) {
                    if (ts.charsetAddress == analysis.activeVic.charsetAddress
                        && ts.sourceKind == vchar64::vice::TilesetSourceKind::kRamTileTable) {
                        best_live_tileset = &ts;
                        break;
                    }
                }
            }
        }
        if (best_live_tileset != nullptr) {
            const vchar64::vice::TilesetDiscovery& ts = *best_live_tileset;
            vchar64::vice::ViceSceneDiscovery upgraded;
            upgraded.isLiveVic = false;
            upgraded.hasTileset = true;
            upgraded.confidence = std::clamp(ts.score, 0.5, 0.99);
            upgraded.recipe.config = vchar64::vice::ViceRipSession::makeDefaultConfig(snapshot);
            upgraded.recipe.config.ramBank = analysis.ramBank;
            upgraded.recipe.config.tileSize = ts.tileSize;
            upgraded.recipe.config.tileCount = ts.tileCount;
            upgraded.recipe.config.tileLayout = ts.layout;

            if (ts.sourceKind == vchar64::vice::TilesetSourceKind::kSeuckBlocks) {
                upgraded.recipe.config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
                upgraded.recipe.config.tileTableAddress = ts.address;
                if (ts.tileColorRamAddress >= 0) {
                    upgraded.recipe.config.tileOrCharColorRamAddress = ts.tileColorRamAddress;
                    upgraded.recipe.config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
                }
                for (const vchar64::vice::MapDiscovery& mp : analysis.mapDiscoveries) {
                    if (mp.matchedLiveScreen) {
                        upgraded.hasCustomMap = true;
                        upgraded.recipe.config.mapRamAddress = static_cast<int32_t>(mp.address);
                        upgraded.recipe.config.mapSize = QSize(mp.width, mp.height);
                        upgraded.recipe.config.mapLayout = mp.suggestedLayout;
                        upgraded.recipe.config.map16BitLE = mp.is16BitLE;
                        upgraded.recipe.config.mapCropRect = mp.suggestedUniqueCrop;
                        break;
                    }
                }
                upgraded.title = QStringLiteral("SEUCK Level (5x5 Blocks)");
                upgraded.subtitle = upgraded.hasCustomMap
                    ? QStringLiteral("CS %1 · TL %2 (128x 5x5) · Map %3x%4")
                          .arg(FormatHex4(ts.charsetAddress), FormatHex4(ts.address))
                          .arg(upgraded.recipe.config.mapSize.width())
                          .arg(upgraded.recipe.config.mapSize.height())
                    : QStringLiteral("CS %1 · TL %2 (128x 5x5)")
                          .arg(FormatHex4(ts.charsetAddress), FormatHex4(ts.address));
                scenes.push_back(std::move(upgraded));
            } else if (ts.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
                upgraded.recipe.config.tilesetMode = vchar64::vice::ViceTilesetMode::kFormulaic;
                upgraded.recipe.config.formulaicLayoutMode = ts.formulaicLayoutMode;
                upgraded.recipe.config.tileInterleaved = ts.tileInterleaved;
                for (const vchar64::vice::MapDiscovery& mp : analysis.mapDiscoveries) {
                    if (mp.matchedLiveScreen) {
                        upgraded.hasCustomMap = true;
                        upgraded.recipe.config.mapRamAddress = static_cast<int32_t>(mp.address);
                        upgraded.recipe.config.mapSize = QSize(mp.width, mp.height);
                        upgraded.recipe.config.mapLayout = mp.suggestedLayout;
                        upgraded.recipe.config.map16BitLE = mp.is16BitLE;
                        upgraded.recipe.config.mapCropRect = mp.suggestedUniqueCrop;
                        break;
                    }
                }
                if (!upgraded.hasCustomMap && !ts.extractedMapCells.empty()) {
                    if (ts.screenOffsetY > 0) {
                        upgraded.recipe.config.customMapCellsOverride = ts.extractedMapCells;
                        upgraded.recipe.config.customMapColorsOverride = ts.extractedMapColors;
                    }
                    upgraded.recipe.config.mapSize = ts.extractedMapSize;
                    upgraded.recipe.config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
                } else if (!upgraded.hasCustomMap) {
                    upgraded.recipe.config.mapSize = QSize(
                        std::max(1, 40 / std::max(1, ts.tileSize.width())),
                        std::max(1, 25 / std::max(1, ts.tileSize.height())));
                }
                const QString pattern_tag = (ts.formulaicLayoutMode == State::TILE_LAYOUT_FORMULA_SHEET)
                    ? QStringLiteral("%1-col Sheet").arg(ts.tileInterleaved)
                    : ((ts.tileInterleaved <= 1)
                              ? QStringLiteral("Linear")
                              : QStringLiteral("Interleaved +%1").arg(ts.tileInterleaved));
                upgraded.title = upgraded.hasCustomMap
                    ? QStringLiteral("Live Level + %1x%2 Formulaic").arg(ts.tileSize.width()).arg(ts.tileSize.height())
                    : QStringLiteral("Live Screen + %1x%2 Formulaic").arg(ts.tileSize.width()).arg(ts.tileSize.height());
                upgraded.subtitle = QStringLiteral("CS %1 · %2 · %3x%4")
                                        .arg(FormatHex4(ts.charsetAddress), pattern_tag)
                                        .arg(upgraded.recipe.config.mapSize.width())
                                        .arg(upgraded.recipe.config.mapSize.height());
                scenes.push_back(std::move(upgraded));
            } else if (ts.sourceKind == vchar64::vice::TilesetSourceKind::kLiveScreenBlocks) {
                upgraded.recipe.config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
                upgraded.recipe.config.tileTableAddress = ts.address;
                upgraded.recipe.config.customTileTableOverride = ts.extractedTileTable;
                upgraded.recipe.config.customMapCellsOverride = ts.extractedMapCells;
                upgraded.recipe.config.customMapColorsOverride = ts.extractedMapColors;
                upgraded.recipe.config.mapSize = ts.extractedMapSize;
                upgraded.recipe.config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_PER_TILE);
                upgraded.title = QStringLiteral("Live Screen + %1x%2 Tileset")
                                     .arg(ts.tileSize.width())
                                     .arg(ts.tileSize.height());
                upgraded.subtitle = QStringLiteral("CS %1 · %2 unique tiles · %3x%4")
                                        .arg(FormatHex4(ts.charsetAddress))
                                        .arg(ts.tileCount)
                                        .arg(ts.extractedMapSize.width())
                                        .arg(ts.extractedMapSize.height());
                scenes.push_back(std::move(upgraded));
            } else if (ts.sourceKind == vchar64::vice::TilesetSourceKind::kRamTileTable) {
                upgraded.recipe.config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
                upgraded.recipe.config.tileTableAddress = ts.address;
                for (const vchar64::vice::MapDiscovery& mp : analysis.mapDiscoveries) {
                    if (mp.matchedLiveScreen) {
                        upgraded.hasCustomMap = true;
                        upgraded.recipe.config.mapRamAddress = static_cast<int32_t>(mp.address);
                        upgraded.recipe.config.mapSize = QSize(mp.width, mp.height);
                        upgraded.recipe.config.mapLayout = mp.suggestedLayout;
                        upgraded.recipe.config.map16BitLE = mp.is16BitLE;
                        upgraded.recipe.config.mapCropRect = mp.suggestedUniqueCrop;
                        break;
                    }
                }
                upgraded.title = upgraded.hasCustomMap
                    ? QStringLiteral("Live Level + %1x%2 Tiles").arg(ts.tileSize.width()).arg(ts.tileSize.height())
                    : QStringLiteral("Live Screen + %1x%2 Table").arg(ts.tileSize.width()).arg(ts.tileSize.height());
                upgraded.subtitle = QStringLiteral("CS %1 · TL %2 (%3x %4x%5)")
                                        .arg(FormatHex4(ts.charsetAddress), FormatHex4(ts.address))
                                        .arg(ts.tileCount)
                                        .arg(ts.tileSize.width())
                                        .arg(ts.tileSize.height());
                scenes.push_back(std::move(upgraded));
            }
        }
    }

    // Synthesize dormant / hidden level scenes for non-active charsets that have
    // a discovered RAM tileset or Formulaic charset paired with a map (e.g.,
    // Rambo gameplay level or dormant Formulaic level).
    for (const vchar64::vice::TilesetDiscovery& ts : analysis.tilesets) {
        if (ts.sourceKind != vchar64::vice::TilesetSourceKind::kRamTileTable
            && ts.sourceKind != vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
            continue;
        }
        if (ts.charsetAddress == analysis.activeVic.charsetAddress && !analysis.activeVic.isBitmapMode) {
            continue;
        }
        // Find matching CharsetDiscovery.
        const vchar64::vice::CharsetDiscovery* matched_charset = nullptr;
        for (const vchar64::vice::CharsetDiscovery& cs : analysis.charsets) {
            if (cs.address == ts.charsetAddress) {
                matched_charset = &cs;
                break;
            }
        }
        if (matched_charset == nullptr) {
            continue;
        }

        // Find best matching map whose max tile count fits ts.tileCount.
        const vchar64::vice::MapDiscovery* matched_map = nullptr;
        for (const vchar64::vice::MapDiscovery& mp : analysis.mapDiscoveries) {
            if (mp.maxTileIndexUsed <= ts.tileCount + 16 && mp.byteLength >= 256) {
                matched_map = &mp;
                break;
            }
        }
        if (matched_map == nullptr && ts.score < 0.50) {
            continue;
        }

        vchar64::vice::ViceSceneDiscovery dormant;
        dormant.isLiveVic = false;
        dormant.hasTileset = true;
        dormant.hasCustomMap = (matched_map != nullptr);
        dormant.confidence = std::clamp(ts.score, 0.35, 0.99);

        dormant.recipe.config = vchar64::vice::ViceRipSession::makeDefaultConfig(snapshot);
        dormant.recipe.config.ramBank = analysis.ramBank;
        dormant.recipe.config.pictureRipMode = false;
        dormant.recipe.config.charsetOrBitmapAddress = matched_charset->address;
        dormant.recipe.config.characterMode = matched_charset->suggestedCharacterMode;
        dormant.recipe.config.foregroundColorMode = static_cast<uint8_t>(State::FOREGROUND_COLOR_GLOBAL);
        dormant.recipe.config.tileSize = ts.tileSize;
        dormant.recipe.config.tileCount = ts.tileCount;
        dormant.recipe.config.tileLayout = ts.layout;
        if (ts.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
            dormant.recipe.config.tilesetMode = vchar64::vice::ViceTilesetMode::kFormulaic;
            dormant.recipe.config.formulaicLayoutMode = ts.formulaicLayoutMode;
            dormant.recipe.config.tileInterleaved = ts.tileInterleaved;
        } else {
            dormant.recipe.config.tilesetMode = vchar64::vice::ViceTilesetMode::kTileTable;
            dormant.recipe.config.tileTableAddress = ts.address;
        }

        // Attach best 6502 palette cluster (preferring one with >= 3 BG colors).
        for (const vchar64::vice::VicRegisterCluster& cluster : analysis.vicClusters) {
            if (cluster.hasBgPalette()) {
                std::array<uint8_t, 4> bg = analysis.activeVic.vicBgColors;
                if (cluster.d021.has_value()) {
                    bg[0] = *cluster.d021;
                }
                if (cluster.d022.has_value()) {
                    bg[1] = *cluster.d022;
                }
                if (cluster.d023.has_value()) {
                    bg[2] = *cluster.d023;
                }
                if (cluster.d024.has_value()) {
                    bg[3] = *cluster.d024;
                }
                dormant.recipe.paletteOverrides.vicBgColors = bg;
                if (const std::optional<uint8_t> cluster_mode = cluster.resolvedCharacterMode()) {
                    const auto mode = static_cast<State::CharacterMode>(*cluster_mode);
                    const bool downgrade_mc = matched_charset->multicolorHint
                        && (mode == State::CHARACTER_MODE_HIRES);
                    if (!State::isBitmapMode(mode) && !downgrade_mc) {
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
        }

        const QSize effective_map_size = (matched_map != nullptr && matched_map->suggestedUniqueCrop.has_value())
            ? matched_map->suggestedUniqueCrop->size()
            : ((matched_map != nullptr) ? QSize(matched_map->width, matched_map->height) : QSize(40, 25));

        if (ts.sourceKind == vchar64::vice::TilesetSourceKind::kFormulaicCharset) {
            const QString pattern_tag = (ts.formulaicLayoutMode == State::TILE_LAYOUT_FORMULA_SHEET)
                ? QStringLiteral("%1-col Sheet").arg(ts.tileInterleaved)
                : ((ts.tileInterleaved <= 1)
                          ? QStringLiteral("Linear")
                          : QStringLiteral("+%1").arg(ts.tileInterleaved));
            dormant.title = dormant.hasCustomMap
                ? QStringLiteral("Detected Formulaic Level @ %1").arg(FormatHex4(matched_map->address))
                : QStringLiteral("Detected Formulaic %1x%2 @ %3")
                      .arg(ts.tileSize.width())
                      .arg(ts.tileSize.height())
                      .arg(FormatHex4(ts.charsetAddress));
            QStringList sub_parts;
            sub_parts.append(QStringLiteral("CS %1 %2")
                    .arg(FormatHex4(matched_charset->address), ShortModeTag(dormant.recipe.config.characterMode)));
            sub_parts.append(QStringLiteral("%1x%2 %3")
                    .arg(ts.tileSize.width())
                    .arg(ts.tileSize.height())
                    .arg(pattern_tag));
            if (matched_map != nullptr) {
                sub_parts.append(QStringLiteral("Map %1x%2")
                        .arg(effective_map_size.width())
                        .arg(effective_map_size.height()));
            }
            dormant.subtitle = sub_parts.join(QStringLiteral(" · "));
        } else {
            dormant.title = dormant.hasCustomMap
                ? QStringLiteral("Detected Level @ %1").arg(FormatHex4(matched_map->address))
                : QStringLiteral("Detected Tileset @ %1").arg(FormatHex4(ts.address));
            QStringList sub_parts;
            sub_parts.append(QStringLiteral("CS %1 %2")
                    .arg(FormatHex4(matched_charset->address), ShortModeTag(dormant.recipe.config.characterMode)));
            sub_parts.append(QStringLiteral("%1x %2x%3 @ %4")
                    .arg(ts.tileCount)
                    .arg(ts.tileSize.width())
                    .arg(ts.tileSize.height())
                    .arg(FormatHex4(ts.address)));
            if (matched_map != nullptr) {
                sub_parts.append(QStringLiteral("Map %1x%2")
                        .arg(effective_map_size.width())
                        .arg(effective_map_size.height()));
            }
            dormant.subtitle = sub_parts.join(QStringLiteral(" · "));
        }
        scenes.push_back(std::move(dormant));
        if (scenes.size() >= 4U) {
            break;
        }
    }

    // Add dormant 8 KiB bitmap scenes if found.
    for (const vchar64::vice::BitmapDiscovery& bm : analysis.bitmaps) {
        if (bm.isActiveVic || scenes.size() >= 4U) {
            continue;
        }
        vchar64::vice::ViceSceneDiscovery bm_scene;
        bm_scene.isBitmap = true;
        bm_scene.confidence = std::clamp(bm.score * 0.5, 0.3, 0.95);
        bm_scene.recipe.config = vchar64::vice::ViceRipSession::makeDefaultConfig(snapshot);
        bm_scene.recipe.config.ramBank = analysis.ramBank;
        bm_scene.recipe.config.pictureRipMode = true;
        bm_scene.recipe.config.charsetOrBitmapAddress = bm.address;
        bm_scene.recipe.config.screenRamAddress = bm.screenRamAddress;
        bm_scene.recipe.config.characterMode = static_cast<uint8_t>(
            bm.suggestedMulticolor ? State::CHARACTER_MODE_BITMAP_MULTICOLOR : State::CHARACTER_MODE_BITMAP_HIRES);
        bm_scene.title = QStringLiteral("Detected Bitmap @ %1").arg(FormatHex4(bm.address));
        bm_scene.subtitle = QStringLiteral("%1 · SR %2")
                                .arg(ShortModeTag(bm_scene.recipe.config.characterMode), FormatHex4(bm.screenRamAddress));
        scenes.push_back(std::move(bm_scene));
    }

    return scenes;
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

    // Step 5a: Structural SEUCK 5x5 Block Table ($1A00) + Background Map ($0900)
    // and Live-Screen Tileset & Reverse-Lookup Map Detection (Bank 0, Text/ECM).
    std::vector<TilesetDiscovery> all_tilesets;
    constexpr uint16_t kSeuckBlocksAddress = 0x1A00U;
    constexpr int kSeuckBlockCount = 128;
    constexpr int kSeuckBlockBytes = kSeuckBlockCount * 25;
    constexpr int32_t kSeuckBlockColorsAddress = 0xB749;
    constexpr uint16_t kSeuckMapAddress = 0x0900U;
    constexpr int kSeuckMapWidth = 8;
    constexpr int kSeuckMapHeight = 544;
    constexpr int kSeuckMapBytes = kSeuckMapWidth * kSeuckMapHeight;

    bool has_seuck_blocks = false;
    if (result.ramBank == 0 && result.activeVic.isSeuck) {
        bool any_non_zero_block = false;
        for (int i = 0; i < kSeuckBlockBytes; ++i) {
            if (ram_64k[kSeuckBlocksAddress + i] != 0U) {
                any_non_zero_block = true;
                break;
            }
        }
        if (any_non_zero_block) {
            has_seuck_blocks = true;
            TilesetDiscovery seuck_ts;
            seuck_ts.sourceKind = TilesetSourceKind::kSeuckBlocks;
            seuck_ts.address = kSeuckBlocksAddress;
            seuck_ts.charsetAddress = result.activeVic.charsetAddress;
            seuck_ts.tileSize = QSize(5, 5);
            seuck_ts.tileCount = kSeuckBlockCount;
            seuck_ts.layout = ViceTileLayout::kInterleavedRowMajor;
            seuck_ts.tileColorRamAddress = kSeuckBlockColorsAddress;
            seuck_ts.score = 1.0;
            all_tilesets.push_back(std::move(seuck_ts));

            // Verify SEUCK background map at $0900..$19FF (8x544 Flip-Y, tile IDs 0..127).
            bool valid_seuck_map = true;
            bool any_non_zero_map = false;
            int max_seuck_tid = 0;
            for (int i = 0; i < kSeuckMapBytes; ++i) {
                const uint8_t tid = ram_64k[kSeuckMapAddress + i];
                if (tid >= static_cast<uint8_t>(kSeuckBlockCount)) {
                    valid_seuck_map = false;
                    break;
                }
                if (tid != 0U) {
                    any_non_zero_map = true;
                    max_seuck_tid = std::max(max_seuck_tid, static_cast<int>(tid));
                }
            }
            if (valid_seuck_map && any_non_zero_map) {
                MapDiscovery seuck_map;
                seuck_map.address = kSeuckMapAddress;
                seuck_map.width = kSeuckMapWidth;
                seuck_map.height = kSeuckMapHeight;
                seuck_map.byteLength = kSeuckMapBytes;
                seuck_map.maxTileIndexUsed = max_seuck_tid;
                seuck_map.suggestedLayout = ViceMapLayout::kRowMajorFlipY;
                seuck_map.layoutInferred = true;
                seuck_map.matchedLiveScreen = true;
                seuck_map.score = 24.0;
                merged_maps.erase(
                    std::remove_if(
                        merged_maps.begin(),
                        merged_maps.end(),
                        [](const MapDiscovery& existing) {
                            return existing.address >= kSeuckMapAddress
                                && existing.address < (kSeuckMapAddress + kSeuckMapBytes);
                        }),
                    merged_maps.end());
                merged_maps.insert(merged_maps.begin(), std::move(seuck_map));
            }
        }
    }

    if (result.ramBank == 0 && !result.activeVic.isBitmapMode && !has_seuck_blocks) {
        LiveScreenTilesetOutput live_tiles = DetectLiveScreenTilesets(
            ram_64k,
            snapshot.colorRam().data(),
            result.activeVic.screenRamAddress,
            result.activeVic.charsetAddress,
            pass_a_excludes,
            cancel_flag,
            result.activeVic.characterMode);
        if (live_tiles.canceled) {
            result.wasCanceled = true;
            return result;
        }
        for (TilesetDiscovery& ts : live_tiles.tilesets) {
            all_tilesets.push_back(std::move(ts));
        }
        if (!live_tiles.reverseLookupMaps.empty()) {
            for (MapDiscovery& rev_map : live_tiles.reverseLookupMaps) {
                AnnotateDuplicateHalf(ram_64k, rev_map);
            }
            // Drop statistical candidates that duplicate or strongly overlap
            // (>= 50% byte span) a verified live-screen map before pinning.
            merged_maps.erase(
                std::remove_if(
                    merged_maps.begin(),
                    merged_maps.end(),
                    [&live_tiles](const MapDiscovery& existing) {
                        const int ex_start = static_cast<int>(existing.address);
                        const int ex_len = std::max(1, existing.byteLength);
                        const int ex_end = ex_start + ex_len;
                        for (const MapDiscovery& pinned : live_tiles.reverseLookupMaps) {
                            if (existing.address == pinned.address && existing.width == pinned.width) {
                                return true;
                            }
                            const int pin_start = static_cast<int>(pinned.address);
                            const int pin_len = std::max(1, pinned.byteLength);
                            const int pin_end = pin_start + pin_len;
                            const int overlap = std::min(ex_end, pin_end) - std::max(ex_start, pin_start);
                            if (overlap > 0 && overlap * 2 >= std::min(ex_len, pin_len)) {
                                return true;
                            }
                        }
                        return false;
                    }),
                merged_maps.end());
            merged_maps.insert(
                merged_maps.begin(),
                std::make_move_iterator(live_tiles.reverseLookupMaps.begin()),
                std::make_move_iterator(live_tiles.reverseLookupMaps.end()));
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

    const size_t charsets_to_probe = std::min<size_t>(result.charsets.size(), 3U);
    for (size_t i = 0U; i < charsets_to_probe; ++i) {
        if (IsCanceled(cancel_flag)) {
            result.wasCanceled = true;
            return result;
        }
        const CharsetDiscovery& cs = result.charsets[i];
        const bool is_mc = (cs.suggestedCharacterMode == static_cast<uint8_t>(State::CHARACTER_MODE_MULTICOLOR))
            || cs.multicolorHint;
        const std::unique_ptr<CharsetSeamLuts> seam_luts = BuildCharsetSeamLuts(ram_64k + cs.address, is_mc);
        const std::vector<TilesetDiscovery> dormant_tables = DetectDormantTileTables(
            ram_64k,
            cs.address,
            *seam_luts,
            merged_maps,
            dormant_excludes,
            cancel_flag,
            4);
        if (IsCanceled(cancel_flag)) {
            result.wasCanceled = true;
            return result;
        }
        for (const TilesetDiscovery& ts : dormant_tables) {
            // Refine paired maps' orientation via visual pixel-seam continuity!
            for (MapDiscovery& mp : merged_maps) {
                if (!mp.layoutInferred && mp.maxTileIndexUsed <= ts.tileCount + 16) {
                    const InferredMapLayout inferred = InferMapLayoutByVisualSeams(
                        ram_64k,
                        mp,
                        ts,
                        *seam_luts);
                    if (inferred.confident) {
                        mp.suggestedLayout = inferred.layout;
                        mp.layoutInferred = true;
                        RefreshDuplicateHalfCropForLayout(mp);
                    }
                }
            }
            all_tilesets.push_back(ts);
        }

        // Probe dormant Formulaic charset layouts (Linear, Interleaved, 2D Sheet)
        // when this charset does not already have a stronger live/SEUCK discovery.
        const bool has_live_for_charset = std::any_of(
            all_tilesets.begin(),
            all_tilesets.end(),
            [&cs](const TilesetDiscovery& existing) {
                return existing.charsetAddress == cs.address
                    && (existing.sourceKind == TilesetSourceKind::kFormulaicCharset
                        || existing.sourceKind == TilesetSourceKind::kSeuckBlocks);
            });
        if (!has_live_for_charset) {
            const std::vector<TilesetDiscovery> formulaic_candidates = DetectFormulaicCharsets(
                ram_64k,
                cs.address,
                cs.suggestedCharacterMode,
                *seam_luts,
                merged_maps,
                cancel_flag,
                2);
            if (IsCanceled(cancel_flag)) {
                result.wasCanceled = true;
                return result;
            }
            for (const TilesetDiscovery& ts : formulaic_candidates) {
                for (MapDiscovery& mp : merged_maps) {
                    if (!mp.layoutInferred && mp.maxTileIndexUsed < ts.tileCount) {
                        const InferredMapLayout inferred = InferMapLayoutByVisualSeams(
                            ram_64k,
                            mp,
                            ts,
                            *seam_luts);
                        if (inferred.confident) {
                            mp.suggestedLayout = inferred.layout;
                            mp.layoutInferred = true;
                            RefreshDuplicateHalfCropForLayout(mp);
                        }
                    }
                }
                all_tilesets.push_back(ts);
            }
        }
    }

    std::sort(
        all_tilesets.begin(),
        all_tilesets.end(),
        [](const TilesetDiscovery& lhs, const TilesetDiscovery& rhs) {
            if (lhs.score != rhs.score) {
                return lhs.score > rhs.score;
            }
            return lhs.address < rhs.address;
        });
    // Keep only the highest-scoring charset pairing for each RAM tile table
    // address & tile dimension so dormant tables do not attach redundantly to
    // unrelated charsets.
    std::vector<TilesetDiscovery> deduped_tilesets;
    deduped_tilesets.reserve(all_tilesets.size());
    for (TilesetDiscovery& candidate : all_tilesets) {
        bool duplicate = false;
        if (candidate.sourceKind == TilesetSourceKind::kRamTileTable) {
            for (const TilesetDiscovery& kept : deduped_tilesets) {
                if (kept.sourceKind == TilesetSourceKind::kRamTileTable
                    && kept.address == candidate.address
                    && kept.tileSize == candidate.tileSize) {
                    duplicate = true;
                    break;
                }
            }
        } else if (candidate.sourceKind == TilesetSourceKind::kFormulaicCharset) {
            for (const TilesetDiscovery& kept : deduped_tilesets) {
                if (kept.sourceKind == TilesetSourceKind::kFormulaicCharset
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
    if (all_tilesets.size() > 8U) {
        all_tilesets.resize(8U);
    }

    result.tilesets = std::move(all_tilesets);
    result.mapDiscoveries = std::move(merged_maps);

    // Step 6: Cross-layer Scene Bundle synthesis.
    result.scenes = SynthesizeSceneBundles(snapshot, result);

    // Step 7: 256-page classification (`$0000`–`$FFFF`).
    result.pageMap = ClassifyMemoryPages(ram_64k, result.ramBank, result, charset_detection.sprite_slots);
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
    int max_candidates)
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
        static_cast<uint8_t>(is_multicolor ? State::CHARACTER_MODE_MULTICOLOR : State::CHARACTER_MODE_HIRES),
        /*search_reverse_maps=*/false);
    if (live_tiles.canceled) {
        result.wasCanceled = true;
        return result;
    }

    const std::vector<std::pair<int, int>> code_ranges = CollectBaselineCodeRanges(ram_64k);
    all_excludes.insert(all_excludes.end(), code_ranges.begin(), code_ranges.end());
    all_excludes.emplace_back(static_cast<int>(screen_ram_address), 1024);

    const std::unique_ptr<CharsetSeamLuts> seam_luts = BuildCharsetSeamLuts(
        ram_64k + (charset_address & 0xF800U),
        is_multicolor);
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
        static_cast<uint8_t>(is_multicolor ? State::CHARACTER_MODE_MULTICOLOR : State::CHARACTER_MODE_HIRES),
        *seam_luts,
        paired_maps,
        cancel_flag,
        2);
    if (IsCanceled(cancel_flag)) {
        result.wasCanceled = true;
        return result;
    }

    result.tilesets = std::move(live_tiles.tilesets);
    if (result.ramBank == 0 && snapshot.info().isSeuck && charset_address == 0xF800U) {
        bool any_seuck_block = false;
        for (int i = 0; i < 128 * 25; ++i) {
            if (ram_64k[0x1A00 + i] != 0U) {
                any_seuck_block = true;
                break;
            }
        }
        if (any_seuck_block) {
            TilesetDiscovery seuck_ts;
            seuck_ts.sourceKind = TilesetSourceKind::kSeuckBlocks;
            seuck_ts.address = 0x1A00U;
            seuck_ts.charsetAddress = 0xF800U;
            seuck_ts.tileSize = QSize(5, 5);
            seuck_ts.tileCount = 128;
            seuck_ts.layout = ViceTileLayout::kInterleavedRowMajor;
            seuck_ts.tileColorRamAddress = 0xB749;
            seuck_ts.score = 1.0;
            result.tilesets.insert(result.tilesets.begin(), std::move(seuck_ts));
        }
    }
    for (TilesetDiscovery& ts : formulaic) {
        const bool already_present = std::any_of(
            result.tilesets.begin(),
            result.tilesets.end(),
            [&ts](const TilesetDiscovery& existing) {
                return existing.sourceKind == TilesetSourceKind::kFormulaicCharset
                    && existing.tileSize == ts.tileSize
                    && existing.formulaicLayoutMode == ts.formulaicLayoutMode
                    && existing.tileInterleaved == ts.tileInterleaved;
            });
        if (!already_present) {
            result.tilesets.push_back(std::move(ts));
        }
    }
    for (TilesetDiscovery& ts : dormant) {
        result.tilesets.push_back(std::move(ts));
    }
    std::sort(
        result.tilesets.begin(),
        result.tilesets.end(),
        [](const TilesetDiscovery& lhs, const TilesetDiscovery& rhs) {
            if (lhs.score != rhs.score) {
                return lhs.score > rhs.score;
            }
            return lhs.address < rhs.address;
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

            const int stat_start = static_cast<int>(candidate.address);
            const int stat_len = std::max(1, candidate.byteLength);
            const int stat_end = stat_start + stat_len;
            bool overlaps_pinned = false;
            for (size_t i = 0U; i < pinned_count; ++i) {
                const MapDiscovery& pinned = result.mapDiscoveries[i];
                if (candidate.address == pinned.address && candidate.width == pinned.width) {
                    overlaps_pinned = true;
                    break;
                }
                if (pinned.is16BitLE) {
                    const int pin_start = static_cast<int>(pinned.address);
                    const int pin_len = std::max(1, pinned.byteLength);
                    const int pin_end = pin_start + pin_len;
                    const int overlap = std::min(stat_end, pin_end) - std::max(stat_start, pin_start);
                    if (overlap > 0 && overlap * 2 >= std::min(stat_len, pin_len)) {
                        overlaps_pinned = true;
                        break;
                    }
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
