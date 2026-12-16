// SPDX-License-Identifier: MIT
// PNG files: chunk structure, decoding and assembling.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "png/image.hpp"

namespace zr::png {

struct Chunk {
    std::array<char, 4> type;
    std::vector<uint8_t> data;
    [[nodiscard]] bool is(const char* t) const {
        return type[0] == t[0] && type[1] == t[1] && type[2] == t[2] && type[3] == t[3];
    }
};

// Everything in a PNG file besides the pixels.
struct Metadata {
    uint8_t interlace = 0;
    // Ancillary chunks before the image data, in file order, except tRNS,
    // bKGD and hIST (which depend on the pixel format and are kept apart).
    std::vector<Chunk> before;
    std::vector<Chunk> after;  // ancillary chunks after the image data
    std::optional<std::vector<uint8_t>> bkgd;  // bKGD contents, original format
    std::optional<std::vector<uint8_t>> hist;  // hIST contents
    // Suggested palette (PLTE) of a truecolour image.
    std::vector<std::array<uint8_t, 3>> suggested_palette;

    // Chunks whose meaning depends on the pixel format (sBIT, hIST), or on
    // whether the image is gray or colour (iCCP, cICP).
    [[nodiscard]] bool has(const char* type) const;
};

struct DecodedPng {
    Image image;  // never interlaced
    Metadata meta;
    // Filter type of every row in the file (empty if it was interlaced).
    std::vector<uint8_t> row_filters;
};

// Decodes a PNG file. Returns an empty string on success, else the problem.
std::string decode_png(std::span<const uint8_t> file, DecodedPng& out);

// Inflates and unfilters (and de-interlaces) image data into `image`, whose
// header fields are already set. Returns an empty string on success. If
// `row_filters` is given and the data is not interlaced, it receives the filter
// type of every row.
std::string decode_pixels(std::span<const uint8_t> zlib_data, uint8_t interlace, Image& image,
                          std::vector<uint8_t>* row_filters = nullptr);

// Assembles a PNG file for `image` (non-interlaced) with the given zlib
// stream of filtered image data. `bkgd` is the bKGD contents in the image's
// format, if any.
std::vector<uint8_t> assemble_png(const Image& image, const Metadata& meta,
                                  const std::optional<std::vector<uint8_t>>& bkgd,
                                  std::span<const uint8_t> zlib_data);

}  // namespace zr::png
