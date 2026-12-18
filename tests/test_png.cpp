// SPDX-License-Identifier: MIT
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <vector>

#include "core/checksum.hpp"
#include "core/deflate.hpp"
#include "png/filter.hpp"
#include "png/image.hpp"
#include "png/optimize.hpp"
#include "png/png_file.hpp"
#include "test_util.hpp"

namespace {

using namespace zr::png;
using Bytes = std::vector<uint8_t>;
using Rgba8 = std::array<uint8_t, 4>;

struct RawChunk {
    std::string type;
    Bytes data;
};

void put32(Bytes& v, uint32_t x) {
    for (int s = 24; s >= 0; s -= 8) v.push_back(static_cast<uint8_t>(x >> s));
}

Bytes build_png(const std::vector<RawChunk>& chunks) {
    Bytes out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    for (const RawChunk& c : chunks) {
        put32(out, static_cast<uint32_t>(c.data.size()));
        const size_t start = out.size();
        out.insert(out.end(), c.type.begin(), c.type.end());
        out.insert(out.end(), c.data.begin(), c.data.end());
        put32(out, zr::crc32(std::span(out).subspan(start)));
    }
    return out;
}

Bytes ihdr(uint32_t w, uint32_t h, uint8_t depth, uint8_t type, uint8_t interlace = 0) {
    Bytes b;
    put32(b, w);
    put32(b, h);
    b.insert(b.end(), {depth, type, 0, 0, interlace});
    return b;
}

// Splits a well-formed PNG into its chunks.
std::vector<RawChunk> split_chunks(const Bytes& f) {
    std::vector<RawChunk> v;
    size_t pos = 8;
    while (pos + 12 <= f.size()) {
        const uint32_t len = (uint32_t{f[pos]} << 24) | (uint32_t{f[pos + 1]} << 16) |
                             (uint32_t{f[pos + 2]} << 8) | f[pos + 3];
        const auto at = [&](size_t i) { return f.begin() + static_cast<std::ptrdiff_t>(i); };
        v.push_back({std::string(at(pos + 4), at(pos + 8)), Bytes(at(pos + 8), at(pos + 8 + len))});
        pos += 12 + len;
    }
    return v;
}

const RawChunk* find_chunk(const std::vector<RawChunk>& cs, const char* type) {
    for (const RawChunk& c : cs) {
        if (c.type == type) return &c;
    }
    return nullptr;
}

size_t chunk_index(const std::vector<RawChunk>& cs, const char* type) {
    for (size_t i = 0; i < cs.size(); ++i) {
        if (cs[i].type == type) return i;
    }
    return cs.size();
}

zr::DeflateOptions fast_options() {
    zr::DeflateOptions o;
    o.iterations = 1;
    o.threads = 1;
    return o;
}

Image make_random(uint32_t w, uint32_t h, uint8_t type, uint8_t depth, uint64_t seed) {
    Image im;
    im.width = w;
    im.height = h;
    im.color_type = type;
    im.bit_depth = depth;
    zr::test::Rng rng(seed);
    uint32_t range = 1u << depth;
    if (type == kPalette) {
        const uint32_t n = std::min(256u, 1u << depth);
        for (uint32_t i = 0; i < n; ++i) {
            im.palette.push_back({static_cast<uint8_t>(i * 7), static_cast<uint8_t>(rng.below(256)),
                                  static_cast<uint8_t>(255 - i), static_cast<uint8_t>(rng.below(256))});
        }
        range = n;
    }
    im.pixels.assign(im.row_bytes() * h, 0);
    for (uint32_t y = 0; y < h; ++y) {
        for (size_t i = 0; i < size_t{w} * im.channels(); ++i) {
            put_sample(im.row(y), i, depth, static_cast<uint16_t>(rng.below(range)));
        }
    }
    return im;
}

bool identical(const Image& a, const Image& b) {
    return a.width == b.width && a.height == b.height && a.color_type == b.color_type &&
           a.bit_depth == b.bit_depth && a.pixels == b.pixels && a.palette == b.palette &&
           a.key == b.key;
}

Bytes zlib_of(const Image& im, FilterStrategy s = FilterStrategy::Paeth) {
    return zr::zlib_compress(filter_image(im, s), fast_options());
}

Bytes encode(const Image& im, const Metadata& meta = {},
             const std::optional<Bytes>& bkgd = std::nullopt) {
    return assemble_png(im, meta, bkgd, zlib_of(im));
}

DecodedPng decode_ok(const Bytes& file) {
    DecodedPng d;
    const std::string err = decode_png(file, d);
    CHECK_MESSAGE(err.empty(), err);
    return d;
}

std::vector<std::pair<uint8_t, uint8_t>> all_formats() {
    return {{kGray, 1},  {kGray, 2},      {kGray, 4},      {kGray, 8},      {kGray, 16},
            {kRgb, 8},   {kRgb, 16},      {kPalette, 1},   {kPalette, 2},   {kPalette, 4},
            {kPalette, 8}, {kGrayAlpha, 8}, {kGrayAlpha, 16}, {kRgba, 8},   {kRgba, 16}};
}

// Own Adam7 interlacer: PNG bytes of `im` stored as an interlaced image.
Bytes interlaced_png(const Image& im, FilterStrategy strategy) {
    struct P {
        uint32_t x0, y0, dx, dy;
    };
    static const P passes[7] = {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4},
                                {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};
    Bytes raw;
    const unsigned spp = im.channels();
    for (const P& p : passes) {
        const uint32_t pw = im.width > p.x0 ? (im.width - p.x0 + p.dx - 1) / p.dx : 0;
        const uint32_t ph = im.height > p.y0 ? (im.height - p.y0 + p.dy - 1) / p.dy : 0;
        if (pw == 0 || ph == 0) continue;
        Image sub = im;
        sub.width = pw;
        sub.height = ph;
        sub.pixels.assign(sub.row_bytes() * ph, 0);
        for (uint32_t y = 0; y < ph; ++y) {
            for (uint32_t x = 0; x < pw; ++x) {
                for (unsigned c = 0; c < spp; ++c) {
                    put_sample(sub.row(y), size_t{x} * spp + c, im.bit_depth,
                               get_sample(im.row(p.y0 + y * p.dy), (p.x0 + size_t{x} * p.dx) * spp + c,
                                          im.bit_depth));
                }
            }
        }
        const Bytes f = filter_image(sub, strategy);
        raw.insert(raw.end(), f.begin(), f.end());
    }
    std::vector<RawChunk> cs;
    cs.push_back({"IHDR", ihdr(im.width, im.height, im.bit_depth, im.color_type, 1)});
    if (im.color_type == kPalette) {
        Bytes plte, trns;
        for (const auto& c : im.palette) plte.insert(plte.end(), c.begin(), c.begin() + 3);
        for (const auto& c : im.palette) trns.push_back(c[3]);
        cs.push_back({"PLTE", plte});
        cs.push_back({"tRNS", trns});
    }
    cs.push_back({"IDAT", zr::zlib_compress(raw, fast_options())});
    cs.push_back({"IEND", {}});
    return build_png(cs);
}

Image rgba8(uint32_t w, uint32_t h, const std::vector<Rgba8>& px) {
    REQUIRE(px.size() == size_t{w} * h);
    Image im;
    im.width = w;
    im.height = h;
    im.color_type = kRgba;
    im.bit_depth = 8;
    for (const Rgba8& p : px) im.pixels.insert(im.pixels.end(), p.begin(), p.end());
    return im;
}

Image gray16(uint32_t w, uint32_t h, const std::vector<uint16_t>& v) {
    Image im;
    im.width = w;
    im.height = h;
    im.color_type = kGray;
    im.bit_depth = 16;
    im.pixels.assign(im.row_bytes() * h, 0);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) put_sample(im.row(y), x, 16, v[size_t{y} * w + x]);
    }
    return im;
}

