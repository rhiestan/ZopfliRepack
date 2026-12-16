// SPDX-License-Identifier: MIT
#include "png/image.hpp"

#include <algorithm>
#include <cassert>
#include <unordered_map>

namespace zr::png {

namespace {

uint32_t pack8(const std::array<uint8_t, 4>& c) {
    return static_cast<uint32_t>(c[0]) | (static_cast<uint32_t>(c[1]) << 8) |
           (static_cast<uint32_t>(c[2]) << 16) | (static_cast<uint32_t>(c[3]) << 24);
}

// Smallest depth in {1, 2, 4, 8, 16} that holds `v` (16-bit units) exactly.
unsigned depth_for(uint16_t v) {
    for (unsigned d : {1u, 2u, 4u, 8u}) {
        if (v % sample_scale(d) == 0) return d;
    }
    return 16;
}

}  // namespace

bool valid_format(uint8_t color_type, uint8_t bit_depth) {
    switch (color_type) {
        case kGray:
            return bit_depth == 1 || bit_depth == 2 || bit_depth == 4 || bit_depth == 8 ||
                   bit_depth == 16;
        case kPalette: return bit_depth == 1 || bit_depth == 2 || bit_depth == 4 || bit_depth == 8;
        case kRgb:
        case kGrayAlpha:
        case kRgba: return bit_depth == 8 || bit_depth == 16;
        default: return false;
    }
}

unsigned Image::channels() const {
    switch (color_type) {
        case kGray:
        case kPalette: return 1;
        case kGrayAlpha: return 2;
        case kRgb: return 3;
        case kRgba: return 4;
        default: return 0;
    }
}

Rgba16 Image::pixel(uint32_t x, uint32_t y) const {
    const uint8_t* r = row(y);
    const unsigned d = bit_depth;
    const uint16_t scale = color_type == kPalette ? 257 : sample_scale(d);
    switch (color_type) {
        case kGray: {
            const uint16_t v = get_sample(r, x, d);
            const uint16_t g = static_cast<uint16_t>(v * scale);
            const bool transparent = key && (*key)[0] == v;
            return {g, g, g, transparent ? uint16_t{0} : uint16_t{65535}};
        }
        case kGrayAlpha: {
            const uint16_t g = static_cast<uint16_t>(get_sample(r, 2 * size_t{x}, d) * scale);
            return {g, g, g, static_cast<uint16_t>(get_sample(r, 2 * size_t{x} + 1, d) * scale)};
        }
        case kRgb: {
            const uint16_t rv = get_sample(r, 3 * size_t{x}, d);
            const uint16_t gv = get_sample(r, 3 * size_t{x} + 1, d);
            const uint16_t bv = get_sample(r, 3 * size_t{x} + 2, d);
            const bool transparent = key && (*key)[0] == rv && (*key)[1] == gv && (*key)[2] == bv;
            return {static_cast<uint16_t>(rv * scale), static_cast<uint16_t>(gv * scale),
                    static_cast<uint16_t>(bv * scale),
                    transparent ? uint16_t{0} : uint16_t{65535}};
        }
        case kRgba: {
            const size_t i = 4 * size_t{x};
            return {static_cast<uint16_t>(get_sample(r, i, d) * scale),
                    static_cast<uint16_t>(get_sample(r, i + 1, d) * scale),
                    static_cast<uint16_t>(get_sample(r, i + 2, d) * scale),
                    static_cast<uint16_t>(get_sample(r, i + 3, d) * scale)};
        }
        case kPalette: {
            const uint16_t idx = get_sample(r, x, d);
            // Out-of-range indices are an error the decoder rejects; be safe here.
            if (idx >= palette.size()) return {0, 0, 0, 0};
            const auto& c = palette[idx];
            return {static_cast<uint16_t>(c[0] * 257), static_cast<uint16_t>(c[1] * 257),
                    static_cast<uint16_t>(c[2] * 257), static_cast<uint16_t>(c[3] * 257)};
        }
        default: return {};
    }
}

bool same_pixels(const Image& a, const Image& b) {
    if (a.width != b.width || a.height != b.height) return false;
    for (uint32_t y = 0; y < a.height; ++y) {
        for (uint32_t x = 0; x < a.width; ++x) {
            if (!(a.pixel(x, y) == b.pixel(x, y))) return false;
        }
    }
    return true;
}

PixelStats analyze(const Image& image) {
    PixelStats s;
    std::unordered_map<uint32_t, uint32_t> index;  // 8-bit RGBA -> colour number
    bool have_transparent = false;
    bool key_ok = true;
    Rgba16 transparent{};
    // Colours seen opaque, to rule out a key that collides with one. Only
    // tracked while a key is still possible and colours are few; otherwise
    // checked below.
    for (uint32_t y = 0; y < image.height; ++y) {
        for (uint32_t x = 0; x < image.width; ++x) {
            const Rgba16 p = image.pixel(x, y);
            if (p.a != 65535) s.opaque = false;
            if (p.r != p.g || p.g != p.b) s.gray = false;
            if (s.fits8 && (p.r % 257 || p.g % 257 || p.b % 257 || p.a % 257)) s.fits8 = false;
            if (s.gray) s.gray_depth = std::max(s.gray_depth, depth_for(p.r));
            if (key_ok) {
                if (p.a != 0 && p.a != 65535) {
                    key_ok = false;
                } else if (p.a == 0) {
                    if (!have_transparent) {
                        transparent = p;
                        have_transparent = true;
                    } else if (!(p == transparent)) {
                        key_ok = false;
                    }
                }
            }
            if (s.fits8 && index.size() <= 256) {
                const std::array<uint8_t, 4> c = {
                    static_cast<uint8_t>(p.r / 257), static_cast<uint8_t>(p.g / 257),
                    static_cast<uint8_t>(p.b / 257), static_cast<uint8_t>(p.a / 257)};
                auto [it, inserted] = index.try_emplace(pack8(c), static_cast<uint32_t>(s.colors.size()));
                if (inserted) {
                    s.colors.push_back(c);
                    s.color_counts.push_back(0);
                }
                if (it->second < s.color_counts.size()) ++s.color_counts[it->second];
            }
        }
    }
    s.few_colors = s.fits8 && s.colors.size() <= 256;
    if (!s.few_colors) {
        s.colors.clear();
        s.color_counts.clear();
    }
    // A key is only useful with transparency, and must not match an opaque pixel.
    if (key_ok && have_transparent) {
        bool collides = false;
        for (uint32_t y = 0; y < image.height && !collides; ++y) {
            for (uint32_t x = 0; x < image.width; ++x) {
                const Rgba16 p = image.pixel(x, y);
                if (p.a == 65535 && p.r == transparent.r && p.g == transparent.g &&
                    p.b == transparent.b) {
                    collides = true;
                    break;
                }
            }
        }
        s.keyable = !collides;
        s.key_color = transparent;
        // The key's own gray level must be representable too.
        if (s.keyable && s.gray) s.gray_depth = std::max(s.gray_depth, depth_for(transparent.r));
    }
    return s;
}

Image convert(const Image& image, uint8_t color_type, uint8_t bit_depth,
              const std::vector<std::array<uint8_t, 4>>& palette, std::optional<Rgba16> key) {
    Image out;
    out.width = image.width;
    out.height = image.height;
    out.color_type = color_type;
    out.bit_depth = bit_depth;
    out.palette = palette;
    const uint16_t scale = sample_scale(bit_depth);
    if (key) {
        out.key = std::array<uint16_t, 3>{static_cast<uint16_t>(key->r / scale),
                                          static_cast<uint16_t>(key->g / scale),
                                          static_cast<uint16_t>(key->b / scale)};
    }
    std::unordered_map<uint32_t, uint16_t> index;
    for (size_t i = 0; i < palette.size(); ++i) index.emplace(pack8(palette[i]), static_cast<uint16_t>(i));

    out.pixels.assign(out.row_bytes() * out.height, 0);
    const unsigned d = bit_depth;
    for (uint32_t y = 0; y < image.height; ++y) {
        uint8_t* r = out.row(y);
        for (uint32_t x = 0; x < image.width; ++x) {
            Rgba16 p = image.pixel(x, y);
            if (key && p.a == 0) p = *key;  // transparent pixels take the key colour
            const size_t xi = x;
            switch (color_type) {
                case kGray: put_sample(r, xi, d, static_cast<uint16_t>(p.r / scale)); break;
                case kGrayAlpha:
                    put_sample(r, 2 * xi, d, static_cast<uint16_t>(p.r / scale));
                    put_sample(r, 2 * xi + 1, d, static_cast<uint16_t>(p.a / scale));
                    break;
                case kRgb:
                    put_sample(r, 3 * xi, d, static_cast<uint16_t>(p.r / scale));
                    put_sample(r, 3 * xi + 1, d, static_cast<uint16_t>(p.g / scale));
                    put_sample(r, 3 * xi + 2, d, static_cast<uint16_t>(p.b / scale));
                    break;
                case kRgba:
                    put_sample(r, 4 * xi, d, static_cast<uint16_t>(p.r / scale));
                    put_sample(r, 4 * xi + 1, d, static_cast<uint16_t>(p.g / scale));
                    put_sample(r, 4 * xi + 2, d, static_cast<uint16_t>(p.b / scale));
                    put_sample(r, 4 * xi + 3, d, static_cast<uint16_t>(p.a / scale));
                    break;
                case kPalette: {
                    const std::array<uint8_t, 4> c = {
                        static_cast<uint8_t>(p.r / 257), static_cast<uint8_t>(p.g / 257),
                        static_cast<uint8_t>(p.b / 257), static_cast<uint8_t>(p.a / 257)};
                    const auto it = index.find(pack8(c));
                    assert(it != index.end());
                    put_sample(r, xi, d, it == index.end() ? uint16_t{0} : it->second);
                    break;
                }
                default: break;
            }
        }
    }
    return out;
}

}  // namespace zr::png
