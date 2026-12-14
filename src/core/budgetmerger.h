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
 * @file budgetmerger.h
 * @brief Generic weighted O(U^2) nearest-neighbor budget merger with admissible lower-bound pruning.
 *
 * Shared by `ImageConverter` (glyph and tile reduction) and `FontImporter` (1bpp and 2bpp
 * force-fit glyph reduction). Accepts an optional `LowerBoundFn` where
 * `0 <= lb(a, b) <= pairErrorFn(a, b)` so Loop 1 (pre-clustering) and `recompute_partner`
 * skip dominated pairs without changing merge outcomes.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <limits>
#include <numeric>
#include <type_traits>
#include <utility>
#include <vector>

namespace vchar64 {

/**
 * @brief Default zero-cost lower-bound functor disabling branch-and-bound pruning.
 *
 * Guarantees bit-exact zero-overhead execution for call sites whose `PairErrorFn`
 * is already trivial (such as 1bpp `uint64_t` Hamming popcount) or has no cheap
 * admissible lower bound.
 */
struct ZeroLowerBound {
    [[nodiscard]] constexpr double operator()(int, int) const noexcept
    {
        return 0.0;
    }
};

/**
 * @brief Reduces `weights.size()` weighted items to at most `targetCount` clusters.
 *
 * If item count exceeds `max(preClusterThreshold, targetCount)`, Loop 1 assigns the
 * lowest-weight tail items to the heaviest seeds. Loop 2 then repeatedly merges the
 * minimum weighted-error pair (`min(weight_a, weight_b) * pairErrorFn(a, b)`) using
 * a cached nearest-neighbor table until at most `targetCount` clusters remain.
 *
 * Loop 1 applies unweighted lower-bound pruning against `best_err`.
 * `recompute_partner` applies weighted lower-bound pruning against `min_cost`.
 * The post-merge neighbor-update loop never prunes so nearest-neighbor invalidation
 * stays exact.
 *
 * @param weights In/out non-negative item weights, summed in place as clusters merge.
 * @param preClusterThreshold Maximum seed count kept before pre-clustering tail items.
 * @param targetCount Desired survivor budget, clamped to at least `1`.
 * @param pairErrorFn Symmetric non-negative error metric `(int lhs, int rhs) -> double`.
 * @param outSurvivors Cleared and filled with surviving original item indices.
 * @param lowerBoundFn Optional admissible lower bound satisfying `0 <= lb(a, b) <= pairErrorFn(a, b)`.
 * @return Vector mapping each original item `[0..weights.size() - 1]` to its survivor slot `[0..outSurvivors.size() - 1]`.
 */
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
    const int orig_count = static_cast<int>(weights.size());
    std::vector<int> orig_to_seed(static_cast<size_t>(orig_count), 0);
    std::vector<int> active_indices;

    const auto eval_pair_error = [&](int lhs, int rhs, double cutoff) -> double {
        if constexpr (std::is_invocable_r_v<double, PairErrorFn&, int, int, double>) {
            return pairErrorFn(lhs, rhs, cutoff);
        } else {
            return pairErrorFn(lhs, rhs);
        }
    };

    const int effective_pre_cluster = std::max(preClusterThreshold, clamped_target);
    if (orig_count > effective_pre_cluster) {
        std::vector<int> by_weight(static_cast<size_t>(orig_count));
        std::iota(by_weight.begin(), by_weight.end(), 0);
        std::stable_sort(by_weight.begin(), by_weight.end(), [&](int lhs, int rhs) {
            return weights[static_cast<size_t>(lhs)] > weights[static_cast<size_t>(rhs)];
        });

        active_indices.assign(by_weight.begin(), by_weight.begin() + effective_pre_cluster);
        for (int pos = 0; pos < effective_pre_cluster; ++pos) {
            orig_to_seed[static_cast<size_t>(active_indices[static_cast<size_t>(pos)])] = pos;
        }

        // Loop 1: Assign each tail item to its lowest-error seed using unweighted pruning.
        // Start with `best_seed_pos = -1` so the first seed always evaluates exact error.
        for (int pos = effective_pre_cluster; pos < orig_count; ++pos) {
            const int tail_item = by_weight[static_cast<size_t>(pos)];
            int best_seed_pos = -1;
            double best_err = std::numeric_limits<double>::max();
            for (int seed_pos = 0; seed_pos < effective_pre_cluster; ++seed_pos) {
                const int seed_item = active_indices[static_cast<size_t>(seed_pos)];
                if (best_seed_pos >= 0
                    && static_cast<double>(lowerBoundFn(tail_item, seed_item)) >= best_err) {
                    continue;
                }
                const double cutoff = (best_seed_pos >= 0) ? best_err : std::numeric_limits<double>::max();
                const double err = eval_pair_error(tail_item, seed_item, cutoff);
                if (best_seed_pos < 0 || err < best_err) {
                    best_err = err;
                    best_seed_pos = seed_pos;
                }
            }
            orig_to_seed[static_cast<size_t>(tail_item)] = best_seed_pos;
            weights[static_cast<size_t>(active_indices[static_cast<size_t>(best_seed_pos)])]
                += weights[static_cast<size_t>(tail_item)];
        }
    } else {
        active_indices.resize(static_cast<size_t>(orig_count));
        std::iota(active_indices.begin(), active_indices.end(), 0);
        std::iota(orig_to_seed.begin(), orig_to_seed.end(), 0);
    }

    const int cluster_count = static_cast<int>(active_indices.size());
    std::vector<bool> alive(static_cast<size_t>(cluster_count), true);
    std::vector<int> parent(static_cast<size_t>(cluster_count));
    std::iota(parent.begin(), parent.end(), 0);

