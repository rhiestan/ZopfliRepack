// SPDX-License-Identifier: MIT
// Choosing where one DEFLATE block ends and the next begins.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "core/lz77.hpp"

namespace zr {

// Exact size in bits of the tokens as one block of the cheapest type
// (stored blocks assumed to start byte aligned).
uint64_t block_bits(std::span<const Token> tokens);

// Partitions `tokens` into blocks by an entropy-based size estimate. Returns the
// end index of each block (the last one is tokens.size()); empty input gives {}.
std::vector<size_t> segment_blocks(std::span<const Token> tokens);

// Merges adjacent blocks while that reduces the exact encoded size.
void merge_blocks(std::span<const Token> tokens, std::vector<size_t>& block_ends);

// segment_blocks followed by merge_blocks.
std::vector<size_t> split_blocks(std::span<const Token> tokens);

// Total exact size of tokens split at the given block ends.
uint64_t split_bits(std::span<const Token> tokens, std::span<const size_t> block_ends);

}  // namespace zr
