// SPDX-License-Identifier: MIT
//
// PNG row filters and the absolute-sum heuristic, compiled once per SIMD
// target by Highway. Filtering reads only unfiltered input (the row and the
// one above), so every byte is independent: after the first `bpp` bytes,
// which have no left neighbour, whole vectors are filtered at once. Paeth
// needs 9-bit intermediate values and runs on 16-bit lanes.

#include "png/filter_kernels.hpp"

#include <algorithm>
#include <cstdlib>

#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "png/filter_simd.cpp"
#include "hwy/foreach_target.h"  // IWYU pragma: keep
#include "hwy/highway.h"

HWY_BEFORE_NAMESPACE();
namespace zr::png {
namespace HWY_NAMESPACE {
namespace hn = hwy::HWY_NAMESPACE;

inline uint8_t PaethScalar(uint8_t a, uint8_t b, uint8_t c) {
    const int p = int{a} + int{b} - int{c};
    const int pa = std::abs(p - int{a});
    const int pb = std::abs(p - int{b});
    const int pc = std::abs(p - int{c});
    if (pa <= pb && pa <= pc) return a;
    return pb <= pc ? b : c;
}

// Filters bytes [from, n) of a row, one at a time.
void FilterTail(unsigned type, const uint8_t* cur, const uint8_t* prev, size_t from, size_t n,
                unsigned bpp, uint8_t* out) {
    for (size_t i = from; i < n; ++i) {
        const uint8_t a = i >= bpp ? cur[i - bpp] : 0;
        const uint8_t c = i >= bpp ? prev[i - bpp] : 0;
        uint8_t pred = 0;
        switch (type) {
            case 0: pred = 0; break;
            case 1: pred = a; break;
            case 2: pred = prev[i]; break;
            case 3: pred = static_cast<uint8_t>((unsigned{a} + prev[i]) >> 1); break;
            default: pred = PaethScalar(a, prev[i], c); break;
        }
        out[i] = static_cast<uint8_t>(cur[i] - pred);
    }
}

void FilterRow(unsigned type, const uint8_t* HWY_RESTRICT cur, const uint8_t* HWY_RESTRICT prev,
               size_t n, unsigned bpp, uint8_t* HWY_RESTRICT out) {
    if (type == 0) {
        std::copy(cur, cur + n, out);
        return;
    }
    if (type > 4) type = 4;
    const size_t head = std::min<size_t>(bpp, n);
    FilterTail(type, cur, prev, 0, head, bpp, out);
    size_t i = head;
    if (type == 4) {
        const hn::ScalableTag<int16_t> d16;
        const hn::Rebind<uint8_t, decltype(d16)> d8;
        const size_t lanes = hn::Lanes(d16);
        for (; i + lanes <= n; i += lanes) {
            const auto a = hn::PromoteTo(d16, hn::LoadU(d8, cur + i - bpp));
            const auto b = hn::PromoteTo(d16, hn::LoadU(d8, prev + i));
            const auto c = hn::PromoteTo(d16, hn::LoadU(d8, prev + i - bpp));
            const auto bc = hn::Sub(b, c);  // p - a
            const auto ac = hn::Sub(a, c);  // p - b
            const auto pa = hn::Abs(bc);
            const auto pb = hn::Abs(ac);
            const auto pc = hn::Abs(hn::Add(bc, ac));  // p - c
            const auto use_a = hn::And(hn::Le(pa, pb), hn::Le(pa, pc));
            const auto pred = hn::IfThenElse(use_a, a, hn::IfThenElse(hn::Le(pb, pc), b, c));
            hn::StoreU(hn::Sub(hn::LoadU(d8, cur + i), hn::DemoteTo(d8, pred)), d8, out + i);
        }
    } else {
        const hn::ScalableTag<uint8_t> d;
        const size_t lanes = hn::Lanes(d);
        for (; i + lanes <= n; i += lanes) {
            const auto x = hn::LoadU(d, cur + i);
            hn::Vec<decltype(d)> pred;
            if (type == 1) {
                pred = hn::LoadU(d, cur + i - bpp);
            } else if (type == 2) {
                pred = hn::LoadU(d, prev + i);
            } else {
                // floor((left + up) / 2) without overflow
                const auto l = hn::LoadU(d, cur + i - bpp);
                const auto u = hn::LoadU(d, prev + i);
                pred = hn::Add(hn::And(l, u), hn::ShiftRight<1>(hn::Xor(l, u)));
            }
            hn::StoreU(hn::Sub(x, pred), d, out + i);
        }
    }
    FilterTail(type, cur, prev, i, n, bpp, out);
}

uint64_t AbsSum(const uint8_t* HWY_RESTRICT p, size_t n) {
    const hn::ScalableTag<uint8_t> d;
    const hn::RebindToSigned<decltype(d)> di;
    const hn::Repartition<uint64_t, decltype(d)> d64;
    const size_t lanes = hn::Lanes(d);
    auto acc = hn::Zero(d64);
    size_t i = 0;
    for (; i + lanes <= n; i += lanes) {
        // |byte as int8|; -128 stays 0x80, i.e. 128 as unsigned
        const auto v = hn::BitCast(d, hn::Abs(hn::BitCast(di, hn::LoadU(d, p + i))));
        acc = hn::Add(acc, hn::SumsOf8(v));
    }
    uint64_t sum = hn::ReduceSum(d64, acc);
    for (; i < n; ++i) sum += p[i] < 128 ? p[i] : 256u - p[i];
    return sum;
}

}  // namespace HWY_NAMESPACE
}  // namespace zr::png
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace zr::png {

HWY_EXPORT(FilterRow);
HWY_EXPORT(AbsSum);

void filter_row(unsigned type, const uint8_t* cur, const uint8_t* prev, size_t n, unsigned bpp,
                uint8_t* out) {
    HWY_DYNAMIC_DISPATCH(FilterRow)(type, cur, prev, n, bpp, out);
}

uint64_t abs_sum(const uint8_t* p, size_t n) { return HWY_DYNAMIC_DISPATCH(AbsSum)(p, n); }

}  // namespace zr::png
#endif  // HWY_ONCE
