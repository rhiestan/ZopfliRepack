// SPDX-License-Identifier: MIT
// Symbol costs for optimal parsing, in fixed point.
//
// All costs are integers in units of 1/4096 bit. Integer arithmetic makes every
// decision exactly reproducible on any compiler, OS and SIMD target, so the
// compressed output never depends on the machine it was made on.
#pragma once

#include <array>
#include <cstdint>
#include <limits>

#include "core/deflate_tables.hpp"
#include "core/lz77.hpp"

namespace zr {

inline constexpr int kCostShift = 12;
inline constexpr int32_t kCostOneBit = int32_t{1} << kCostShift;
inline constexpr int32_t kCostInfinity = std::numeric_limits<int32_t>::max() / 2;

// log2(x) in 1/4096 bit units, x >= 1. Pure integer computation.
int32_t log2_fixed(uint64_t x);

// x * log2(x) in 1/4096 bit units (0 for x == 0).
int64_t xlog2x_fixed(uint64_t x);

struct CostModel {
    // Padding lets SIMD code load a full vector starting at any length <= 258.
    static constexpr size_t kLengthTableSize = deflate::kMaxMatch + 1 + 64;

    std::array<int32_t, 256> literal{};
    // Cost of a match length 3..258: its symbol plus extra bits.
    std::array<int32_t, kLengthTableSize> length{};
    // Cost of a distance symbol plus its extra bits.
    std::array<int32_t, deflate::kNumUsableDistSymbols> dist{};

    [[nodiscard]] int32_t dist_cost(unsigned distance) const {
        return dist[deflate::dist_symbol(distance)];
    }
    [[nodiscard]] int64_t token_cost(Token t) const {
        return t.is_literal() ? literal[t.litlen] : int64_t{length[t.litlen]} + dist_cost(t.dist);
    }

    // Costs of the fixed Huffman code.
    static CostModel fixed();
    // Costs from symbol statistics: -log2(probability), with unused symbols
    // priced as if they had occurred half a time.
    static CostModel from_counts(const SymbolCounts& counts);
};

}  // namespace zr
