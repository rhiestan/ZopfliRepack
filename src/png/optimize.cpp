// SPDX-License-Identifier: MIT
#include "png/optimize.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <mutex>
#include <new>
#include <optional>
#include <thread>
#include <unordered_map>

#include "core/fast_deflate.hpp"
#include "png/filter.hpp"
#include "png/image.hpp"
#include "png/png_file.hpp"

namespace zr::png {

namespace {

// Fast compression level for ranking candidates.
constexpr int kEstimateLevel = 8;
// Images with at most this many bytes of pixel data get every candidate
// compressed optimally.
constexpr size_t kCompressAllBelow = 64 * 1024;

size_t src_image_bytes(const Image& img) { return img.row_bytes() * img.height; }

struct Representation {
    Image image;
    std::optional<std::vector<uint8_t>> bkgd;
    std::string label;
    std::vector<uint8_t> row_filters;  // of the input file, for the unchanged format
    size_t overhead = 0;  // file size without the compressed image data
};

std::string format_label(const Image& img) {
    std::string s;
    switch (img.color_type) {
        case kGray: s = "gray"; break;
        case kGrayAlpha: s = "gray+alpha"; break;
        case kRgb: s = "RGB"; break;
        case kRgba: s = "RGBA"; break;
        case kPalette: s = "palette"; break;
        default: s = "?";
    }
    s += " " + std::to_string(img.bit_depth) + "-bit";
    if (img.key) s += " +key";
    if (img.color_type == kPalette) s += " (" + std::to_string(img.palette.size()) + " colours)";
    return s;
}

// The background colour of bKGD at 16-bit precision, if bKGD is well-formed.
std::optional<Rgba16> background(const Image& img, const std::vector<uint8_t>& b) {
    auto be16 = [&](size_t i) { return static_cast<uint16_t>((b[i] << 8) | b[i + 1]); };
    if (img.color_type == kPalette) {
        if (b.size() != 1 || b[0] >= img.palette.size()) return std::nullopt;
        const auto& c = img.palette[b[0]];
        return Rgba16{static_cast<uint16_t>(c[0] * 257), static_cast<uint16_t>(c[1] * 257),
                      static_cast<uint16_t>(c[2] * 257), 65535};
    }
    const uint16_t scale = sample_scale(img.bit_depth);
    const uint32_t max = (1u << img.bit_depth) - 1;
    if (img.color_type == kGray || img.color_type == kGrayAlpha) {
        if (b.size() != 2 || be16(0) > max) return std::nullopt;
        const auto g = static_cast<uint16_t>(be16(0) * scale);
        return Rgba16{g, g, g, 65535};
    }
    if (b.size() != 6 || be16(0) > max || be16(2) > max || be16(4) > max) return std::nullopt;
    return Rgba16{static_cast<uint16_t>(be16(0) * scale), static_cast<uint16_t>(be16(2) * scale),
                  static_cast<uint16_t>(be16(4) * scale), 65535};
}

// bKGD contents for `img`, or nullopt if the colour is not representable.
std::optional<std::vector<uint8_t>> encode_background(const Image& img, const Rgba16& c) {
    std::vector<uint8_t> b;
    auto put = [&](uint16_t v) {
        b.push_back(static_cast<uint8_t>(v >> 8));
        b.push_back(static_cast<uint8_t>(v));
    };
    if (img.color_type == kPalette) {
        for (size_t i = 0; i < img.palette.size(); ++i) {
            const auto& p = img.palette[i];
            if (p[0] * 257 == c.r && p[1] * 257 == c.g && p[2] * 257 == c.b) {
                b.push_back(static_cast<uint8_t>(i));
                return b;
            }
        }
        return std::nullopt;
    }
    const uint16_t scale = sample_scale(img.bit_depth);
    if (c.r % scale || c.g % scale || c.b % scale) return std::nullopt;
    if (img.color_type == kGray || img.color_type == kGrayAlpha) {
        if (c.r != c.g || c.g != c.b) return std::nullopt;
        put(static_cast<uint16_t>(c.r / scale));
    } else {
        put(static_cast<uint16_t>(c.r / scale));
        put(static_cast<uint16_t>(c.g / scale));
        put(static_cast<uint16_t>(c.b / scale));
    }
    return b;
}

unsigned palette_depth(size_t n) {
    for (unsigned d : {1u, 2u, 4u}) {
        if (n <= (size_t{1} << d)) return d;
    }
    return 8;
}

// Palette orders in which neighbouring indices tend to hold colours that are
// neighbours in the image (or close in colour), so that filtered rows have
// small values. Both are greedy chains over the colours of `s`:
//   1. adjacency: start with the most frequent colour, then always append the
//      colour most often found next to (left of or above) the last one;
//   2. nearest: start with the darkest colour, then always append the colour
//      closest (RGBA distance) to the last one.
std::vector<std::vector<size_t>> smooth_orders(const Image& src, const PixelStats& s) {
    const size_t n = s.colors.size();
    std::vector<std::vector<size_t>> orders;
    if (n < 3) return orders;

    auto pack = [](const Rgba16& p) {
        return static_cast<uint32_t>(p.r / 257) | (static_cast<uint32_t>(p.g / 257) << 8) |
               (static_cast<uint32_t>(p.b / 257) << 16) | (static_cast<uint32_t>(p.a / 257) << 24);
    };
    std::unordered_map<uint32_t, uint32_t> index;
    for (size_t i = 0; i < n; ++i) {
        const auto& c = s.colors[i];
        index.emplace(static_cast<uint32_t>(c[0]) | (static_cast<uint32_t>(c[1]) << 8) |
                          (static_cast<uint32_t>(c[2]) << 16) | (static_cast<uint32_t>(c[3]) << 24),
                      static_cast<uint32_t>(i));
    }
    std::vector<uint64_t> adj(n * n, 0);
    std::vector<uint32_t> above(src.width);
    for (uint32_t y = 0; y < src.height; ++y) {
        uint32_t left = 0;
        for (uint32_t x = 0; x < src.width; ++x) {
            const uint32_t c = index.at(pack(src.pixel(x, y)));
            if (x > 0 && left != c) {
                ++adj[c * n + left];
                ++adj[left * n + c];
            }
            if (y > 0 && above[x] != c) {
                ++adj[c * n + above[x]];
                ++adj[above[x] * n + c];
            }
            left = c;
            above[x] = c;
        }
    }

    auto chain = [&](size_t first, auto&& better) {
        std::vector<size_t> ord{first};
        std::vector<bool> placed(n, false);
        placed[first] = true;
        while (ord.size() < n) {
            size_t pick = n;
            for (size_t c = 0; c < n; ++c) {
                if (!placed[c] && (pick == n || better(ord.back(), c, pick))) pick = c;
            }
            placed[pick] = true;
            ord.push_back(pick);
        }
        return ord;
    };

    size_t most = 0;
    for (size_t c = 1; c < n; ++c) {
        if (s.color_counts[c] > s.color_counts[most]) most = c;
    }
    orders.push_back(chain(most, [&](size_t last, size_t c, size_t pick) {
        const uint64_t a = adj[last * n + c], b = adj[last * n + pick];
        return a != b ? a > b : s.color_counts[c] > s.color_counts[pick];
    }));

    auto dist = [&](size_t a, size_t b) {
        uint32_t d = 0;
        for (size_t k = 0; k < 4; ++k) {
            const int diff = int{s.colors[a][k]} - int{s.colors[b][k]};
            d += static_cast<uint32_t>(diff * diff);
        }
        return d;
    };
    size_t darkest = 0;
    auto brightness = [&](size_t c) {
        return uint32_t{s.colors[c][0]} + s.colors[c][1] + s.colors[c][2] + s.colors[c][3];
    };
    for (size_t c = 1; c < n; ++c) {
        if (brightness(c) < brightness(darkest)) darkest = c;
    }
    orders.push_back(chain(darkest, [&](size_t last, size_t c, size_t pick) {
        const uint32_t a = dist(last, c), b = dist(last, pick);
        return a != b ? a < b : c < pick;
    }));
    return orders;
}

// The pixel formats worth trying for this image, all holding it exactly.
std::vector<Representation> representations(const DecodedPng& png) {
    const Image& src = png.image;
    const Metadata& meta = png.meta;
    std::vector<Representation> reps;
    reps.push_back({src, meta.bkgd, format_label(src), png.row_filters, 0});

    // Formats can only change if every format-dependent chunk can follow.
    if (meta.has("sBIT") || meta.hist) return reps;
    std::optional<Rgba16> bk;
    if (meta.bkgd) {
        bk = background(src, *meta.bkgd);
        if (!bk) return reps;
    }
    // An ICC profile or cICP is for either gray or colour images.
    const bool src_gray = src.color_type == kGray || src.color_type == kGrayAlpha;
    const bool lock = meta.has("iCCP") || meta.has("cICP");
    const bool gray_ok = !lock || src_gray;
    const bool color_ok = !lock || !src_gray;

    const PixelStats s = analyze(src);
    auto add = [&](uint8_t type, uint8_t depth, std::vector<std::array<uint8_t, 4>> palette,
                   std::optional<Rgba16> key) {
        if (!valid_format(type, depth)) return;
        Image img = convert(src, type, depth, palette, key);
        std::optional<std::vector<uint8_t>> b;
        if (bk) {
            b = encode_background(img, *bk);
            if (!b) return;
        }
        // Skip formats identical to one already listed.
        for (const Representation& r : reps) {
            if (r.image.color_type == img.color_type && r.image.bit_depth == img.bit_depth &&
                r.image.palette == img.palette && r.image.key == img.key &&
                r.image.pixels == img.pixels) {
                return;
            }
        }
        std::string label = format_label(img);
        reps.push_back({std::move(img), std::move(b), std::move(label), {}, 0});
    };
    const uint8_t depth8 = s.fits8 ? 8 : 16;
    const std::optional<Rgba16> no_key;

    if (s.gray && gray_ok) {
        if (s.opaque) {
            add(kGray, static_cast<uint8_t>(s.gray_depth), {}, no_key);
        } else if (s.keyable) {
            add(kGray, static_cast<uint8_t>(s.gray_depth), {}, s.key_color);
        } else {
            add(kGrayAlpha, depth8, {}, no_key);
        }
    }
    if (color_ok) {
        if (s.few_colors) {
            // Palette: entries with transparency first (keeps tRNS short), each
            // group by frequency; a second order sorts opaque entries by luma.
            std::vector<size_t> order(s.colors.size());
            for (size_t i = 0; i < order.size(); ++i) order[i] = i;
            auto translucent = [&](size_t i) { return s.colors[i][3] != 255; };
            std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                if (translucent(a) != translucent(b)) return translucent(a);
                return s.color_counts[a] > s.color_counts[b];
            });
            auto make = [&](std::vector<std::array<uint8_t, 4>> pal) {
                if (bk) {
                    bool found = false;
                    for (const auto& c : pal) {
                        found = found || (c[0] * 257 == bk->r && c[1] * 257 == bk->g &&
                                          c[2] * 257 == bk->b);
                    }
                    if (!found) {
                        if (pal.size() == 256 || bk->r % 257 || bk->g % 257 || bk->b % 257) return;
                        pal.push_back({static_cast<uint8_t>(bk->r / 257),
                                       static_cast<uint8_t>(bk->g / 257),
                                       static_cast<uint8_t>(bk->b / 257), 255});
                    }
                }
                const auto depth = static_cast<uint8_t>(palette_depth(pal.size()));
                add(kPalette, depth, std::move(pal), no_key);
            };
            auto ordered = [&](const std::vector<size_t>& ord) {
                std::vector<std::array<uint8_t, 4>> pal;
                for (size_t i : ord) pal.push_back(s.colors[i]);
                return pal;
            };
            make(ordered(order));
            auto luma = [&](size_t i) {
                const auto& c = s.colors[i];
                return 299u * c[0] + 587u * c[1] + 114u * c[2];
            };
            std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
                if (translucent(a) != translucent(b)) return translucent(a);
                if (translucent(a)) return s.color_counts[a] > s.color_counts[b];
                return luma(a) < luma(b);
            });
            make(ordered(order));
            for (const auto& ord : smooth_orders(src, s)) make(ordered(ord));
            // A palette image's own order, without unused or duplicate entries.
            if (src.color_type == kPalette) {
                std::vector<bool> used(src.palette.size(), false);
                for (uint32_t y = 0; y < src.height; ++y) {
                    for (uint32_t x = 0; x < src.width; ++x) {
                        used[get_sample(src.row(y), x, src.bit_depth)] = true;
                    }
                }
                std::vector<std::array<uint8_t, 4>> pal;
                for (size_t i = 0; i < src.palette.size(); ++i) {
                    if (used[i] && std::find(pal.begin(), pal.end(), src.palette[i]) == pal.end()) {
                        pal.push_back(src.palette[i]);
                    }
                }
                make(std::move(pal));
            }
        }
        if (!s.gray || !gray_ok) {
            if (s.opaque) {
                add(kRgb, depth8, {}, no_key);
            } else if (s.keyable) {
                add(kRgb, depth8, {}, s.key_color);
            } else {
                add(kRgba, depth8, {}, no_key);
            }
        }
    }
    return reps;
}

