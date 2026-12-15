// SPDX-License-Identifier: MIT
// Public interface of the ZopfliRepack compression engine.
#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace zr {

struct DeflateOptions {
    // Optimisation passes per block; more passes give smaller output, slower.
    unsigned iterations = 15;
    // Worker threads; 0 means one per hardware thread.
    unsigned threads = 0;
};

// Compresses `input` into a raw DEFLATE stream (RFC 1951).
std::vector<uint8_t> deflate_compress(std::span<const uint8_t> input,
                                      const DeflateOptions& options = {});

// Compresses `input` into a zlib stream (RFC 1950), as used by PNG.
std::vector<uint8_t> zlib_compress(std::span<const uint8_t> input,
                                   const DeflateOptions& options = {});

}  // namespace zr
