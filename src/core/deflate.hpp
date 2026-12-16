// SPDX-License-Identifier: MIT
// Public interface of the ZopfliRepack compression engine.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace zr {

class ThreadPool;

struct DeflateOptions {
    // Optimisation passes per block; more passes give smaller output, slower.
    unsigned iterations = 15;
    // Worker threads; 0 means one per hardware thread. Ignored with `pool`.
    unsigned threads = 0;
    // Pool to run on, shared with the caller's other work (optional). The
    // output is the same for any number of threads.
    ThreadPool* pool = nullptr;

    // Tuning. The input is compressed in independent chunks of this size (each
    // still referencing the 32 KiB before it); smaller chunks use less memory.
    size_t chunk_size = size_t{1} << 20;
    // Match finder search depth.
    unsigned match_depth = 512;
};

// Compresses `input` into a raw DEFLATE stream (RFC 1951).
std::vector<uint8_t> deflate_compress(std::span<const uint8_t> input,
                                      const DeflateOptions& options = {});

// Compresses `input` into a zlib stream (RFC 1950), as used by PNG.
std::vector<uint8_t> zlib_compress(std::span<const uint8_t> input,
                                   const DeflateOptions& options = {});

}  // namespace zr
