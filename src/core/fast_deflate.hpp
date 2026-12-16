// SPDX-License-Identifier: MIT
// Fast DEFLATE compression for estimating sizes (not for output).
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

struct libdeflate_compressor;

namespace zr {

// A fast compressor (libdeflate) used to rank alternatives before the slow,
// optimal compression of the best one. Reusable; not thread-safe.
class FastDeflate {
public:
    explicit FastDeflate(int level);  // 1..12
    ~FastDeflate();
    FastDeflate(const FastDeflate&) = delete;
    FastDeflate& operator=(const FastDeflate&) = delete;

    // Size of `data` as a raw DEFLATE stream.
    size_t size(std::span<const uint8_t> data);

private:
    libdeflate_compressor* compressor_;
    std::vector<uint8_t> buffer_;
};

// Convenience: FastDeflate(level).size(data).
size_t fast_deflate_size(std::span<const uint8_t> data, int level);

}  // namespace zr