struct Optimized {
    DecodedPng in, out;
    size_t in_size = 0, out_size = 0;
    Bytes bytes;
};

Optimized run_optimize(const Bytes& file) {
    Optimized r;
    OptimizeOptions o;
    o.deflate.iterations = 2;
    o.threads = 2;
    const OptimizeResult res = optimize_png(file, o);
    CHECK_MESSAGE(res.error.empty(), res.error);
    r.in = decode_ok(file);
    r.out = decode_ok(res.png);
    CHECK(same_pixels(r.in.image, r.out.image));
    CHECK(r.out.meta.interlace == 0);
    r.in_size = file.size();
    r.out_size = res.png.size();
    r.bytes = res.png;
    return r;
}

}  // namespace

TEST_CASE("png: filters round-trip for every strategy and format") {
    uint64_t seed = 1;
    for (const auto& [type, depth] : all_formats()) {
        for (uint32_t w : {1u, 3u, 17u}) {
            for (uint32_t h : {1u, 5u}) {
                const Image im = make_random(w, h, type, depth, seed++);
                for (FilterStrategy s : kAllStrategies) {
                    CAPTURE(int(type));
                    CAPTURE(int(depth));
                    CAPTURE(w);
                    CAPTURE(h);
                    CAPTURE(std::string(strategy_name(s)));
                    const Bytes filtered = filter_image(im, s);
                    REQUIRE(filtered.size() == (im.row_bytes() + 1) * h);
                    Bytes back(im.pixels.size());
                    REQUIRE(unfilter_rows(filtered, im.row_bytes(), h, im.filter_bpp(), back.data()));
                    CHECK(back == im.pixels);
                }
            }
        }
    }
}

