// SPDX-License-Identifier: MIT
#pragma once

#include <cassert>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace zr {

// Appends bits least-significant-bit first, as DEFLATE requires.
class BitWriter {
public:
    BitWriter() = default;
    explicit BitWriter(std::vector<uint8_t> prefix) : bytes_(std::move(prefix)) {}

    // Appends the low `count` bits of `value` (count <= 32).
    void put_bits(uint32_t value, unsigned count) {
        assert(count <= 32);
        assert(count == 32 || (value >> count) == 0);
        acc_ |= static_cast<uint64_t>(value) << pending_;
        pending_ += count;
        if (pending_ >= 32) {
            for (int i = 0; i < 4; ++i) {
                bytes_.push_back(static_cast<uint8_t>(acc_));
                acc_ >>= 8;
            }
            pending_ -= 32;
        }
    }

    // Pads with zero bits up to the next byte boundary.
    void align_to_byte() {
        pending_ = (pending_ + 7) & ~7u;
        flush_whole_bytes();
    }

    // Appends raw bytes; the writer must be byte aligned.
    void put_bytes(std::span<const uint8_t> data) {
        assert(pending_ % 8 == 0);
        flush_whole_bytes();
        bytes_.insert(bytes_.end(), data.begin(), data.end());
    }

    // Number of bits written so far.
    [[nodiscard]] uint64_t bit_size() const { return bytes_.size() * 8 + pending_; }

    // Pads to a whole byte and returns the output.
    [[nodiscard]] std::vector<uint8_t> finish() && {
        align_to_byte();
        return std::move(bytes_);
    }

private:
    void flush_whole_bytes() {
        while (pending_ >= 8) {
            bytes_.push_back(static_cast<uint8_t>(acc_));
            acc_ >>= 8;
            pending_ -= 8;
        }
    }

    std::vector<uint8_t> bytes_;
    uint64_t acc_ = 0;
    unsigned pending_ = 0;  // bits in acc_, always < 32 between calls
};

}  // namespace zr
