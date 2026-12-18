// SPDX-License-Identifier: MIT
// PNG scanline filters.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "png/image.hpp"

namespace zr {
class ThreadPool;
}

namespace zr::png {

enum class FilterStrategy : uint8_t {
    None,     // filter type 0 on every row
    Sub,      // 1
    Up,       // 2
    Average,  // 3
    Paeth,    // 4
    MinSum,   // per row, the filter with the smallest sum of |signed bytes|
    Entropy,  // per row, the filter whose bytes have the lowest entropy
    // Per row, the filter that compresses best after the rows chosen so far
    // (measured with a fast compressor over a sliding window).
    Incremental,
    // The filter types given by the caller (those of the input file).
    Original,
};

// The strategies that need no input from the caller.
inline constexpr FilterStrategy kAllStrategies[] = {
    FilterStrategy::None,    FilterStrategy::Sub,    FilterStrategy::Up,
    FilterStrategy::Average, FilterStrategy::Paeth,  FilterStrategy::MinSum,
    FilterStrategy::Entropy, FilterStrategy::Incremental};

std::string_view strategy_name(FilterStrategy s);

// Filters every row of `image` (non-interlaced) with the strategy: the result
// is the data to compress (each row prefixed with its filter type). Original
// takes the filter type of every row from `row_types` (MinSum is used if it
// does not have one valid type per row).
// Incremental runs in parallel on `pool` if given.
std::vector<uint8_t> filter_image(const Image& image, FilterStrategy strategy,
                                  std::span<const uint8_t> row_types = {},
                                  ThreadPool* pool = nullptr);

// Reverses filtering of `rows` rows of `row_bytes` bytes each (input rows are
// prefixed with their filter type). False on an invalid filter type or if
// `filtered` is too short.
bool unfilter_rows(std::span<const uint8_t> filtered, size_t row_bytes, uint32_t rows,
                   unsigned bpp, uint8_t* out);

}  // namespace zr::png
