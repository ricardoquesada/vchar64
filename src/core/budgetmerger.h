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

#ifndef VCHAR64_CORE_BUDGETMERGER_H_
#define VCHAR64_CORE_BUDGETMERGER_H_

// Generic weighted O(U^2) nearest-neighbor budget merger with admissible
// lower-bound pruning, shared by `ImageConverter` (glyph and tile reduction)
// and `FontImporter` (1bpp and 2bpp force-fit glyph reduction).

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <type_traits>
#include <utility>
#include <vector>

namespace vchar64 {

// Counts differing 2-bit pixel pairs between two packed 64-bit Multicolor
// glyphs in 4 instructions. Because every differing pair contributes at least
// `1.0` to squared pen-index or perceptual Multicolor error, this count is an
// exact admissible lower bound for 2bpp budget merging.
[[nodiscard]] inline double ComputeTwoBppLowerBound(uint64_t bits_a, uint64_t bits_b) noexcept
{
    const uint64_t diff = bits_a ^ bits_b;
    const uint64_t differing_pairs = (diff | (diff >> 1U)) & 0x5555555555555555ULL;
    return static_cast<double>(std::popcount(differing_pairs));
}

// Default zero-cost lower-bound functor disabling branch-and-bound pruning.
// Guarantees bit-exact zero-overhead execution for call sites whose
// `PairErrorFn` is already trivial (such as 1bpp uint64_t Hamming popcount) or
// has no cheap admissible lower bound.
struct ZeroLowerBound {
    [[nodiscard]] constexpr double operator()(int, int) const noexcept
    {
        return 0.0;
    }
};

// Reduces `weights.size()` weighted items to at most `targetCount` clusters
// (clamped to at least 1). Non-negative `weights` are summed in place as
// clusters merge.
//
// If the item count exceeds `max(preClusterThreshold, targetCount)`, Loop 1
// assigns the lowest-weight tail items to the heaviest seeds using unweighted
// lower-bound pruning. Loop 2 then repeatedly merges the minimum weighted-error
// pair (`min(weight_a, weight_b) * pairErrorFn(a, b)`) using a cached
// nearest-neighbor table until at most `targetCount` clusters remain.
// `recompute_partner` applies weighted lower-bound pruning against `min_cost`.
// Because merging non-negative weights never decreases any remaining pair's
// cost, Loop 2 validates cached nearest neighbors lazily using each cluster's
// stale `best_cost` as an exact admissible lower bound, avoiding unpruned
// post-merge `O(U)` rescans while preserving bit-exact merge determinism.
//
// `pairErrorFn` must be a symmetric non-negative error metric
// `(int lhs, int rhs) -> double` (optionally accepting a third `cutoff`
// double). `lowerBoundFn`, when provided, must satisfy
// `0 <= lb(a, b) <= pairErrorFn(a, b)`. `outSurvivors` is cleared and filled
// with surviving original item indices. Returns a vector mapping each original
// item `[0..weights.size() - 1]` to its survivor slot
// `[0..outSurvivors.size() - 1]`.
template <typename PairErrorFn, typename LowerBoundFn = ZeroLowerBound>
[[nodiscard]] std::vector<int> mergeItemsToBudget(
    std::vector<int>& weights,
    int preClusterThreshold,
    int targetCount,
    PairErrorFn&& pairErrorFn,
    std::vector<int>& outSurvivors,
    LowerBoundFn&& lowerBoundFn = LowerBoundFn { })
{
    if (weights.empty()) {
        outSurvivors.clear();
        return { };
    }

    const int clamped_target = std::max(1, targetCount);
    const int original_count = static_cast<int>(weights.size());
    std::vector<int> original_to_seed(static_cast<size_t>(original_count), 0);
    std::vector<int> active_indices;

    const auto eval_pair_error = [&](int lhs, int rhs, double cutoff) -> double {
        if constexpr (std::is_invocable_r_v<double, PairErrorFn&, int, int, double>) {
            return pairErrorFn(lhs, rhs, cutoff);
        } else {
            return pairErrorFn(lhs, rhs);
        }
    };

    const int effective_pre_cluster = std::max(preClusterThreshold, clamped_target);
    if (original_count > effective_pre_cluster) {
        std::vector<int> by_weight(static_cast<size_t>(original_count));
        std::iota(by_weight.begin(), by_weight.end(), 0);
        std::stable_sort(by_weight.begin(), by_weight.end(), [&](int lhs, int rhs) {
            return weights[static_cast<size_t>(lhs)] > weights[static_cast<size_t>(rhs)];
        });

        active_indices.assign(by_weight.begin(), by_weight.begin() + effective_pre_cluster);
        for (int seed_position = 0; seed_position < effective_pre_cluster; ++seed_position) {
            original_to_seed[static_cast<size_t>(active_indices[static_cast<size_t>(seed_position)])] = seed_position;
        }

        // Loop 1: Assign each tail item to its lowest-error seed using unweighted
        // pruning. Start with `best_seed_index = -1` so the first seed always
        // evaluates exact error.
        for (int tail_position = effective_pre_cluster; tail_position < original_count; ++tail_position) {
            const int tail_item = by_weight[static_cast<size_t>(tail_position)];
            int best_seed_index = -1;
            double best_error = std::numeric_limits<double>::max();
            for (int seed_index = 0; seed_index < effective_pre_cluster; ++seed_index) {
                const int seed_item = active_indices[static_cast<size_t>(seed_index)];
                if (best_seed_index >= 0
                    && static_cast<double>(lowerBoundFn(tail_item, seed_item)) >= best_error) {
                    continue;
                }
                const double cutoff = (best_seed_index >= 0) ? best_error : std::numeric_limits<double>::max();
                const double pair_error = eval_pair_error(tail_item, seed_item, cutoff);
                if (best_seed_index < 0 || pair_error < best_error) {
                    best_error = pair_error;
                    best_seed_index = seed_index;
                }
            }
            original_to_seed[static_cast<size_t>(tail_item)] = best_seed_index;
            weights[static_cast<size_t>(active_indices[static_cast<size_t>(best_seed_index)])]
                += weights[static_cast<size_t>(tail_item)];
        }
    } else {
        active_indices.resize(static_cast<size_t>(original_count));
        std::iota(active_indices.begin(), active_indices.end(), 0);
        std::iota(original_to_seed.begin(), original_to_seed.end(), 0);
    }

    const int cluster_count = static_cast<int>(active_indices.size());
    std::vector<bool> alive(static_cast<size_t>(cluster_count), true);
    std::vector<int> parent(static_cast<size_t>(cluster_count));
    std::iota(parent.begin(), parent.end(), 0);

    std::vector<int> best_partner(static_cast<size_t>(cluster_count), -1);
    std::vector<double> best_cost(static_cast<size_t>(cluster_count), std::numeric_limits<double>::max());
    std::vector<int> cached_min_weight(static_cast<size_t>(cluster_count), 0);

    // Recomputes the lowest weighted-cost partner for `cluster_index` with
    // sound lower-bound pruning and early error cutoffs.
    const auto recompute_partner = [&](int cluster_index) {
        const int item_a = active_indices[static_cast<size_t>(cluster_index)];
        const int weight_a = weights[static_cast<size_t>(item_a)];
        int partner = -1;
        int partner_min_weight = 0;
        double min_cost = std::numeric_limits<double>::max();
        for (int other_cluster = 0; other_cluster < cluster_count; ++other_cluster) {
            if (other_cluster == cluster_index || !alive[static_cast<size_t>(other_cluster)]) {
                continue;
            }
            const int item_b = active_indices[static_cast<size_t>(other_cluster)];
            const int min_weight = std::min(weight_a, weights[static_cast<size_t>(item_b)]);
            if (partner >= 0
                && (static_cast<double>(min_weight) * static_cast<double>(lowerBoundFn(item_a, item_b))) >= min_cost) {
                continue;
            }
            const double error_cutoff = (partner >= 0 && min_weight > 0)
                ? std::nextafter(min_cost / static_cast<double>(min_weight), std::numeric_limits<double>::infinity())
                : std::numeric_limits<double>::max();
            const double pair_error = eval_pair_error(item_a, item_b, error_cutoff);
            if (partner >= 0 && pair_error >= error_cutoff) {
                continue;
            }
            const double cost = static_cast<double>(min_weight) * pair_error;
            if (partner < 0 || cost < min_cost) {
                min_cost = cost;
                partner = other_cluster;
                partner_min_weight = min_weight;
            }
        }
        best_partner[static_cast<size_t>(cluster_index)] = partner;
        best_cost[static_cast<size_t>(cluster_index)] = min_cost;
        cached_min_weight[static_cast<size_t>(cluster_index)] = partner_min_weight;
    };

    int alive_count = cluster_count;
    if (alive_count > clamped_target) {
        for (int cluster_index = 0; cluster_index < cluster_count; ++cluster_index) {
            recompute_partner(cluster_index);
        }
    }

    while (alive_count > clamped_target) {
        int surviving_cluster = -1;
        double min_global_cost = std::numeric_limits<double>::max();
        for (int cluster_index = 0; cluster_index < cluster_count; ++cluster_index) {
            if (!alive[static_cast<size_t>(cluster_index)]) {
                continue;
            }
            if (best_cost[static_cast<size_t>(cluster_index)] < min_global_cost) {
                min_global_cost = best_cost[static_cast<size_t>(cluster_index)];
                surviving_cluster = cluster_index;
            }
        }
        if (surviving_cluster < 0) {
            break;
        }
        int absorbed_cluster = best_partner[static_cast<size_t>(surviving_cluster)];
        const int surviving_item = active_indices[static_cast<size_t>(surviving_cluster)];
        const bool partner_stale = (absorbed_cluster < 0)
            || !alive[static_cast<size_t>(absorbed_cluster)]
            || (std::min(
                    weights[static_cast<size_t>(surviving_item)],
                    weights[static_cast<size_t>(active_indices[static_cast<size_t>(absorbed_cluster)])])
                != cached_min_weight[static_cast<size_t>(surviving_cluster)]);
        if (partner_stale) {
            recompute_partner(surviving_cluster);
            continue;
        }

        const int surviving_weight = weights[static_cast<size_t>(surviving_item)];
        const int absorbed_weight = weights[static_cast<size_t>(active_indices[static_cast<size_t>(absorbed_cluster)])];
        if (surviving_weight < absorbed_weight) {
            std::swap(surviving_cluster, absorbed_cluster);
        }

        alive[static_cast<size_t>(absorbed_cluster)] = false;
        --alive_count;
        weights[static_cast<size_t>(active_indices[static_cast<size_t>(surviving_cluster)])]
            += weights[static_cast<size_t>(active_indices[static_cast<size_t>(absorbed_cluster)])];
        parent[static_cast<size_t>(absorbed_cluster)] = surviving_cluster;

        // With non-negative weights, absorbing `absorbed_cluster` can only raise
        // or preserve pair costs. Retaining `min_global_cost` as a valid lower
        // bound while clearing `best_partner` defers recomputation lazily until
        // `surviving_cluster` again reaches the global minimum.
        best_partner[static_cast<size_t>(surviving_cluster)] = -1;
        best_cost[static_cast<size_t>(surviving_cluster)] = min_global_cost;
        cached_min_weight[static_cast<size_t>(surviving_cluster)] = 0;
    }

    std::vector<int> cluster_to_final(static_cast<size_t>(cluster_count), 0);
    outSurvivors.clear();
    outSurvivors.reserve(static_cast<size_t>(alive_count));
    for (int cluster_index = 0; cluster_index < cluster_count; ++cluster_index) {
        if (alive[static_cast<size_t>(cluster_index)]) {
            cluster_to_final[static_cast<size_t>(cluster_index)] = static_cast<int>(outSurvivors.size());
            outSurvivors.push_back(active_indices[static_cast<size_t>(cluster_index)]);
        }
    }

    const auto find_root = [&](int cluster_index) -> int {
        int current_cluster = cluster_index;
        while (parent[static_cast<size_t>(current_cluster)] != current_cluster) {
            current_cluster = parent[static_cast<size_t>(current_cluster)];
        }
        return current_cluster;
    };

    std::vector<int> original_to_final(static_cast<size_t>(original_count), 0);
    for (int item_index = 0; item_index < original_count; ++item_index) {
        const int root_cluster = find_root(original_to_seed[static_cast<size_t>(item_index)]);
        original_to_final[static_cast<size_t>(item_index)] = cluster_to_final[static_cast<size_t>(root_cluster)];
    }
    return original_to_final;
}

} // namespace vchar64

#endif // VCHAR64_CORE_BUDGETMERGER_H_