TEST_CASE("png: unfilter_rows rejects an invalid filter type") {
    Bytes data = {7, 1, 2, 3};
    Bytes out(3);
    CHECK_FALSE(unfilter_rows(data, 3, 1, 1, out.data()));
}

TEST_CASE("png: assemble_png and decode_png round-trip") {
    uint64_t seed = 100;
    for (const auto& [type, depth] : all_formats()) {
        for (auto [w, h] : {std::pair{1u, 1u}, {3u, 5u}, {17u, 4u}}) {
            CAPTURE(int(type));
            CAPTURE(int(depth));
            CAPTURE(w);
            const Image im = make_random(w, h, type, depth, seed++);
            const DecodedPng d = decode_ok(encode(im));
            CHECK(identical(d.image, im));
            CHECK(same_pixels(d.image, im));
        }
    }
    // Colour keys.
    Image g = make_random(9, 3, kGray, 8, 5);
    g.key = std::array<uint16_t, 3>{g.pixels[0], 0, 0};
    CHECK(identical(decode_ok(encode(g)).image, g));
    Image c = make_random(9, 3, kRgb, 16, 6);
    c.key = std::array<uint16_t, 3>{1, 2, 3};
    CHECK(identical(decode_ok(encode(c)).image, c));
}

TEST_CASE("png: interlaced files decode to the same pixels") {
    const std::pair<uint32_t, uint32_t> sizes[] = {{1, 1}, {2, 2}, {3, 5},  {5, 3},  {7, 7},
                                                   {8, 8}, {9, 9}, {17, 13}, {1, 20}, {20, 1}};
    const std::pair<uint8_t, uint8_t> formats[] = {{kRgb, 8},       {kGray, 1},  {kPalette, 4},
                                                   {kGrayAlpha, 16}, {kRgba, 8}, {kGray, 16}};
    uint64_t seed = 500;
    size_t n = 0;
    for (auto [w, h] : sizes) {
        for (auto [type, depth] : formats) {
            CAPTURE(w);
            CAPTURE(h);
            CAPTURE(int(type));
            CAPTURE(int(depth));
            const Image im = make_random(w, h, type, depth, seed++);
            const FilterStrategy s = kAllStrategies[n++ % std::size(kAllStrategies)];
            const DecodedPng d = decode_ok(interlaced_png(im, s));
            CHECK(d.meta.interlace == 1);
            CHECK(identical(d.image, im));
        }
    }
}

