// SPDX-License-Identifier: MIT
// Fuzz target: the compression engine.
//
// The first byte picks engine options (small chunks and shallow match search
// reach code paths that large inputs would need otherwise); the rest is
// compressed as raw DEFLATE and as zlib, and must decompress to itself.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>

#include "core/deflate.hpp"
#include "core/inflate.hpp"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size == 0) return 0;
    const uint8_t sel = data[0];
    const std::span<const uint8_t> input(data + 1, size - 1);

    zr::DeflateOptions options;
    options.threads = 1;
    options.iterations = 1 + (sel & 1u);
    static constexpr size_t kChunks[4] = {size_t{1} << 20, 4096, 1000, 300};
    options.chunk_size = kChunks[(sel >> 1) & 3u];
    static constexpr unsigned kDepths[4] = {512, 64, 8, 1};
    options.match_depth = kDepths[(sel >> 3) & 3u];

    if (!zr::verify_deflate(zr::deflate_compress(input, options), input)) {
        std::fprintf(stderr, "fuzz_deflate: raw DEFLATE round trip failed\n");
        std::abort();
    }
    if ((sel & 0x20u) && !zr::verify_zlib(zr::zlib_compress(input, options), input)) {
        std::fprintf(stderr, "fuzz_deflate: zlib round trip failed\n");
        std::abort();
    }
    return 0;
}
