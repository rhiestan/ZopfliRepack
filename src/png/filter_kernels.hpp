// SPDX-License-Identifier: MIT
// SIMD kernels of PNG filtering (Highway, best target chosen at run time).
#pragma once

#include <cstddef>
#include <cstdint>

namespace zr::png {

// Filters one row of `n` bytes with filter `type` (0..4) into `out`. `prev`
// is the unfiltered row above (all zeros for the first row); `bpp` the
// distance in bytes to the left neighbour.
void filter_row(unsigned type, const uint8_t* cur, const uint8_t* prev, size_t n, unsigned bpp,
                uint8_t* out);

// Sum of the bytes' magnitudes taken as signed values (the MinSum heuristic).
uint64_t abs_sum(const uint8_t* p, size_t n);

}  // namespace zr::png