TEST_CASE("png: analyze and convert") {
    SUBCASE("three opaque colours") {
        std::vector<Rgba8> px;
        for (int i = 0; i < 36; ++i) {
            static const Rgba8 cols[3] = {{0, 0, 0, 255}, {255, 255, 255, 255}, {255, 0, 0, 255}};
            px.push_back(cols[i % 3]);
        }
        const Image im = rgba8(6, 6, px);
        const PixelStats s = analyze(im);
        CHECK(s.opaque);
        CHECK_FALSE(s.gray);
        CHECK(s.fits8);
        CHECK(s.few_colors);
        CHECK(s.colors.size() == 3);
        CHECK_FALSE(s.keyable);
        CHECK(same_pixels(convert(im, kRgb, 8), im));
        for (uint8_t depth : {uint8_t{2}, uint8_t{4}, uint8_t{8}}) {
            CHECK(same_pixels(convert(im, kPalette, depth, s.colors), im));
        }
    }
    SUBCASE("gray levels") {
        for (auto [levels, expected] : {std::pair{std::vector<uint8_t>{0, 255}, 1u},
                                        {{0, 85, 170, 255}, 2u},
                                        {{0, 17, 255}, 4u},
                                        {{0, 100, 255}, 8u}}) {
            std::vector<Rgba8> px;
            for (size_t i = 0; i < 16; ++i) {
                const uint8_t v = levels[i % levels.size()];
                px.push_back({v, v, v, 255});
            }
            const Image im = rgba8(4, 4, px);
            const PixelStats s = analyze(im);
            CAPTURE(expected);
            CHECK(s.gray);
            CHECK(s.opaque);
            CHECK(s.gray_depth == expected);
            CHECK(same_pixels(convert(im, kGray, static_cast<uint8_t>(expected)), im));
            CHECK(same_pixels(convert(im, kGray, 8), im));
        }
    }
    SUBCASE("16-bit gray") {
        const Image exact = gray16(4, 1, {0, 257, 514, 65535});
        const PixelStats s = analyze(exact);
        CHECK(s.fits8);
        CHECK(s.gray);
        CHECK(s.gray_depth == 8);
        CHECK(same_pixels(convert(exact, kGray, 8), exact));
        const Image fine = gray16(4, 1, {0, 1, 258, 65535});
        const PixelStats f = analyze(fine);
        CHECK_FALSE(f.fits8);
        CHECK_FALSE(f.few_colors);
        CHECK(f.gray);
        CHECK(f.gray_depth == 16);
        CHECK(same_pixels(convert(fine, kGray, 16), fine));
    }
    SUBCASE("colour key") {
        std::vector<Rgba8> px;
        for (int i = 0; i < 16; ++i) {
            px.push_back(i % 3 == 0 ? Rgba8{10, 20, 30, 0}
                                    : Rgba8{static_cast<uint8_t>(i * 9), 5, 7, 255});
        }
        const Image im = rgba8(4, 4, px);
        const PixelStats s = analyze(im);
        CHECK_FALSE(s.opaque);
        CHECK(s.keyable);
        CHECK(s.few_colors);
        CHECK(s.key_color.r == 10 * 257);
        CHECK(s.key_color.g == 20 * 257);
        CHECK(s.key_color.b == 30 * 257);
        CHECK(s.key_color.a == 0);
        const Image keyed = convert(im, kRgb, 8, {}, s.key_color);
        REQUIRE(keyed.key.has_value());
        CHECK((*keyed.key)[0] == 10);
        CHECK(same_pixels(keyed, im));
        CHECK(same_pixels(convert(im, kPalette, 8, s.colors), im));
        // The key colour also appears opaque: unusable.
        px[1] = {10, 20, 30, 255};
        CHECK_FALSE(analyze(rgba8(4, 4, px)).keyable);
    }
    SUBCASE("gray with key") {
        std::vector<Rgba8> px;
        for (int i = 0; i < 16; ++i) {
            const uint8_t v = i % 4 == 0 ? 0 : static_cast<uint8_t>(i * 15);
            px.push_back({v, v, v, static_cast<uint8_t>(i % 4 == 0 ? 0 : 255)});
        }
        const Image im = rgba8(4, 4, px);
        const PixelStats s = analyze(im);
        CHECK(s.gray);
        CHECK(s.keyable);
        CHECK(same_pixels(convert(im, kGray, 8, {}, s.key_color), im));
    }
    SUBCASE("partial alpha") {
        const Image im = rgba8(2, 1, {{1, 2, 3, 128}, {4, 5, 6, 255}});
        const PixelStats s = analyze(im);
        CHECK_FALSE(s.opaque);
        CHECK_FALSE(s.keyable);
        CHECK(s.few_colors);
    }
    SUBCASE("many colours") {
        std::vector<Rgba8> px;
        for (int i = 0; i < 289; ++i) {
            px.push_back({static_cast<uint8_t>(i), static_cast<uint8_t>(i >> 8), 0, 255});
        }
        const PixelStats s = analyze(rgba8(17, 17, px));
        CHECK(s.fits8);
        CHECK_FALSE(s.few_colors);
        CHECK(s.colors.empty());
    }
}

