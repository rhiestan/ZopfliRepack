// SPDX-License-Identifier: MIT
// Constants and symbol tables of the DEFLATE format (RFC 1951).
#pragma once

#include <array>
#include <bit>
#include <cstdint>

namespace zr::deflate {

inline constexpr unsigned kMinMatch = 3;
inline constexpr unsigned kMaxMatch = 258;
inline constexpr unsigned kWindowSize = 32768;

inline constexpr unsigned kNumLitLenSymbols = 288;  // 286 usable, 2 reserved
inline constexpr unsigned kNumDistSymbols = 32;     // 30 usable, 2 reserved
inline constexpr unsigned kNumUsableLitLenSymbols = 286;
inline constexpr unsigned kNumUsableDistSymbols = 30;
inline constexpr unsigned kEndOfBlock = 256;
inline constexpr unsigned kFirstLengthSymbol = 257;

inline constexpr unsigned kNumCodeLengthSymbols = 19;
inline constexpr unsigned kMaxCodeBits = 15;
inline constexpr unsigned kMaxCodeLengthCodeBits = 7;
inline constexpr unsigned kMaxStoredBlockSize = 65535;

inline constexpr std::array<uint16_t, 29> kLengthBase = {
    3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
    31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
inline constexpr std::array<uint8_t, 29> kLengthExtraBits = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};

inline constexpr std::array<uint16_t, 30> kDistBase = {
    1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
    193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
inline constexpr std::array<uint8_t, 30> kDistExtraBits = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

// Order in which code length code lengths are transmitted.
inline constexpr std::array<uint8_t, 19> kCodeLengthOrder = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

namespace detail {
constexpr std::array<uint8_t, kMaxMatch + 1> make_length_index_table() {
    std::array<uint8_t, kMaxMatch + 1> table{};
    for (unsigned index = 0; index < 28; ++index) {
        const unsigned first = kLengthBase[index];
        const unsigned count = 1u << kLengthExtraBits[index];
        for (unsigned len = first; len < first + count && len < kMaxMatch; ++len) {
            table[len] = static_cast<uint8_t>(index);
        }
    }
    table[kMaxMatch] = 28;  // 258 has its own symbol (285) without extra bits.
    return table;
}
inline constexpr auto kLengthIndex = make_length_index_table();
}  // namespace detail

// Index 0..28 of a match length 3..258 into kLengthBase; the symbol is 257 + index.
constexpr unsigned length_index(unsigned length) { return detail::kLengthIndex[length]; }
constexpr unsigned length_symbol(unsigned length) { return kFirstLengthSymbol + length_index(length); }

// Distance symbol 0..29 of a distance 1..32768.
constexpr unsigned dist_symbol(unsigned distance) {
    const unsigned x = distance - 1;
    if (x < 4) return x;
    const unsigned log2 = static_cast<unsigned>(std::bit_width(x)) - 1;
    return 2 * log2 + ((x >> (log2 - 1)) & 1u);
}

constexpr unsigned length_extra_bits(unsigned length) {
    return kLengthExtraBits[length_index(length)];
}
constexpr unsigned dist_extra_bits(unsigned distance) {
    return kDistExtraBits[dist_symbol(distance)];
}

// Code lengths of the fixed Huffman code (BTYPE=01).
constexpr unsigned fixed_litlen_bits(unsigned symbol) {
    if (symbol < 144) return 8;
    if (symbol < 256) return 9;
    if (symbol < 280) return 7;
    return 8;
}
inline constexpr unsigned kFixedDistBits = 5;

}  // namespace zr::deflate
