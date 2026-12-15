// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

#include "core/deflate_tables.hpp"

namespace zr {

// Hash chains over 3-byte prefixes for the 32 KiB DEFLATE window. Positions are
// absolute offsets into the input; -1 means "none".
class HashChain {
public:
    static constexpr unsigned kHashBits = 15;
    static constexpr uint32_t kWindowMask = deflate::kWindowSize - 1;

    HashChain() : head_(size_t{1} << kHashBits, -1), prev_(deflate::kWindowSize, -1) {}

    static uint32_t hash(const uint8_t* p) {
        const uint32_t v = uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16);
        return (v * 0x9E3779B1u) >> (32 - kHashBits);
    }

    // Inserts position `pos`; data[pos..pos+2] must be readable.
    void insert(const uint8_t* data, int64_t pos) {
        const uint32_t h = hash(data + pos);
        prev_[static_cast<uint32_t>(pos) & kWindowMask] = head_[h];
        head_[h] = pos;
    }

    [[nodiscard]] int64_t head(uint32_t h) const { return head_[h]; }

    // Previous position with the same hash. Only valid while pos is inside the window.
    [[nodiscard]] int64_t prev(int64_t pos) const {
        return prev_[static_cast<uint32_t>(pos) & kWindowMask];
    }

private:
    std::vector<int64_t> head_;
    std::vector<int64_t> prev_;
};

}  // namespace zr
