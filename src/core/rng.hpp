// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

namespace zr {

// xorshift64*: tiny, fast and identical on every platform, so randomised
// search decisions are reproducible.
class Rng {
public:
    explicit Rng(uint64_t seed) : state_(seed ? seed : 0x9E3779B97F4A7C15ull) {}

    uint64_t next() {
        state_ ^= state_ >> 12;
        state_ ^= state_ << 25;
        state_ ^= state_ >> 27;
        return state_ * 0x2545F4914F6CDD1Dull;
    }
    // Uniform-ish value in [0, n).
    uint32_t below(uint32_t n) { return static_cast<uint32_t>((next() >> 32) % n); }

private:
    uint64_t state_;
};

}  // namespace zr
