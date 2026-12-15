// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <span>

namespace zr {

// Computes Huffman code lengths that minimise sum(freq[i] * length[i]) subject to
// length[i] <= max_bits (package-merge algorithm).
//
// Symbols with frequency 0 get length 0. If only one symbol is used, a second
// symbol also gets length 1 so that the code is complete, which every decoder accepts.
// Requires 2^max_bits >= number of used symbols and lengths.size() == freqs.size() >= 2.
void build_code_lengths(std::span<const uint64_t> freqs, unsigned max_bits,
                        std::span<uint8_t> lengths);

// Assigns canonical codes (RFC 1951 3.2.2) to the given lengths. The codes are
// returned bit-reversed, ready for an LSB-first bit writer.
void build_canonical_codes(std::span<const uint8_t> lengths, std::span<uint16_t> codes);

}  // namespace zr
