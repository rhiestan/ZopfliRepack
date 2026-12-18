// SPDX-License-Identifier: MIT
#include "png/png_file.hpp"

#include <algorithm>
#include <cstring>
#include <limits>

#include "core/checksum.hpp"
#include "core/inflate.hpp"
#include "png/filter.hpp"

namespace zr::png {

namespace {

constexpr uint8_t kSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
constexpr uint32_t kMaxChunk = 0x7FFFFFFF;

uint32_t get32be(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}
uint16_t get16be(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }
void put32be(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x >> 24));
    v.push_back(static_cast<uint8_t>(x >> 16));
    v.push_back(static_cast<uint8_t>(x >> 8));
    v.push_back(static_cast<uint8_t>(x));
}
void put16be(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>(x >> 8));
    v.push_back(static_cast<uint8_t>(x));
}

bool is_type(const uint8_t* p, const char* t) { return std::memcmp(p, t, 4) == 0; }

// Ancillary chunks that may be unsafe to copy by their name, but that this
// program understands and handles (or that do not depend on the pixel data).
bool known_ancillary(const uint8_t* t) {
    static const char* const kKnown[] = {"tRNS", "gAMA", "cHRM", "sRGB", "iCCP", "sBIT",
                                         "bKGD", "hIST", "pHYs", "sPLT", "tIME", "tEXt",
                                         "zTXt", "iTXt", "eXIf", "cICP", "mDCV", "cLLI",
                                         "oFFs", "sCAL", "sTER"};
    for (const char* k : kKnown) {
        if (is_type(t, k)) return true;
    }
    return false;
}

// Adam7 pass geometry.
struct Pass {
    uint32_t x0, y0, dx, dy;
};
constexpr Pass kAdam7[7] = {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4},
                            {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};

uint32_t pass_size(uint32_t size, uint32_t start, uint32_t step) {
    return size > start ? (size - start + step - 1) / step : 0;
}

}  // namespace

bool Metadata::has(const char* type) const {
    for (const auto* list : {&before, &after}) {
        for (const Chunk& c : *list) {
            if (c.is(type)) return true;
        }
    }
    return false;
}

std::string decode_pixels(std::span<const uint8_t> zlib_data, uint8_t interlace, Image& image,
                          std::vector<uint8_t>* row_filters) {
    const unsigned bpp = image.filter_bpp();
    const unsigned spp = image.channels();  // samples per pixel
    const unsigned depth = image.bit_depth;

    // Sizes of the filtered and the unfiltered data, checked for overflow: a
    // width and height of up to 2^31 - 1 at 64 bits per pixel exceed 2^64.
    const uint64_t limit = std::numeric_limits<size_t>::max() / 2;
    auto row_bytes = [&](uint32_t w) { return (uint64_t{w} * image.bits_per_pixel() + 7) / 8; };
    auto add_rows = [&](uint64_t& total, uint32_t rows, uint64_t bytes_per_row) {
        if (bytes_per_row > limit / rows || rows * bytes_per_row > limit - total) return false;
        total += rows * bytes_per_row;
        return true;
    };
    uint64_t expected = 0;
    uint64_t pixel_bytes = 0;
    if (!add_rows(pixel_bytes, image.height, row_bytes(image.width))) return "image too large";
    if (interlace == 0) {
        if (!add_rows(expected, image.height, 1 + row_bytes(image.width))) return "image too large";
    } else {
        for (const Pass& p : kAdam7) {
            const uint32_t w = pass_size(image.width, p.x0, p.dx);
            const uint32_t h = pass_size(image.height, p.y0, p.dy);
            if (w && h && !add_rows(expected, h, 1 + row_bytes(w))) return "image too large";
        }
    }
    auto filtered = inflate_zlib(zlib_data, static_cast<size_t>(expected));
    if (!filtered) return "corrupt image data";

    image.pixels.assign(static_cast<size_t>(pixel_bytes), 0);
    if (interlace == 0) {
        if (!unfilter_rows(*filtered, image.row_bytes(), image.height, bpp, image.pixels.data())) {
            return "invalid filter type";
        }
        if (row_filters) {
            row_filters->resize(image.height);
            for (uint32_t y = 0; y < image.height; ++y) {
                (*row_filters)[y] = (*filtered)[y * (image.row_bytes() + 1)];
            }
        }
    } else {
        size_t offset = 0;
        std::vector<uint8_t> sub;
        for (const Pass& p : kAdam7) {
            const uint32_t w = pass_size(image.width, p.x0, p.dx);
            const uint32_t h = pass_size(image.height, p.y0, p.dy);
            if (!w || !h) continue;
            const size_t rb = image.row_bytes_for(w);
            sub.assign(rb * h, 0);
            if (!unfilter_rows(std::span(*filtered).subspan(offset, (rb + 1) * h), rb, h, bpp,
                               sub.data())) {
                return "invalid filter type";
            }
            offset += (rb + 1) * h;
            for (uint32_t y = 0; y < h; ++y) {
                const uint8_t* src = sub.data() + y * rb;
                uint8_t* dst = image.row(p.y0 + y * p.dy);
                for (uint32_t x = 0; x < w; ++x) {
                    const size_t dx = (p.x0 + size_t{x} * p.dx) * spp;
                    for (unsigned c = 0; c < spp; ++c) {
                        put_sample(dst, dx + c, depth, get_sample(src, size_t{x} * spp + c, depth));
                    }
                }
            }
        }
    }
    if (image.color_type == kPalette) {
        for (uint32_t y = 0; y < image.height; ++y) {
            for (uint32_t x = 0; x < image.width; ++x) {
                if (get_sample(image.row(y), x, depth) >= image.palette.size()) {
                    return "palette index out of range";
                }
            }
        }
    }
    return {};
}

