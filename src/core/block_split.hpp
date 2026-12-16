// SPDX-License-Identifier: MIT
// Choosing where one DEFLATE block ends and the next begins.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "core/lz77.hpp"

namespace zr {

class ThreadPool;

// Exact size in bits of the tokens as one block of the cheapest type
// (stored blocks assumed to start byte aligned).
uint64_t block_bits(std::span<const Token> tokens);

// Functions taking a pool run parts in parallel on it; their results do not
// depend on the number of threads.

// Partitions `tokens` into blocks by an entropy-based size estimate. Returns the
// end index of each block (the last one is tokens.size()); empty input gives {}.
std::vector<size_t> segment_blocks(std::span<const Token> tokens, ThreadPool* pool = nullptr);

// Merges adjacent blocks while that reduces the exact encoded size.
void merge_blocks(std::span<const Token> tokens, std::vector<size_t>& block_ends,
                  ThreadPool* pool = nullptr);

// Improves block ends on exact sizes: splits blocks, moves boundaries and
// merges again, each only where the total size goes down.
void refine_blocks(std::span<const Token> tokens, std::vector<size_t>& block_ends,
                   ThreadPool* pool = nullptr);

// segment_blocks, merge_blocks and refine_blocks.
std::vector<size_t> split_blocks(std::span<const Token> tokens, ThreadPool* pool = nullptr);

// Total exact size of tokens split at the given block ends.
uint64_t split_bits(std::span<const Token> tokens, std::span<const size_t> block_ends,
                    ThreadPool* pool = nullptr);

}  // namespace zr
