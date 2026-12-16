// SPDX-License-Identifier: MIT
#include "png/filter.hpp"

#include <algorithm>
#include <array>
#include <memory>
#include <cstdlib>

#include "core/cost_model.hpp"
#include "core/fast_deflate.hpp"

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

// Filters one row with filter `type`. `prev` is the previous unfiltered row
// (all zeros for the first row).
void filter_row(unsigned type, const uint8_t* cur, const uint8_t* prev, size_t n, unsigned bpp,
                uint8_t* out) {
    switch (type) {
        case 0:
            for (size_t i = 0; i < n; ++i) out[i] = cur[i];
            break;
        case 1:
            for (size_t i = 0; i < n; ++i) {
                out[i] = static_cast<uint8_t>(cur[i] - (i >= bpp ? cur[i - bpp] : 0));
            }
            break;
        case 2:
            for (size_t i = 0; i < n; ++i) out[i] = static_cast<uint8_t>(cur[i] - prev[i]);
            break;
        case 3:
            for (size_t i = 0; i < n; ++i) {
                const unsigned left = i >= bpp ? cur[i - bpp] : 0;
                out[i] = static_cast<uint8_t>(cur[i] - ((left + prev[i]) >> 1));
            }
            break;
        default:
            for (size_t i = 0; i < n; ++i) {
                const uint8_t a = i >= bpp ? cur[i - bpp] : 0;
                const uint8_t c = i >= bpp ? prev[i - bpp] : 0;
                out[i] = static_cast<uint8_t>(cur[i] - paeth(a, prev[i], c));
            }
            break;
    }
}

uint64_t abs_sum(const uint8_t* p, size_t n) {
    uint64_t s = 0;
    for (size_t i = 0; i < n; ++i) s += p[i] < 128 ? p[i] : 256u - p[i];
    return s;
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

std::vector<uint8_t> filter_image(const Image& image, FilterStrategy strategy,
                                  std::span<const uint8_t> row_types) {
    if (strategy == FilterStrategy::Original &&
        (row_types.size() != image.height ||
         std::any_of(row_types.begin(), row_types.end(), [](uint8_t t) { return t > 4; }))) {
        strategy = FilterStrategy::MinSum;
    }
    const size_t n = image.row_bytes();
    const unsigned bpp = image.filter_bpp();
    std::vector<uint8_t> out((n + 1) * image.height);
    const std::vector<uint8_t> zeros(n, 0);
    std::vector<uint8_t> trial(n);
    // Incremental: the window of already filtered data before the trial row.
    constexpr size_t kWindow = 16 * 1024;
    std::unique_ptr<FastDeflate> fast;
    std::vector<uint8_t> window;
    if (strategy == FilterStrategy::Incremental) fast = std::make_unique<FastDeflate>(4);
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
            case FilterStrategy::Incremental: {
                const size_t start = y * (n + 1) > kWindow ? y * (n + 1) - kWindow : 0;
                const size_t keep = y * (n + 1) - start;
                window.assign(out.begin() + static_cast<ptrdiff_t>(start),
                              out.begin() + static_cast<ptrdiff_t>(start + keep));
                window.resize(keep + n + 1);
                size_t best = SIZE_MAX;
                for (unsigned t = 0; t < 5; ++t) {
                    window[keep] = static_cast<uint8_t>(t);
                    filter_row(t, cur, prev, n, bpp, window.data() + keep + 1);
                    const size_t s = fast->size(window);
                    if (s < best) {
                        best = s;
                        type = t;
                    }
                }
                break;
            }
            case FilterStrategy::MinSum: {
                uint64_t best = UINT64_MAX;
                for (unsigned t = 0; t < 5; ++t) {
                    filter_row(t, cur, prev, n, bpp, trial.data());
                    const uint64_t s = abs_sum(trial.data(), n);
                    if (s < best) {
                        best = s;
                        type = t;
                    }
                }
                break;
            }
            case FilterStrategy::Entropy: {
                int64_t best = INT64_MIN;
                for (unsigned t = 0; t < 5; ++t) {
                    filter_row(t, cur, prev, n, bpp, trial.data());
                    const int64_t s = order_score(trial.data(), n);
                    if (s > best) {
                        best = s;
                        type = t;
                    }
                }
                break;
            }
        }
        dst[0] = static_cast<uint8_t>(type);
        filter_row(type, cur, prev, n, bpp, dst + 1);
    }
    return out;
}

bool unfilter_rows(std::span<const uint8_t> filtered, size_t row_bytes, uint32_t rows,
                   unsigned bpp, uint8_t* out) {
    const size_t n = row_bytes;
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
