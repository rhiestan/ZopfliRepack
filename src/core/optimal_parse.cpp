// SPDX-License-Identifier: MIT
//
// Shortest-path parsing. Compiled once per SIMD target by Highway.
//
// costs[j] is the cheapest way found so far to produce the first j bytes.
// Positions are processed in order; from position j a literal reaches j+1 and
// every match (length L, distance D) reaches j+3 .. j+L. All lengths of one
// match share the distance cost, so relaxing them is a vector add of a constant
// to the length cost table followed by a masked minimum, which is what SIMD is
// good at. Costs are integers, so all targets make identical decisions.

#include "core/optimal_parse.hpp"

#include <algorithm>
#include <cassert>

#include "core/deflate_tables.hpp"

#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "core/optimal_parse.cpp"
#include "hwy/foreach_target.h"  // IWYU pragma: keep
#include "hwy/highway.h"

HWY_BEFORE_NAMESPACE();
namespace zr {
namespace HWY_NAMESPACE {
namespace hn = hwy::HWY_NAMESPACE;

// For k in [lo, hi]: if base + len_cost[k] < costs[k], store it and choice[k] = k.
// Arrays must be readable and writable a full vector beyond hi; lanes outside
// [lo, hi] are rewritten with their current values (cheaper than masked stores).
HWY_INLINE void RelaxRange(int32_t* HWY_RESTRICT costs, int32_t* HWY_RESTRICT choice,
                           const int32_t* HWY_RESTRICT len_cost, size_t lo, size_t hi,
                           int32_t base) {
    const hn::ScalableTag<int32_t> d;
    const size_t lanes = hn::Lanes(d);
    const auto vbase = hn::Set(d, base);
    for (size_t k = lo; k <= hi; k += lanes) {
        const auto in_range = hn::FirstN(d, hi + 1 - k);
        const auto candidate = hn::Add(vbase, hn::LoadU(d, len_cost + k));
        const auto current = hn::LoadU(d, costs + k);
        const auto better = hn::And(in_range, hn::Lt(candidate, current));
        hn::StoreU(hn::IfThenElse(better, candidate, current), d, costs + k);
        hn::StoreU(hn::IfThenElse(better, hn::Iota(d, static_cast<int32_t>(k)),
                                  hn::LoadU(d, choice + k)),
                   d, choice + k);
    }
}

int64_t OptimalParse(const uint8_t* input, size_t begin, size_t end, const MatchTable& matches,
                     const CostModel& model, ParseWorkspace& ws, std::vector<Token>& out) {
    using deflate::kMaxMatch;
    const size_t n = end - begin;
    // Room for vector loads past the last reachable position.
    const size_t padded = n + 1 + kMaxMatch + hn::MaxLanes(hn::ScalableTag<int32_t>());
    ws.costs.assign(padded, kCostInfinity);
    ws.choice.resize(padded);  // read (and rewritten unchanged) beyond reach by RelaxRange
    int32_t* costs = ws.costs.data();
    int32_t* choice = ws.choice.data();
    const uint8_t* data = input + begin;

    // Costs only grow along a path, so to keep them small we periodically
    // subtract the current cost from every position still in reach.
    constexpr size_t kRebaseInterval = 512;
    size_t next_rebase = kRebaseInterval;
    int64_t offset = 0;

    // Distance of the previous position's maximum-length match, 0 if none.
    unsigned run_dist = 0;

    costs[0] = 0;
    for (size_t j = 0; j < n; ++j) {
        if (j >= next_rebase) {
            const int32_t base = costs[j];
            offset += base;
            const size_t last = std::min(n, j + kMaxMatch);
            for (size_t t = j; t <= last; ++t) {
                if (costs[t] != kCostInfinity) costs[t] -= base;
            }
            next_rebase = j + kRebaseInterval;
        }
        const int32_t here = costs[j];
        assert(here != kCostInfinity);

        const int32_t lit = here + model.literal[data[j]];
        if (lit < costs[j + 1]) {
            costs[j + 1] = lit;
            choice[j + 1] = 1;
        }

        size_t covered = deflate::kMinMatch - 1;
        const size_t remaining = n - j;
        unsigned next_run_dist = 0;
        for (const Match& m : matches.at(begin + j)) {
            const size_t hi = std::min<size_t>(m.length, remaining);
            if (hi <= covered) break;
            const int32_t base = here + model.dist_cost(m.dist);
            if (hi == kMaxMatch) {
                next_run_dist = m.dist;
                if (m.dist == run_dist) {
                    // Inside a long repetition: the previous position already
                    // offered every shorter length of this same match, shifted
                    // by one byte. Only the full length is new. Skipping the
                    // rest turns O(258) work per position into O(1) in long
                    // runs at a negligible cost in compression.
                    const int32_t candidate = base + model.length[kMaxMatch];
                    if (candidate < costs[j + kMaxMatch]) {
                        costs[j + kMaxMatch] = candidate;
                        choice[j + kMaxMatch] = static_cast<int32_t>(kMaxMatch);
                    }
                    covered = hi;
                    continue;
                }
            }
            RelaxRange(costs + j, choice + j, model.length.data(), covered + 1, hi, base);
            covered = hi;
        }
        run_dist = next_run_dist;
    }

    // Walk back from the end along the chosen steps.
    const size_t first = out.size();
    for (size_t t = n; t > 0;) {
        const unsigned len = static_cast<unsigned>(choice[t]);
        t -= len;
        if (len == 1) {
            out.push_back(Token::literal(data[t]));
        } else {
            out.push_back(Token::match(len, matches.dist_for(begin + t, len)));
        }
    }
    std::reverse(out.begin() + static_cast<std::ptrdiff_t>(first), out.end());
    return offset + costs[n];
}

}  // namespace HWY_NAMESPACE
}  // namespace zr
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace zr {

HWY_EXPORT(OptimalParse);

int64_t optimal_parse(std::span<const uint8_t> input, size_t begin, size_t end,
                      const MatchTable& matches, const CostModel& model, ParseWorkspace& ws,
                      std::vector<Token>& out) {
    assert(matches.begin() <= begin && end <= matches.end());
    return HWY_DYNAMIC_DISPATCH(OptimalParse)(input.data(), begin, end, matches, model, ws, out);
}

}  // namespace zr
#endif  // HWY_ONCE
