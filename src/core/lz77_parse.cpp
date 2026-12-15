// SPDX-License-Identifier: MIT
//
// This file is compiled once per SIMD target by Highway (foreach_target.h
// re-includes it); HWY_DYNAMIC_DISPATCH selects the best version at run time.

#include "core/lz77_parse.hpp"

#include <algorithm>

#include "core/deflate_tables.hpp"
#include "core/hash_chain.hpp"

#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "core/lz77_parse.cpp"
#include "hwy/foreach_target.h"  // IWYU pragma: keep
#include "hwy/highway.h"

HWY_BEFORE_NAMESPACE();
namespace zr {
namespace HWY_NAMESPACE {
namespace hn = hwy::HWY_NAMESPACE;

HWY_INLINE size_t MatchLengthSimd(const uint8_t* a, const uint8_t* b, size_t max_len) {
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

size_t MatchLength(const uint8_t* a, const uint8_t* b, size_t max_len) {
    return MatchLengthSimd(a, b, max_len);
}

// Class instead of lambdas: GCC does not propagate the target attributes set by
// HWY_BEFORE_NAMESPACE into lambda bodies.
class LazyParser {
public:
    LazyParser(const uint8_t* data, size_t size, const LazyParseParams& params,
               std::vector<Token>& out)
        : data_(data), size_(size), params_(params), out_(out) {}

    void run() {
        size_t pos = 0;
        while (pos < size_) {
            unsigned dist = 0;
            unsigned len = find(pos, dist);
            insert(pos);
            if (len == 0) {
                out_.push_back(Token::literal(data_[pos]));
                ++pos;
                continue;
            }
            // Lazy evaluation: prefer a literal followed by a longer match.
            while (len < params_.nice_length && pos + 1 < size_) {
                unsigned next_dist = 0;
                const unsigned next_len = find(pos + 1, next_dist);
                if (next_len <= len) break;
                out_.push_back(Token::literal(data_[pos]));
                ++pos;
                insert(pos);
                len = next_len;
                dist = next_dist;
            }
            out_.push_back(Token::match(len, dist));
            for (size_t k = pos + 1; k < pos + len; ++k) insert(k);
            pos += len;
        }
    }

private:
    void insert(size_t pos) {
        if (pos + deflate::kMinMatch <= size_) chain_.insert(data_, static_cast<int64_t>(pos));
    }

    // Longest match at `pos` within the window, or 0 if none of length >= 3.
    unsigned find(size_t pos, unsigned& best_dist) {
        if (pos + deflate::kMinMatch > size_) return 0;
        const size_t max_len = std::min<size_t>(deflate::kMaxMatch, size_ - pos);
        size_t best = deflate::kMinMatch - 1;
        int64_t cand = chain_.head(HashChain::hash(data_ + pos));
        for (unsigned budget = params_.max_chain; cand >= 0 && budget > 0; --budget) {
            const size_t dist = pos - static_cast<size_t>(cand);
            if (dist > deflate::kWindowSize) break;
            const uint8_t* c = data_ + cand;
            // best < max_len here, so data_[pos + best] is in bounds.
            if (c[best] == data_[pos + best]) {
                const size_t len = MatchLengthSimd(c, data_ + pos, max_len);
                if (len > best) {
                    best = len;
                    best_dist = static_cast<unsigned>(dist);
                    if (len >= max_len || len >= params_.nice_length) break;
                }
            }
            cand = chain_.prev(cand);
        }
        return best >= deflate::kMinMatch ? static_cast<unsigned>(best) : 0u;
    }

    const uint8_t* data_;
    size_t size_;
    LazyParseParams params_;
    std::vector<Token>& out_;
    HashChain chain_;
};

void ParseLazy(const uint8_t* data, size_t size, const LazyParseParams& params,
               std::vector<Token>& out) {
    LazyParser(data, size, params, out).run();
}

}  // namespace HWY_NAMESPACE
}  // namespace zr
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace zr {

HWY_EXPORT(MatchLength);
HWY_EXPORT(ParseLazy);

size_t match_length(const uint8_t* a, const uint8_t* b, size_t max_len) {
    return HWY_DYNAMIC_DISPATCH(MatchLength)(a, b, max_len);
}

void parse_lazy(const uint8_t* data, size_t size, const LazyParseParams& params,
                std::vector<Token>& out) {
    HWY_DYNAMIC_DISPATCH(ParseLazy)(data, size, params, out);
}

}  // namespace zr
#endif  // HWY_ONCE
