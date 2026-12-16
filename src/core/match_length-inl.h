// SPDX-License-Identifier: MIT
// Per-target SIMD match length, for inclusion from Highway per-target code
// (after hwy/highway.h). The include guard toggles once per target.

#if defined(ZR_CORE_MATCH_LENGTH_INL_H_) == defined(HWY_TARGET_TOGGLE)
#ifdef ZR_CORE_MATCH_LENGTH_INL_H_
#undef ZR_CORE_MATCH_LENGTH_INL_H_
#else
#define ZR_CORE_MATCH_LENGTH_INL_H_
#endif

#include <cstddef>
#include <cstdint>

#include "hwy/highway.h"

HWY_BEFORE_NAMESPACE();
namespace zr {
namespace HWY_NAMESPACE {

// Length of the common prefix of a and b, at most max_len. Reads at most max_len
// bytes from each.
HWY_INLINE size_t MatchLengthSimd(const uint8_t* a, const uint8_t* b, size_t max_len) {
    namespace hn = hwy::HWY_NAMESPACE;
    const hn::ScalableTag<uint8_t> d;
    const size_t lanes = hn::Lanes(d);
    size_t i = 0;
    for (; i + lanes <= max_len; i += lanes) {
        const auto diff = hn::Ne(hn::LoadU(d, a + i), hn::LoadU(d, b + i));
        const intptr_t first = hn::FindFirstTrue(d, diff);
        if (first >= 0) return i + static_cast<size_t>(first);
    }
    if (i < max_len) {
        // LoadN zero-fills the lanes beyond the end, so they compare equal.
        const size_t rest = max_len - i;
        const auto diff = hn::Ne(hn::LoadN(d, a + i, rest), hn::LoadN(d, b + i, rest));
        const intptr_t first = hn::FindFirstTrue(d, diff);
        return first >= 0 ? i + static_cast<size_t>(first) : max_len;
    }
    return max_len;
}

}  // namespace HWY_NAMESPACE
}  // namespace zr
HWY_AFTER_NAMESPACE();

#endif  // include guard