std::string decode_png(std::span<const uint8_t> file, DecodedPng& out) {
    out = {};
    if (file.size() < 8 || std::memcmp(file.data(), kSignature, 8) != 0) return "not a PNG file";
    Image& img = out.image;
    Metadata& meta = out.meta;
    std::vector<uint8_t> idat;
    std::vector<std::array<uint8_t, 3>> plte;
    std::optional<std::vector<uint8_t>> trns;
    bool have_ihdr = false, have_iend = false, idat_done = false;

    size_t pos = 8;
    while (!have_iend) {
        if (file.size() - pos < 12) return "truncated file";
        const uint32_t len = get32be(&file[pos]);
        const uint8_t* type = &file[pos + 4];
        if (len > kMaxChunk || file.size() - pos - 12 < len) return "truncated file";
        const uint8_t* data = type + 4;
        // The name is checked first: it appears in messages, so it must not
        // carry control characters to the terminal.
        for (int i = 0; i < 4; ++i) {
            const uint8_t ch = type[i];
            if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z'))) return "invalid chunk name";
        }
        const std::string name(reinterpret_cast<const char*>(type), 4);
        if (crc32(std::span(type, size_t{len} + 4)) != get32be(data + len)) {
            return "CRC error in chunk " + name;
        }
        pos += 12 + size_t{len};

        if (!have_ihdr) {
            if (name == "CgBI") return "Apple-specific PNG (CgBI) is not supported";
            if (name != "IHDR" || len != 13) return "missing IHDR chunk";
            img.width = get32be(data);
            img.height = get32be(data + 4);
            img.bit_depth = data[8];
            img.color_type = data[9];
            meta.interlace = data[12];
            if (img.width == 0 || img.height == 0 || img.width > kMaxChunk ||
                img.height > kMaxChunk) {
                return "invalid image size";
            }
            if (!valid_format(img.color_type, img.bit_depth)) return "invalid colour type or bit depth";
            if (data[10] != 0 || data[11] != 0 || data[12] > 1) return "invalid IHDR chunk";
            have_ihdr = true;
            continue;
        }
        if (!idat.empty() && name != "IDAT") idat_done = true;

        if (name == "IHDR") return "duplicate IHDR chunk";
        if (name == "IEND") {
            have_iend = true;
        } else if (name == "IDAT") {
            if (idat_done) return "IDAT chunks are not consecutive";
            idat.insert(idat.end(), data, data + len);
        } else if (name == "PLTE") {
            if (!plte.empty() || len == 0 || len % 3 || len > 768) return "invalid PLTE chunk";
            if (!idat.empty()) return "PLTE after image data";
            for (uint32_t i = 0; i < len; i += 3) plte.push_back({data[i], data[i + 1], data[i + 2]});
        } else if (name == "acTL" || name == "fcTL" || name == "fdAT") {
            return "animated PNG (APNG) is not supported";
        } else if (type[0] & 0x20) {  // ancillary
            if (!(type[3] & 0x20) && !known_ancillary(type)) {
                return "unknown chunk " + name + " that depends on the image data";
            }
            std::vector<uint8_t> contents(data, data + len);
            if (name == "tRNS") {
                if (trns || !idat.empty()) return "invalid tRNS chunk";
                trns = std::move(contents);
            } else if (name == "bKGD") {
                meta.bkgd = std::move(contents);
            } else if (name == "hIST") {
                meta.hist = std::move(contents);
            } else {
                (idat.empty() ? meta.before : meta.after)
                    .push_back({{name[0], name[1], name[2], name[3]}, std::move(contents)});
            }
        } else {
            return "unknown critical chunk " + name;
        }
    }
    if (!have_ihdr) return "missing IHDR chunk";
    if (idat.empty()) return "no image data";

    if (img.color_type == kPalette) {
        if (plte.empty()) return "missing PLTE chunk";
        if (plte.size() > (size_t{1} << img.bit_depth)) return "palette too large for bit depth";
        for (const auto& c : plte) img.palette.push_back({c[0], c[1], c[2], 255});
    } else if (!plte.empty()) {
        if (img.color_type == kGray || img.color_type == kGrayAlpha) return "PLTE in gray image";
        meta.suggested_palette = plte;
    }
    if (trns) {
        const auto& t = *trns;
        switch (img.color_type) {
            case kPalette:
                if (t.size() > img.palette.size()) return "invalid tRNS chunk";
                for (size_t i = 0; i < t.size(); ++i) img.palette[i][3] = t[i];
                break;
            case kGray:
                if (t.size() != 2) return "invalid tRNS chunk";
                img.key = std::array<uint16_t, 3>{get16be(&t[0]), 0, 0};
                break;
            case kRgb:
                if (t.size() != 6) return "invalid tRNS chunk";
                img.key = std::array<uint16_t, 3>{get16be(&t[0]), get16be(&t[2]), get16be(&t[4])};
                break;
            default: return "tRNS chunk in image with alpha channel";
        }
    }
    return decode_pixels(idat, meta.interlace, img, &out.row_filters);
}

