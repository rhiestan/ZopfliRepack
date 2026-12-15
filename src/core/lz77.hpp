// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstdint>
#include <span>

#include "core/deflate_tables.hpp"

namespace zr {

// One LZ77 symbol: a literal byte (dist == 0, litlen = byte value) or a back
// reference (dist = 1..32768, litlen = match length 3..258).
struct Token {
    uint16_t litlen;
    uint16_t dist;

    [[nodiscard]] constexpr bool is_literal() const { return dist == 0; }
    // Number of input bytes this token reproduces.
    [[nodiscard]] constexpr unsigned span_length() const { return is_literal() ? 1u : litlen; }

    static constexpr Token literal(uint8_t byte) { return {byte, 0}; }
    static constexpr Token match(unsigned length, unsigned distance) {
        return {static_cast<uint16_t>(length), static_cast<uint16_t>(distance)};
    }
};
// dist 32768 does not fit int16 but does fit uint16.
static_assert(deflate::kWindowSize <= 0xFFFF + 1);

// Symbol frequencies of a token sequence. The end-of-block symbol is counted once.
struct SymbolCounts {
    std::array<uint64_t, deflate::kNumLitLenSymbols> litlen{};
    std::array<uint64_t, deflate::kNumDistSymbols> dist{};
    uint64_t extra_bits = 0;  // total length + distance extra bits

    void add(Token t) {
        if (t.is_literal()) {
            ++litlen[t.litlen];
        } else {
            ++litlen[deflate::length_symbol(t.litlen)];
            ++dist[deflate::dist_symbol(t.dist)];
            extra_bits += deflate::length_extra_bits(t.litlen) + deflate::dist_extra_bits(t.dist);
        }
    }

    static SymbolCounts of(std::span<const Token> tokens) {
        SymbolCounts c;
        for (Token t : tokens) c.add(t);
        c.litlen[deflate::kEndOfBlock] = 1;
        return c;
    }
};

}  // namespace zr
