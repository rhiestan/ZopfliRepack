// SPDX-License-Identifier: MIT
// Lossless PNG optimisation: pixel format reduction, filter choice and
// optimal DEFLATE compression.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "core/deflate.hpp"

namespace zr::png {

struct OptimizeOptions {
    DeflateOptions deflate;
    unsigned threads = 0;  // 0: one per hardware thread; ignored with `pool`
    ThreadPool* pool = nullptr;  // pool shared with the caller (optional)
    bool verify = true;    // decode the result and compare every pixel
    // Candidates (format x filter strategy) are ranked with a fast compressor;
    // the best ones, up to this many and within `finalist_margin` of the
    // best estimate, get the full optimal compression.
    unsigned max_finalists = 3;
    double finalist_margin = 0.03;
};

struct OptimizeResult {
    std::string error;          // empty on success
    std::vector<uint8_t> png;   // the new file
    std::string description;    // chosen format and filter, e.g. "palette 4-bit, none"
};

// Optimises a PNG file. The pixels (at full precision, including
// transparency) and all metadata are kept; the result is never interlaced.
OptimizeResult optimize_png(std::span<const uint8_t> file, const OptimizeOptions& options);

}  // namespace zr::png