TEST_CASE("png: optimize_png chooses smaller formats") {
    zr::test::Rng rng(77);
    SUBCASE("RGBA with three colours and binary alpha") {
        static const Rgba8 cols[4] = {
            {200, 30, 30, 255}, {30, 200, 30, 255}, {30, 30, 200, 255}, {0, 0, 0, 0}};
        std::vector<Rgba8> px;
        for (int by = 0; by < 8; ++by) {
            for (int y = 0; y < 8; ++y) {
                std::vector<Rgba8> row;
                for (int bx = 0; bx < 8; ++bx) {
                    const Rgba8 c = cols[(bx * 3 + by * 5 + (bx * by) % 3) % 4];
                    row.insert(row.end(), 8, c);
                }
                px.insert(px.end(), row.begin(), row.end());
            }
        }
        const Bytes file = encode(rgba8(64, 64, px));
        const Optimized r = run_optimize(file);
        CHECK(r.out_size < r.in_size);
        CHECK(r.out.image.color_type == kPalette);
        CHECK(r.out.image.bit_depth == 2);
    }
    SUBCASE("16-bit gray with multiples of 257") {
        std::vector<uint16_t> v;
        for (uint32_t y = 0; y < 32; ++y) {
            for (uint32_t x = 0; x < 48; ++x) {
                v.push_back(static_cast<uint16_t>(((x * 5 + y * 3 + rng.below(3)) & 255) * 257));
            }
        }
        const Optimized r = run_optimize(encode(gray16(48, 32, v)));
        CHECK(r.out_size < r.in_size);
        CHECK(r.out.image.color_type == kGray);
        CHECK(r.out.image.bit_depth == 8);
    }
    SUBCASE("RGB gradient stays RGB") {
        Image im;
        im.width = 64;
        im.height = 64;
        im.color_type = kRgb;
        im.bit_depth = 8;
        for (uint32_t y = 0; y < 64; ++y) {
            for (uint32_t x = 0; x < 64; ++x) {
                im.pixels.push_back(static_cast<uint8_t>(x * 3 + rng.below(2)));
                im.pixels.push_back(static_cast<uint8_t>(y * 3 + rng.below(2)));
                im.pixels.push_back(static_cast<uint8_t>((x + y) * 2));
            }
        }
        const Optimized r = run_optimize(encode(im));
        CHECK(r.out_size <= r.in_size);
        CHECK(r.out.image.color_type == kRgb);
        CHECK(r.out.image.bit_depth == 8);
    }
    SUBCASE("palette with unused entries") {
        Image im;
        im.width = 40;
        im.height = 40;
        im.color_type = kPalette;
        im.bit_depth = 8;
        for (int i = 0; i < 256; ++i) {
            im.palette.push_back({static_cast<uint8_t>(i), static_cast<uint8_t>(i * 5),
                                  static_cast<uint8_t>(i * 11), 255});
        }
        for (int i = 0; i < 40 * 40; ++i) {
            im.pixels.push_back(static_cast<uint8_t>(10 + 50 * ((i / 5 + i / 40) % 4)));
        }
        const Optimized r = run_optimize(encode(im));
        CHECK(r.out_size < r.in_size);
        CHECK(r.out.image.color_type == kPalette);
        CHECK(r.out.image.bit_depth == 2);
        CHECK(r.out.image.palette.size() == 4);
    }
    SUBCASE("gray with only black and white") {
        Image im;
        im.width = 64;
        im.height = 40;
        im.color_type = kGray;
        im.bit_depth = 8;
        for (int i = 0; i < 64 * 40; ++i) {
            im.pixels.push_back(((i % 64) / 4 + i / 64 / 4) % 2 ? 255 : 0);
        }
        const Optimized r = run_optimize(encode(im));
        CHECK(r.out_size < r.in_size);
        CHECK(r.out.image.bit_depth == 1);
        CHECK((r.out.image.color_type == kGray || r.out.image.color_type == kPalette));
    }
}

