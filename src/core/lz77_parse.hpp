// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/lz77.hpp"

namespace zr {

struct LazyParseParams {
    unsigned max_chain = 1024;  // hash chain candidates examined per position
    unsigned nice_length = 258; // stop searching once a match this long is found
};

// Length of the common prefix of a and b, at most max_len (<= 258). Reads at most
// max_len bytes from each. Dispatched to the best SIMD implementation for this CPU.
size_t match_length(const uint8_t* a, const uint8_t* b, size_t max_len);

// Baseline LZ77 parse: hash chains with one-step lazy matching. Appends tokens
// covering all of data[0, size) to `out`.
void parse_lazy(const uint8_t* data, size_t size, const LazyParseParams& params,
                std::vector<Token>& out);

}  // namespace zr
