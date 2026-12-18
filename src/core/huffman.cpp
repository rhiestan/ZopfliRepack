// SPDX-License-Identifier: MIT
#include "core/huffman.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <utility>

namespace zr {

namespace {

struct Leaf {
    uint64_t weight;
    uint16_t symbol;
};

constexpr size_t kMaxSymbols = 512;

// Unlimited Huffman code lengths for leaves sorted by weight, with the
// two-queue method: leaves and internal nodes are both consumed in order of
// weight, leaves first on ties. Returns the maximum code length.
unsigned huffman_lengths(std::span<const Leaf> leaves, std::span<uint8_t> lengths) {
    const size_t n = leaves.size();
    std::array<uint64_t, kMaxSymbols> node_weight;
    std::array<uint16_t, 2 * kMaxSymbols> parent;  // leaves 0..n-1, then nodes n..
    size_t li = 0, ni = 0, num_nodes = 0;
    auto pop = [&]() -> std::pair<uint64_t, size_t> {
        if (li < n && (ni == num_nodes || leaves[li].weight <= node_weight[ni])) {
            const size_t id = li;
            return {leaves[li++].weight, id};
        }
        const size_t id = n + ni;
        return {node_weight[ni++], id};
    };
    for (size_t k = 0; k + 1 < n; ++k) {
        const auto [wa, a] = pop();
        const auto [wb, b] = pop();
        node_weight[num_nodes] = wa + wb;
        parent[a] = parent[b] = static_cast<uint16_t>(n + num_nodes);
        ++num_nodes;
    }
    // Depths: the root is the last node; parents always come after children.
    std::array<uint8_t, kMaxSymbols> node_depth;
    node_depth[num_nodes - 1] = 0;
    for (size_t k = num_nodes - 1; k-- > 0;) {
        node_depth[k] = static_cast<uint8_t>(node_depth[parent[n + k] - n] + 1);
    }
    unsigned max_len = 0;
    for (size_t i = 0; i < n; ++i) {
        const unsigned len = node_depth[parent[i] - n] + 1u;
        lengths[leaves[i].symbol] = static_cast<uint8_t>(len);
        max_len = std::max(max_len, len);
    }
    return max_len;
}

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

    assert(freqs.size() <= kMaxSymbols);
    std::array<Leaf, kMaxSymbols> leaf_store;
    size_t n = 0;
    for (size_t i = 0; i < freqs.size(); ++i) {
        if (freqs[i] != 0) leaf_store[n++] = {freqs[i], static_cast<uint16_t>(i)};
    }
    const std::span<Leaf> leaves(leaf_store.data(), n);
    if (n == 0) return;
    if (n == 1) {
        lengths[leaves[0].symbol] = 1;
        lengths[leaves[0].symbol == 0 ? 1 : 0] = 1;
        return;
    }
    assert(n <= (size_t{1} << max_bits));

    // Ties are broken by symbol, which keeps the result deterministic.
    std::sort(leaves.begin(), leaves.end(), [](const Leaf& a, const Leaf& b) {
        return a.weight != b.weight ? a.weight < b.weight : a.symbol < b.symbol;
    });

    // An unlimited Huffman code is optimal whenever it fits the limit, which is
    // the common case; package-merge is only needed when it does not.
    if (huffman_lengths(leaves, lengths) <= max_bits) return;
    std::fill(lengths.begin(), lengths.end(), uint8_t{0});

    // Fixed-size storage: this runs very often (block size searches), and
    // every list holds at most 2n - 2 < 2 * kMaxSymbols items.
    const size_t limit = 2 * n - 2;  // never more items are selected at any level
    constexpr size_t kMaxItems = 2 * kMaxSymbols;
    std::array<std::array<uint8_t, kMaxItems>, 16> is_leaf;
    std::array<size_t, 16> level_size{};
    std::array<uint64_t, kMaxItems> buf_a, buf_b;
    uint64_t* prev = buf_a.data();
    uint64_t* cur = buf_b.data();
    size_t prev_size = n;
    for (size_t i = 0; i < n; ++i) {
        prev[i] = leaves[i].weight;
        is_leaf[0][i] = 1;
    }
    level_size[0] = n;

    for (unsigned level = 1; level < max_bits; ++level) {
        uint8_t* kinds = is_leaf[level].data();
        size_t size = 0;
        const size_t num_packages = prev_size / 2;
        size_t li = 0, pi = 0;
        while (size < limit && (li < n || pi < num_packages)) {
            const bool take_leaf =
                pi == num_packages ||
                (li < n && leaves[li].weight <= prev[2 * pi] + prev[2 * pi + 1]);
            if (take_leaf) {
                cur[size] = leaves[li++].weight;
                kinds[size++] = 1;
            } else {
                cur[size] = prev[2 * pi] + prev[2 * pi + 1];
                ++pi;
                kinds[size++] = 0;
            }
        }
        level_size[level] = size;
        std::swap(prev, cur);
        prev_size = size;
    }

    size_t take = std::min(limit, level_size[max_bits - 1]);
    assert(take == limit);
    for (unsigned level = max_bits; level-- > 0;) {
        const uint8_t* kinds = is_leaf[level].data();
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