std::vector<uint8_t> assemble_png(const Image& image, const Metadata& meta,
                                  const std::optional<std::vector<uint8_t>>& bkgd,
                                  std::span<const uint8_t> zlib_data) {
    std::vector<uint8_t> out(kSignature, kSignature + 8);
    auto chunk = [&](const char* type, std::span<const uint8_t> data) {
        put32be(out, static_cast<uint32_t>(data.size()));
        const size_t start = out.size();
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), data.begin(), data.end());
        put32be(out, crc32(std::span(out).subspan(start)));
    };

    std::vector<uint8_t> ihdr;
    put32be(ihdr, image.width);
    put32be(ihdr, image.height);
    ihdr.push_back(image.bit_depth);
    ihdr.push_back(image.color_type);
    ihdr.push_back(0);  // compression
    ihdr.push_back(0);  // filter method
    ihdr.push_back(0);  // not interlaced
    chunk("IHDR", ihdr);

    for (const Chunk& c : meta.before) chunk(c.type.data(), c.data);

    if (image.color_type == kPalette) {
        std::vector<uint8_t> plte, trns;
        for (const auto& c : image.palette) plte.insert(plte.end(), c.begin(), c.begin() + 3);
        size_t n = image.palette.size();
        while (n > 0 && image.palette[n - 1][3] == 255) --n;
        for (size_t i = 0; i < n; ++i) trns.push_back(image.palette[i][3]);
        chunk("PLTE", plte);
        if (!trns.empty()) chunk("tRNS", trns);
    } else {
        if ((image.color_type == kRgb || image.color_type == kRgba) &&
            !meta.suggested_palette.empty()) {
            std::vector<uint8_t> plte;
            for (const auto& c : meta.suggested_palette) plte.insert(plte.end(), c.begin(), c.end());
            chunk("PLTE", plte);
        }
        if (image.key) {
            std::vector<uint8_t> trns;
            put16be(trns, (*image.key)[0]);
            if (image.color_type == kRgb) {
                put16be(trns, (*image.key)[1]);
                put16be(trns, (*image.key)[2]);
            }
            chunk("tRNS", trns);
        }
    }
    if (bkgd) chunk("bKGD", *bkgd);
    if (meta.hist && image.color_type == kPalette) chunk("hIST", *meta.hist);

    constexpr size_t kMaxIdat = size_t{1} << 30;
    size_t pos = 0;
    do {
        const size_t n = std::min(kMaxIdat, zlib_data.size() - pos);
        chunk("IDAT", zlib_data.subspan(pos, n));
        pos += n;
    } while (pos < zlib_data.size());

    for (const Chunk& c : meta.after) chunk(c.type.data(), c.data);
    chunk("IEND", {});
    return out;
}

}  // namespace zr::png
