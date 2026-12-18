// SPDX-License-Identifier: MIT
// Fuzz target: PNG decoding and optimisation.
//
// Any input may be rejected, but a file that decodes must also optimise
// without error, and the result must decode to the same pixels.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>

#include "png/optimize.hpp"
#include "png/png_file.hpp"

namespace {

[[noreturn]] void fail(const char* what) {
    std::fprintf(stderr, "fuzz_png: %s\n", what);
    std::abort();
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    const std::span<const uint8_t> file(data, size);
    zr::png::DecodedPng png;
    if (!zr::png::decode_png(file, png).empty()) return 0;
    // Optimising is far slower than decoding: keep the images small.
    if (png.image.pixels.size() > (size_t{1} << 16)) return 0;

    zr::png::OptimizeOptions options;
    options.deflate.iterations = 1;
    options.threads = 1;
    options.verify = true;  // decodes the result and compares every pixel
    const zr::png::OptimizeResult result = zr::png::optimize_png(file, options);
    if (!result.error.empty()) {
        std::fprintf(stderr, "error: %s\n", result.error.c_str());
        fail("a decodable file failed to optimise");
    }
    zr::png::DecodedPng again;
    if (!zr::png::decode_png(result.png, again).empty()) fail("the result does not decode");
    if (!zr::png::same_pixels(png.image, again.image)) fail("the result has different pixels");
    return 0;
}
