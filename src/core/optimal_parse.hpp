// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "core/cost_model.hpp"
#include "core/lz77.hpp"
#include "core/matches.hpp"

namespace zr {

// Buffers reused between parses to avoid reallocation.
struct ParseWorkspace {
    std::vector<int32_t> costs;
    std::vector<int32_t> choice;
};

// Finds the cheapest sequence of literals and matches (from `matches`) that
// reproduces input[begin, end) under `model` (shortest path over positions).
// Appends the tokens to `out` and returns their total cost in 1/4096 bits.
int64_t optimal_parse(std::span<const uint8_t> input, size_t begin, size_t end,
                      const MatchTable& matches, const CostModel& model, ParseWorkspace& ws,
                      std::vector<Token>& out);

}  // namespace zr
