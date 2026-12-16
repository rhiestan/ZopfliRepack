// SPDX-License-Identifier: MIT
// A decoded PNG image in one of the PNG pixel formats, and lossless conversion
// between formats.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace zr::png {

enum ColorType : uint8_t {
    kGray = 0,
    kRgb = 2,
    kPalette = 3,
    kGrayAlpha = 4,
    kRgba = 6,
};

// True if the PNG specification allows this combination.
bool valid_format(uint8_t color_type, uint8_t bit_depth);

// A pixel at 16-bit precision. Every PNG format maps onto it exactly: a sample
// of depth d becomes v * 65535 / (2^d - 1).
struct Rgba16 {
    uint16_t r, g, b, a;
    friend bool operator==(const Rgba16&, const Rgba16&) = default;
};

struct Image {
    uint32_t width = 0;
    uint32_t height = 0;
    uint8_t color_type = kRgba;
    uint8_t bit_depth = 8;
    // Rows without filter bytes, each row_bytes() long, samples packed
    // big-endian as in PNG.
    std::vector<uint8_t> pixels;
    // Palette entries (alpha from tRNS, 255 where absent).
    std::vector<std::array<uint8_t, 4>> palette;
    // tRNS colour key of gray (key[0]) or RGB images, in image sample units.
    std::optional<std::array<uint16_t, 3>> key;

    [[nodiscard]] unsigned channels() const;
    [[nodiscard]] unsigned bits_per_pixel() const { return channels() * bit_depth; }
    // Bytes per complete pixel for filtering (at least 1).
    [[nodiscard]] unsigned filter_bpp() const { return (bits_per_pixel() + 7) / 8; }
    [[nodiscard]] size_t row_bytes() const { return row_bytes_for(width); }
    [[nodiscard]] size_t row_bytes_for(uint32_t w) const {
        return (static_cast<size_t>(w) * bits_per_pixel() + 7) / 8;
    }
    [[nodiscard]] const uint8_t* row(uint32_t y) const { return pixels.data() + y * row_bytes(); }
    [[nodiscard]] uint8_t* row(uint32_t y) { return pixels.data() + y * row_bytes(); }

    // The pixel at (x, y) at 16-bit precision.
    [[nodiscard]] Rgba16 pixel(uint32_t x, uint32_t y) const;
};

// Reads sample `index` of depth `depth` from a packed row.
inline uint16_t get_sample(const uint8_t* row, size_t index, unsigned depth) {
    switch (depth) {
        case 16: return static_cast<uint16_t>((row[2 * index] << 8) | row[2 * index + 1]);
        case 8: return row[index];
        default: {
            const size_t bit = index * depth;
            const unsigned shift = 8 - depth - static_cast<unsigned>(bit & 7);
            return static_cast<uint16_t>((row[bit >> 3] >> shift) & ((1u << depth) - 1));
        }
    }
}

// Writes a sample into a packed row (sub-byte samples are OR-ed in, so the row
// must start zeroed).
inline void put_sample(uint8_t* row, size_t index, unsigned depth, uint16_t v) {
    switch (depth) {
        case 16:
            row[2 * index] = static_cast<uint8_t>(v >> 8);
            row[2 * index + 1] = static_cast<uint8_t>(v);
            break;
        case 8: row[index] = static_cast<uint8_t>(v); break;
        default: {
            const size_t bit = index * depth;
            const unsigned shift = 8 - depth - static_cast<unsigned>(bit & 7);
            row[bit >> 3] = static_cast<uint8_t>(row[bit >> 3] | (v << shift));
        }
    }
}

// Scale between a sample of `depth` bits and 16 bits.
inline uint16_t sample_scale(unsigned depth) {
    return static_cast<uint16_t>(65535u / ((1u << depth) - 1));
}

// True if both images show the same pixels (formats may differ).
bool same_pixels(const Image& a, const Image& b);

// What the pixels of an image need, for choosing a smaller format.
struct PixelStats {
    bool opaque = true;     // every alpha is maximal
    bool gray = true;       // r == g == b everywhere
    bool fits8 = true;      // every channel is exact at 8 bits
    unsigned gray_depth = 1;  // smallest depth holding every gray level exactly
    // Distinct colours (8-bit RGBA), if fits8 and at most 256 of them,
    // ordered by first appearance, with their pixel counts.
    std::vector<std::array<uint8_t, 4>> colors;
    std::vector<uint64_t> color_counts;
    bool few_colors = false;
    // Alpha is only ever 0 or maximal, every transparent pixel has the same
    // colour, and that colour is never opaque: a tRNS colour key can replace
    // the alpha channel.
    bool keyable = false;
    Rgba16 key_color{};
};

PixelStats analyze(const Image& image);

// Converts the image into another format. The caller guarantees that the
// format can hold every pixel exactly (see PixelStats). For palette output the
// palette is given; for keyed output the key colour (16-bit units).
Image convert(const Image& image, uint8_t color_type, uint8_t bit_depth,
              const std::vector<std::array<uint8_t, 4>>& palette = {},
              std::optional<Rgba16> key = std::nullopt);

}  // namespace zr::png
