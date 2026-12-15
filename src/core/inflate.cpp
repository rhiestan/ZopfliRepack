// SPDX-License-Identifier: MIT
#include "core/inflate.hpp"

#include <algorithm>
#include <memory>

#include <libdeflate.h>

namespace zr {

namespace {

struct DecompressorDeleter {
    void operator()(libdeflate_decompressor* d) const { libdeflate_free_decompressor(d); }
};

enum class Format { Raw, Zlib };

std::optional<std::vector<uint8_t>> inflate(Format format, std::span<const uint8_t> compressed,
                                            size_t size) {
    std::unique_ptr<libdeflate_decompressor, DecompressorDeleter> d(
        libdeflate_alloc_decompressor());
    if (!d) return std::nullopt;

    std::vector<uint8_t> out(size);
    size_t consumed = 0;
    const libdeflate_result r =
        format == Format::Raw
            ? libdeflate_deflate_decompress_ex(d.get(), compressed.data(), compressed.size(),
                                               out.data(), out.size(), &consumed, nullptr)
            : libdeflate_zlib_decompress_ex(d.get(), compressed.data(), compressed.size(),
                                            out.data(), out.size(), &consumed, nullptr);
    // With a null actual_out pointer libdeflate fails unless exactly `size`
    // bytes are produced.
    if (r != LIBDEFLATE_SUCCESS || consumed != compressed.size()) return std::nullopt;
    return out;
}

}  // namespace

std::optional<std::vector<uint8_t>> inflate_raw(std::span<const uint8_t> compressed,
                                                size_t size) {
    return inflate(Format::Raw, compressed, size);
}

std::optional<std::vector<uint8_t>> inflate_zlib(std::span<const uint8_t> compressed,
                                                 size_t size) {
    return inflate(Format::Zlib, compressed, size);
}

bool verify_deflate(std::span<const uint8_t> compressed, std::span<const uint8_t> original) {
    const auto out = inflate_raw(compressed, original.size());
    return out && std::equal(out->begin(), out->end(), original.begin(), original.end());
}

bool verify_zlib(std::span<const uint8_t> compressed, std::span<const uint8_t> original) {
    const auto out = inflate_zlib(compressed, original.size());
    return out && std::equal(out->begin(), out->end(), original.begin(), original.end());
}

}  // namespace zr
