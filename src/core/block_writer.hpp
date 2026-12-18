// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "core/bit_writer.hpp"
#include "core/deflate_tables.hpp"
#include "core/lz77.hpp"

namespace zr {

enum class BlockType : uint8_t { Stored = 0, Fixed = 1, Dynamic = 2 };

// One run-length coded item of the code length sequence of a dynamic block header.
struct CodeLengthItem {
    uint8_t symbol;  // 0..18
    uint8_t extra;   // value of the extra bits for symbols 16, 17, 18
};

// The Huffman codes and the encoded header of a dynamic block.
struct DynamicHeader {
    std::array<uint8_t, deflate::kNumLitLenSymbols> litlen_lengths{};
    std::array<uint8_t, deflate::kNumDistSymbols> dist_lengths{};
    std::array<uint8_t, deflate::kNumCodeLengthSymbols> codelen_lengths{};
    std::vector<CodeLengthItem> items;
    unsigned hlit = 257;  // number of literal/length codes sent
    unsigned hdist = 1;   // number of distance codes sent
    unsigned hclen = 4;   // number of code length codes sent
    uint64_t header_bits = 0;  // bits after the 3-bit block header, up to the first data symbol
};

// Builds code lengths for the given counts and the cheapest header encoding for them.
DynamicHeader build_dynamic_header(const SymbolCounts& counts);

// Size in bits of the payload (symbols, extra bits and end of block) under the given code.
uint64_t data_bits(const SymbolCounts& counts, std::span<const uint8_t> litlen_lengths,
                   std::span<const uint8_t> dist_lengths);

uint64_t fixed_block_bits(const SymbolCounts& counts);    // including the 3-bit header
uint64_t dynamic_block_bits(const SymbolCounts& counts);  // including the 3-bit header
// Close upper bound of dynamic_block_bits, much faster (plain code, quick
// header encoding). For searches; decide on exact sizes.
uint64_t dynamic_block_bits_estimate(const SymbolCounts& counts);
// Never more than dynamic_block_bits, and cheap: the smallest possible header
// plus the entropy of the symbols. Lets small blocks skip the code search
// when a fixed or stored block is smaller anyway.
uint64_t dynamic_block_bits_lower_bound(const SymbolCounts& counts);
// min(fixed, dynamic, stored) for a block starting at `bit_pos`, with
// `quick` using dynamic_block_bits_estimate for the dynamic size.
uint64_t smallest_block_bits(const SymbolCounts& counts, uint64_t bit_pos, size_t bytes,
                             bool quick = false);
// Bits of `size` bytes as stored blocks starting at bit position `bit_pos`.
uint64_t stored_block_bits(uint64_t bit_pos, size_t size);

// Writes `tokens`, which reproduce `bytes`, as one block of the cheapest type
// (stored data may need several stored blocks). Returns the type chosen.
BlockType write_block(BitWriter& out, std::span<const Token> tokens,
                      std::span<const uint8_t> bytes, bool final);

// Writes the block with a given type.
void write_block_as(BlockType type, BitWriter& out, std::span<const Token> tokens,
                    std::span<const uint8_t> bytes, bool final);

}  // namespace zr
