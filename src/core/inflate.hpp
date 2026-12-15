// SPDX-License-Identifier: MIT
// Decompression, used to verify output before it replaces the original.
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace zr {

// Decompresses a raw DEFLATE stream that must expand to exactly `size` bytes and
// must not be followed by trailing data. Returns nullopt on any error.
std::optional<std::vector<uint8_t>> inflate_raw(std::span<const uint8_t> compressed,
                                                size_t size);

// Same for a zlib stream (checks the Adler-32 trailer).
std::optional<std::vector<uint8_t>> inflate_zlib(std::span<const uint8_t> compressed,
                                                 size_t size);

// True if `compressed` is a raw DEFLATE stream that decompresses to `original`.
bool verify_deflate(std::span<const uint8_t> compressed, std::span<const uint8_t> original);

// True if `compressed` is a zlib stream that decompresses to `original`.
bool verify_zlib(std::span<const uint8_t> compressed, std::span<const uint8_t> original);

}  // namespace zr