    const auto pair_cost = [&](int cluster_a, int cluster_b) -> double {
        const int item_a = active_indices[static_cast<size_t>(cluster_a)];
        const int item_b = active_indices[static_cast<size_t>(cluster_b)];
        const int min_weight = std::min(weights[static_cast<size_t>(item_a)], weights[static_cast<size_t>(item_b)]);
        return static_cast<double>(min_weight)
            * eval_pair_error(item_a, item_b, std::numeric_limits<double>::max());
    };

    std::vector<int> best_partner(static_cast<size_t>(cluster_count), -1);
    std::vector<double> best_cost(static_cast<size_t>(cluster_count), std::numeric_limits<double>::max());

    // Recompute the lowest weighted-cost partner for `cluster_index` with sound pruning.
    const auto recompute_partner = [&](int cluster_index) {
        const int item_a = active_indices[static_cast<size_t>(cluster_index)];
        const int weight_a = weights[static_cast<size_t>(item_a)];
        int partner = -1;
        double min_cost = std::numeric_limits<double>::max();
        for (int other = 0; other < cluster_count; ++other) {
            if (other == cluster_index || !alive[static_cast<size_t>(other)]) {
                continue;
            }
            const int item_b = active_indices[static_cast<size_t>(other)];
            const int min_weight = std::min(weight_a, weights[static_cast<size_t>(item_b)]);
            if (partner >= 0
                && (static_cast<double>(min_weight) * static_cast<double>(lowerBoundFn(item_a, item_b))) >= min_cost) {
                continue;
            }
            const double err_cutoff = (partner >= 0 && min_weight > 0)
                ? (min_cost / static_cast<double>(min_weight))
                : std::numeric_limits<double>::max();
            const double cost = static_cast<double>(min_weight) * eval_pair_error(item_a, item_b, err_cutoff);
            if (partner < 0 || cost < min_cost) {
                min_cost = cost;
                partner = other;
            }
        }
        best_partner[static_cast<size_t>(cluster_index)] = partner;
        best_cost[static_cast<size_t>(cluster_index)] = min_cost;
    };

    int alive_count = cluster_count;
    if (alive_count > clamped_target) {
        for (int cluster_index = 0; cluster_index < cluster_count; ++cluster_index) {
            recompute_partner(cluster_index);
        }
    }

    while (alive_count > clamped_target) {
        int best_u = -1;
        double min_global = std::numeric_limits<double>::max();
        for (int cluster_index = 0; cluster_index < cluster_count; ++cluster_index) {
            if (!alive[static_cast<size_t>(cluster_index)]) {
                continue;
            }
            if (best_cost[static_cast<size_t>(cluster_index)] < min_global) {
                min_global = best_cost[static_cast<size_t>(cluster_index)];
                best_u = cluster_index;
            }
        }
        if (best_u < 0) {
            break;
        }
        int best_v = best_partner[static_cast<size_t>(best_u)];
        if (best_v < 0 || !alive[static_cast<size_t>(best_v)]) {
            recompute_partner(best_u);
            continue;
        }

        const int weight_u = weights[static_cast<size_t>(active_indices[static_cast<size_t>(best_u)])];
        const int weight_v = weights[static_cast<size_t>(active_indices[static_cast<size_t>(best_v)])];
        if (weight_u < weight_v) {
            std::swap(best_u, best_v);
        }

        alive[static_cast<size_t>(best_v)] = false;
        --alive_count;
        weights[static_cast<size_t>(active_indices[static_cast<size_t>(best_u)])]
            += weights[static_cast<size_t>(active_indices[static_cast<size_t>(best_v)])];
        parent[static_cast<size_t>(best_v)] = best_u;

        best_partner[static_cast<size_t>(best_u)] = -1;
        best_cost[static_cast<size_t>(best_u)] = std::numeric_limits<double>::max();

        // Post-merge update loop: never prune here. Exact `new_cost` is required to detect
        // when `prev_partner == best_u && new_cost > best_cost[other]` invalidates a cached neighbor.
        for (int other = 0; other < cluster_count; ++other) {
            if (other == best_u || !alive[static_cast<size_t>(other)]) {
                continue;
            }
            const double new_cost = pair_cost(best_u, other);
            if (new_cost < best_cost[static_cast<size_t>(best_u)]) {
                best_cost[static_cast<size_t>(best_u)] = new_cost;
                best_partner[static_cast<size_t>(best_u)] = other;
            }
            const int prev_partner = best_partner[static_cast<size_t>(other)];
            if (prev_partner == best_v || (prev_partner == best_u && new_cost > best_cost[static_cast<size_t>(other)])) {
                recompute_partner(other);
            } else if (new_cost < best_cost[static_cast<size_t>(other)]) {
                best_partner[static_cast<size_t>(other)] = best_u;
                best_cost[static_cast<size_t>(other)] = new_cost;
            }
        }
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

    const auto find_root = [&](int cluster_index) {
        int cur = cluster_index;
        while (parent[static_cast<size_t>(cur)] != cur) {
            cur = parent[static_cast<size_t>(cur)];
        }
        return cur;
    };

    std::vector<int> orig_to_final(static_cast<size_t>(orig_count), 0);
    for (int item_index = 0; item_index < orig_count; ++item_index) {
        const int root = find_root(orig_to_seed[static_cast<size_t>(item_index)]);
        orig_to_final[static_cast<size_t>(item_index)] = cluster_to_final[static_cast<size_t>(root)];
    }
    return orig_to_final;
}

} // namespace vchar64
