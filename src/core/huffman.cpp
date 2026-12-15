// SPDX-License-Identifier: MIT
#include "core/huffman.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <vector>

namespace zr {

namespace {

struct Leaf {
    uint64_t weight;
    uint16_t symbol;
};

}  // namespace

// Package-merge, formulated as the "coin collector" problem:
//
//   level 0 is the list of leaves sorted by weight. Level k is the merge of the
//   leaves with the packages formed by pairing consecutive items of level k-1.
//   Taking the 2n-2 cheapest items of the top level (k = max_bits-1) gives an
//   optimal length-limited code: a leaf's code length is the number of times it
//   is contained in the selection, counting the leaves inside selected packages.
//
// Because packages are built from consecutive items and merging keeps order,
// the selection at each level is a prefix of that level's list, and the
// selected packages expand to a prefix of the level below. It is therefore
// enough to remember, per level, which list positions hold leaves.
void build_code_lengths(std::span<const uint64_t> freqs, unsigned max_bits,
                        std::span<uint8_t> lengths) {
    assert(lengths.size() == freqs.size());
    assert(freqs.size() >= 2);
    assert(max_bits >= 1 && max_bits <= 16);
    std::fill(lengths.begin(), lengths.end(), uint8_t{0});

    std::vector<Leaf> leaves;
    leaves.reserve(freqs.size());
    for (size_t i = 0; i < freqs.size(); ++i) {
        if (freqs[i] != 0) leaves.push_back({freqs[i], static_cast<uint16_t>(i)});
    }
    const size_t n = leaves.size();
    if (n == 0) return;
    if (n == 1) {
        lengths[leaves[0].symbol] = 1;
        lengths[leaves[0].symbol == 0 ? 1 : 0] = 1;
        return;
    }
    assert(n <= (size_t{1} << max_bits));

    std::stable_sort(leaves.begin(), leaves.end(),
                     [](const Leaf& a, const Leaf& b) { return a.weight < b.weight; });

    const size_t limit = 2 * n - 2;  // never more items are selected at any level
    std::vector<std::vector<uint8_t>> is_leaf(max_bits);
    std::vector<uint64_t> prev(n), cur;
    for (size_t i = 0; i < n; ++i) prev[i] = leaves[i].weight;
    is_leaf[0].assign(n, 1);

    for (unsigned level = 1; level < max_bits; ++level) {
        cur.clear();
        auto& kinds = is_leaf[level];
        kinds.clear();
        const size_t num_packages = prev.size() / 2;
        size_t li = 0, pi = 0;
        while (cur.size() < limit && (li < n || pi < num_packages)) {
            const bool take_leaf =
                pi == num_packages ||
                (li < n && leaves[li].weight <= prev[2 * pi] + prev[2 * pi + 1]);
            if (take_leaf) {
                cur.push_back(leaves[li++].weight);
                kinds.push_back(1);
            } else {
                cur.push_back(prev[2 * pi] + prev[2 * pi + 1]);
                ++pi;
                kinds.push_back(0);
            }
        }
        std::swap(prev, cur);
    }

    size_t take = std::min(limit, is_leaf[max_bits - 1].size());
    assert(take == limit);
    for (unsigned level = max_bits; level-- > 0;) {
        const auto& kinds = is_leaf[level];
        size_t num_leaves = 0;
        for (size_t i = 0; i < take; ++i) num_leaves += kinds[i];
        for (size_t i = 0; i < num_leaves; ++i) ++lengths[leaves[i].symbol];
        take = 2 * (take - num_leaves);
    }
    assert(take == 0);
}

void build_canonical_codes(std::span<const uint8_t> lengths, std::span<uint16_t> codes) {
    assert(codes.size() >= lengths.size());
    std::array<unsigned, 17> count{};
    for (uint8_t len : lengths) ++count[len];
    count[0] = 0;

    std::array<unsigned, 17> next{};
    unsigned code = 0;
    for (unsigned bits = 1; bits <= 16; ++bits) {
        code = (code + count[bits - 1]) << 1;
        next[bits] = code;
    }

    for (size_t sym = 0; sym < lengths.size(); ++sym) {
        const unsigned len = lengths[sym];
        if (len == 0) {
            codes[sym] = 0;
            continue;
        }
        unsigned c = next[len]++;
        unsigned reversed = 0;
        for (unsigned i = 0; i < len; ++i) {
            reversed = (reversed << 1) | (c & 1u);
            c >>= 1;
        }
        codes[sym] = static_cast<uint16_t>(reversed);
    }
}

}  // namespace zr