// Runs fn(i) for i in [0, n) on up to `threads` threads; rethrows the first
// exception.
template <typename F>
void parallel_for(size_t n, unsigned threads, F&& fn) {
    std::atomic<size_t> next{0};
    std::exception_ptr error;
    std::mutex error_mutex;
    auto worker = [&] {
        for (size_t i; (i = next.fetch_add(1)) < n;) {
            try {
                fn(i);
            } catch (...) {
                std::lock_guard lock(error_mutex);
                if (!error) error = std::current_exception();
                next = n;
            }
        }
    };
    const unsigned count = static_cast<unsigned>(std::min<size_t>(threads, n));
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < count; ++t) pool.emplace_back(worker);
    worker();
    for (std::thread& t : pool) t.join();
    if (error) std::rethrow_exception(error);
}

OptimizeResult optimize(std::span<const uint8_t> file, const OptimizeOptions& options) {
    OptimizeResult result;
    DecodedPng png;
    if (std::string err = decode_png(file, png); !err.empty()) {
        result.error = err;
        return result;
    }
    unsigned threads = options.threads;
    if (threads == 0) threads = std::max(1u, std::thread::hardware_concurrency());

    std::vector<Representation> reps = representations(png);
    for (Representation& r : reps) r.overhead = assemble_png(r.image, png.meta, r.bkgd, {}).size();

    // Rank every format x strategy by file size, with the fast compressor.
    struct Candidate {
        size_t rep;
        FilterStrategy strategy;
        size_t estimate = 0;
    };
    std::vector<Candidate> cands;
    for (size_t r = 0; r < reps.size(); ++r) {
        for (FilterStrategy st : kAllStrategies) cands.push_back({r, st});
        if (!reps[r].row_filters.empty()) cands.push_back({r, FilterStrategy::Original});
    }
    auto filtered_for = [&](const Candidate& c) {
        return filter_image(reps[c.rep].image, c.strategy, reps[c.rep].row_filters);
    };
    parallel_for(cands.size(), threads, [&](size_t i) {
        cands[i].estimate =
            fast_deflate_size(filtered_for(cands[i]), kEstimateLevel) + reps[cands[i].rep].overhead;
    });
    std::stable_sort(cands.begin(), cands.end(),
                     [](const Candidate& a, const Candidate& b) { return a.estimate < b.estimate; });

    // Small images: compress every candidate optimally, the estimates are
    // too rough to rely on. Otherwise the best few.
    const size_t raw_size = (src_image_bytes(png.image));
    size_t finalists = 1;
    if (raw_size <= kCompressAllBelow) {
        finalists = cands.size();
    } else {
        while (finalists < cands.size() && finalists < options.max_finalists &&
               static_cast<double>(cands[finalists].estimate) <=
                   static_cast<double>(cands[0].estimate) * (1.0 + options.finalist_margin)) {
            ++finalists;
        }
    }

    // Optimal compression of the finalists.
    std::vector<std::vector<uint8_t>> zlib(finalists);
    DeflateOptions deflate = options.deflate;
    deflate.threads = 1;
    parallel_for(finalists, threads,
                 [&](size_t i) { zlib[i] = zlib_compress(filtered_for(cands[i]), deflate); });
    auto total = [&](size_t i) { return zlib[i].size() + reps[cands[i].rep].overhead; };
    size_t best = 0;
    for (size_t i = 1; i < finalists; ++i) {
        if (total(i) < total(best)) best = i;
    }
    const Representation& rep = reps[cands[best].rep];
    result.png = assemble_png(rep.image, png.meta, rep.bkgd, zlib[best]);
    result.description = rep.label + ", " + std::string(strategy_name(cands[best].strategy));

    if (options.verify) {
        DecodedPng check;
        if (std::string err = decode_png(result.png, check); !err.empty()) {
            result.error = "internal error: result does not decode: " + err;
        } else if (!same_pixels(png.image, check.image)) {
            result.error = "internal error: result has different pixels";
        }
    }
    return result;
}

}  // namespace

OptimizeResult optimize_png(std::span<const uint8_t> file, const OptimizeOptions& options) {
    try {
        return optimize(file, options);
    } catch (const std::bad_alloc&) {
        OptimizeResult r;
        r.error = "out of memory";
        return r;
    } catch (const std::exception& e) {
        OptimizeResult r;
        r.error = e.what();
        return r;
    }
}

}  // namespace zr::png