TEST_CASE("png: decode_png rejects bad files") {
    const Image im = make_random(4, 4, kRgb, 8, 9);
    const Bytes good = encode(im);
    const std::vector<RawChunk> chunks = split_chunks(good);
    REQUIRE(chunks.size() == 3);
    DecodedPng d;

    auto rejects = [&](const Bytes& file, const char* what) {
        CAPTURE(what);
        const std::string err = decode_png(file, d);
        CHECK(!err.empty());
        if (!err.empty()) CHECK_MESSAGE(err.find(what) != std::string::npos, err);
        OptimizeOptions o;
        o.deflate.iterations = 1;
        o.threads = 1;
        CHECK(!optimize_png(file, o).error.empty());
    };
    CHECK(decode_png(good, d).empty());

    Bytes sig = good;
    sig[1] = 'X';
    rejects(sig, "not a PNG");
    Bytes crc = good;
    crc[16] ^= 1;  // inside IHDR
    rejects(crc, "CRC");
    Bytes idat_crc = good;
    idat_crc[good.size() - 12 - 5] ^= 0x40;  // inside IDAT data
    rejects(idat_crc, "CRC");
    rejects(Bytes(good.begin(), good.end() - 20), "truncated");
    rejects(Bytes(good.begin(), good.begin() + 30), "truncated");

    auto with_extra = [&](const std::string& type, const Bytes& data) {
        auto cs = chunks;
        cs.insert(cs.begin() + 1, {type, data});
        return build_png(cs);
    };
    rejects(with_extra("acTL", {0, 0, 0, 1, 0, 0, 0, 0}), "APNG");
    rejects(with_extra("ABCD", {1, 2, 3}), "critical");
    rejects(with_extra("abCD", {1, 2, 3}), "unknown chunk");
    {
        // The same chunk marked safe to copy is fine.
        CHECK(decode_png(with_extra("abCd", {1, 2, 3}), d).empty());
        CHECK(d.meta.before.size() == 1);
    }

    // Sizes whose filtered length, height * (row bytes + 1), wraps past 2^64 to
    // about 2 GiB: decoded naively, a 64-byte buffer received 8.5 GB rows.
    const Bytes& idat = chunks[1].data;
    rejects(build_png({{"IHDR", ihdr(1073807362, 2147352580, 16, kRgba)}, {"IDAT", idat}, {"IEND", {}}}),
            "too large");
    rejects(build_png({{"IHDR", ihdr(0x7FFFFFFF, 0x7FFFFFFF, 16, kRgba, 1)}, {"IDAT", idat}, {"IEND", {}}}),
            "too large");
    // 10 GB of pixels from a few bytes of data: refused without allocating it.
    rejects(build_png({{"IHDR", ihdr(100000, 100000, 8, kGray)}, {"IDAT", idat}, {"IEND", {}}}),
            "corrupt image data");

    Image pal = make_random(4, 4, kPalette, 8, 11);
    pal.palette.resize(2);
    pal.pixels[3] = 5;
    rejects(assemble_png(pal, {}, std::nullopt, zlib_of(pal)), "palette index");
}

