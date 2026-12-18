// SPDX-License-Identifier: MIT
#include "png/filter.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>

#include "core/cost_model.hpp"
#include "core/fast_deflate.hpp"
#include "png/filter_kernels.hpp"
#include "core/thread_pool.hpp"

namespace zr::png {

namespace {

inline uint8_t paeth(uint8_t a, uint8_t b, uint8_t c) {
    const int p = int{a} + int{b} - int{c};
    const int pa = std::abs(p - int{a});
    const int pb = std::abs(p - int{b});
    const int pc = std::abs(p - int{c});
    if (pa <= pb && pa <= pc) return a;
    return pb <= pc ? b : c;
}

// Larger is better: sum of c*log2(c) over the byte histogram (the row's
// entropy in bits is n*log2(n) minus this).
int64_t order_score(const uint8_t* p, size_t n) {
    std::array<uint32_t, 256> hist{};
    for (size_t i = 0; i < n; ++i) ++hist[p[i]];
    int64_t s = 0;
    for (uint32_t c : hist) s += xlog2x_fixed(c);
    return s;
}

}  // namespace

std::string_view strategy_name(FilterStrategy s) {
    switch (s) {
        case FilterStrategy::None: return "none";
        case FilterStrategy::Sub: return "sub";
        case FilterStrategy::Up: return "up";
        case FilterStrategy::Average: return "average";
        case FilterStrategy::Paeth: return "paeth";
        case FilterStrategy::MinSum: return "minsum";
        case FilterStrategy::Entropy: return "entropy";
        case FilterStrategy::Incremental: return "incremental";
        case FilterStrategy::Original: return "original";
    }
    return "?";
}

namespace {

// The filter type a per-row heuristic picks for row `cur` (MinSum or Entropy).
unsigned choose_by_heuristic(FilterStrategy strategy, const uint8_t* cur, const uint8_t* prev,
                             size_t n, unsigned bpp, uint8_t* trial) {
    unsigned type = 0;
    if (strategy == FilterStrategy::MinSum) {
        uint64_t best = UINT64_MAX;
        for (unsigned t = 0; t < 5; ++t) {
            filter_row(t, cur, prev, n, bpp, trial);
            if (const uint64_t s = abs_sum(trial, n); s < best) {
                best = s;
                type = t;
            }
        }
    } else {
        int64_t best = INT64_MIN;
        for (unsigned t = 0; t < 5; ++t) {
            filter_row(t, cur, prev, n, bpp, trial);
            if (const int64_t s = order_score(trial, n); s > best) {
                best = s;
                type = t;
            }
        }
    }
    return type;
}

// Incremental: each row takes the filter with which the last kWindow bytes of
// filtered data plus the row compress best (fast compressor). The image is cut
// into bands of about kBandBytes, filtered in parallel: a band starts from a
// window of the rows above filtered by MinSum. The result does not depend on
// the number of threads.
void filter_incremental(const Image& image, uint8_t* out, ThreadPool* pool) {
    constexpr size_t kWindow = 16 * 1024;
    constexpr size_t kBandBytes = 256 * 1024;
    const size_t n = image.row_bytes();
    const size_t stride = n + 1;
    const unsigned bpp = image.filter_bpp();
    const uint32_t band_rows = static_cast<uint32_t>(std::max<size_t>(1, kBandBytes / stride));
    const uint32_t bands = (image.height + band_rows - 1) / band_rows;
    const std::vector<uint8_t> zeros(n, 0);
    auto row = [&](uint32_t y) { return image.row(y); };
    auto above = [&](uint32_t y) { return y > 0 ? image.row(y - 1) : zeros.data(); };

    parallel_for(pool, bands, [&](size_t band) {
        const uint32_t y0 = static_cast<uint32_t>(band) * band_rows;
        const uint32_t y1 = std::min(image.height, y0 + band_rows);
        std::vector<uint8_t> trial(n);

        // Window seed: MinSum-filtered rows just above the band.
        std::vector<uint8_t> seed;
        uint32_t ys = y0;
        while (ys > 0 && (y0 - ys) * stride < kWindow) --ys;
        for (uint32_t y = ys; y < y0; ++y) {
            const unsigned t =
                choose_by_heuristic(FilterStrategy::MinSum, row(y), above(y), n, bpp, trial.data());
            seed.push_back(static_cast<uint8_t>(t));
            seed.resize(seed.size() + n);
            filter_row(t, row(y), above(y), n, bpp, seed.data() + seed.size() - n);
        }

        FastDeflate fast(4);
        std::vector<uint8_t> window;
        const uint8_t* band_out = out + size_t{y0} * stride;
        for (uint32_t y = y0; y < y1; ++y) {
            const size_t own = size_t{y - y0} * stride;
            window.clear();
            if (own < kWindow && !seed.empty()) {
                const size_t take = std::min(seed.size(), kWindow - own);
                window.insert(window.end(), seed.end() - static_cast<ptrdiff_t>(take), seed.end());
            }
            const size_t from = own > kWindow ? own - kWindow : 0;
            window.insert(window.end(), band_out + from, band_out + own);
            const size_t keep = window.size();
            window.resize(keep + stride);
            size_t best = SIZE_MAX;
            unsigned type = 0;
            for (unsigned t = 0; t < 5; ++t) {
                window[keep] = static_cast<uint8_t>(t);
                filter_row(t, row(y), above(y), n, bpp, window.data() + keep + 1);
                if (const size_t s = fast.size(window); s < best) {
                    best = s;
                    type = t;
                }
            }
            uint8_t* dst = out + size_t{y} * stride;
            dst[0] = static_cast<uint8_t>(type);
            filter_row(type, row(y), above(y), n, bpp, dst + 1);
        }
    });
}

}  // namespace

std::vector<uint8_t> filter_image(const Image& image, FilterStrategy strategy,
                                  std::span<const uint8_t> row_types, ThreadPool* pool) {
    if (strategy == FilterStrategy::Original &&
        (row_types.size() != image.height ||
         std::any_of(row_types.begin(), row_types.end(), [](uint8_t t) { return t > 4; }))) {
        strategy = FilterStrategy::MinSum;
    }
    const size_t n = image.row_bytes();
    const unsigned bpp = image.filter_bpp();
    std::vector<uint8_t> out((n + 1) * image.height);
    if (strategy == FilterStrategy::Incremental) {
        filter_incremental(image, out.data(), pool);
        return out;
    }
    const std::vector<uint8_t> zeros(n, 0);
    std::vector<uint8_t> trial(n);
    for (uint32_t y = 0; y < image.height; ++y) {
        const uint8_t* cur = image.row(y);
        const uint8_t* prev = y > 0 ? image.row(y - 1) : zeros.data();
        uint8_t* dst = out.data() + y * (n + 1);
        unsigned type = 0;
        switch (strategy) {
            case FilterStrategy::None: type = 0; break;
            case FilterStrategy::Sub: type = 1; break;
            case FilterStrategy::Up: type = 2; break;
            case FilterStrategy::Average: type = 3; break;
            case FilterStrategy::Paeth: type = 4; break;
            case FilterStrategy::Original: type = row_types[y]; break;
            case FilterStrategy::MinSum:
            case FilterStrategy::Entropy:
                type = choose_by_heuristic(strategy, cur, prev, n, bpp, trial.data());
                break;
            case FilterStrategy::Incremental: break;  // handled above
        }
        dst[0] = static_cast<uint8_t>(type);
        filter_row(type, cur, prev, n, bpp, dst + 1);
    }
    return out;
}

bool unfilter_rows(std::span<const uint8_t> filtered, size_t row_bytes, uint32_t rows,
                   unsigned bpp, uint8_t* out) {
    const size_t n = row_bytes;
    if (filtered.size() / (n + 1) < rows) return false;  // the caller sizes it; stay safe
    const std::vector<uint8_t> zeros(n, 0);
    for (uint32_t y = 0; y < rows; ++y) {
        const uint8_t* src = filtered.data() + y * (n + 1);
        const unsigned type = src[0];
        ++src;
        uint8_t* cur = out + y * n;
        const uint8_t* prev = y > 0 ? out + (y - 1) * n : zeros.data();
        switch (type) {
            case 0:
                for (size_t i = 0; i < n; ++i) cur[i] = src[i];
                break;
            case 1:
                for (size_t i = 0; i < n; ++i) {
                    cur[i] = static_cast<uint8_t>(src[i] + (i >= bpp ? cur[i - bpp] : 0));
                }
                break;
            case 2:
                for (size_t i = 0; i < n; ++i) cur[i] = static_cast<uint8_t>(src[i] + prev[i]);
                break;
            case 3:
                for (size_t i = 0; i < n; ++i) {
                    const unsigned left = i >= bpp ? cur[i - bpp] : 0;
                    cur[i] = static_cast<uint8_t>(src[i] + ((left + prev[i]) >> 1));
                }
                break;
            case 4:
                for (size_t i = 0; i < n; ++i) {
                    const uint8_t a = i >= bpp ? cur[i - bpp] : 0;
                    const uint8_t c = i >= bpp ? prev[i - bpp] : 0;
                    cur[i] = static_cast<uint8_t>(src[i] + paeth(a, prev[i], c));
                }
                break;
            default: return false;
        }
    }
    return true;
}

}  // namespace zr::png