TEST_CASE("png: metadata survives optimisation") {
    // A gray-looking RGB image: becomes gray.
    Image im;
    im.width = 16;
    im.height = 16;
    im.color_type = kRgb;
    im.bit_depth = 8;
    for (int i = 0; i < 256; ++i) im.pixels.insert(im.pixels.end(), 3, static_cast<uint8_t>(i));
    const Bytes idat = zlib_of(im);
    const Bytes gama = {0, 1, 0x86, 0xA0};
    const Bytes phys = {0, 0, 0x0B, 0x13, 0, 0, 0x0B, 0x13, 1};
    const Bytes text = {'K', 'e', 'y', 0, 'v', 'a', 'l', 'u', 'e'};
    const Bytes time = {0x07, 0xE9, 5, 17, 12, 30, 45};
    const Bytes bkgd = {0, 128, 0, 128, 0, 128};

    SUBCASE("gAMA, tEXt, pHYs, tIME and bKGD") {
        const Bytes file = build_png({{"IHDR", ihdr(16, 16, 8, kRgb)},
                                      {"gAMA", gama},
                                      {"tEXt", text},
                                      {"pHYs", phys},
                                      {"bKGD", bkgd},
                                      {"IDAT", idat},
                                      {"tIME", time},
                                      {"IEND", {}}});
        const Optimized r = run_optimize(file);
        const auto cs = split_chunks(r.bytes);
        REQUIRE(cs[0].type == "IHDR");
        CHECK(cs[0].data[9] == kGray);
        CHECK(cs[0].data[8] == 8);
        for (const auto& [type, data] : {std::pair{"gAMA", gama}, {"tEXt", text}, {"pHYs", phys}}) {
            CAPTURE(type);
            const RawChunk* c = find_chunk(cs, type);
            REQUIRE(c != nullptr);
            CHECK(c->data == data);
            CHECK(chunk_index(cs, type) < chunk_index(cs, "IDAT"));
        }
        const RawChunk* t = find_chunk(cs, "tIME");
        REQUIRE(t != nullptr);
        CHECK(t->data == time);
        CHECK(chunk_index(cs, "tIME") > chunk_index(cs, "IDAT"));
        const RawChunk* b = find_chunk(cs, "bKGD");
        REQUIRE(b != nullptr);
        CHECK(b->data == Bytes{0, 128});
        CHECK(chunk_index(cs, "bKGD") < chunk_index(cs, "IDAT"));
    }
    SUBCASE("sBIT keeps the pixel format") {
        const Bytes file = build_png({{"IHDR", ihdr(16, 16, 8, kRgb)},
                                      {"sBIT", {8, 8, 8}},
                                      {"IDAT", idat},
                                      {"IEND", {}}});
        const Optimized r = run_optimize(file);
        const auto cs = split_chunks(r.bytes);
        CHECK(cs[0].data[9] == kRgb);
        CHECK(cs[0].data[8] == 8);
        const RawChunk* s = find_chunk(cs, "sBIT");
        REQUIRE(s != nullptr);
        CHECK(s->data == Bytes{8, 8, 8});
    }
}
