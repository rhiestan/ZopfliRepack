// SPDX-License-Identifier: MIT
#include "core/cost_model.hpp"

#include <bit>
#include <cassert>
#include <span>
#include <vector>

namespace zr {

using namespace deflate;

int32_t log2_fixed(uint64_t x) {
    assert(x >= 1);
    const int msb = static_cast<int>(std::bit_width(x)) - 1;
    // Mantissa in [1, 2) as Q1.31.
    uint64_t m = msb >= 31 ? x >> (msb - 31) : x << (31 - msb);
    int32_t result = msb << kCostShift;
    // Each squaring of the mantissa reveals the next fractional bit of log2.
    for (int bit = kCostShift - 1; bit >= 0; --bit) {
        m = (m * m) >> 31;  // m < 2^32, so m * m < 2^64
        if (m >= (uint64_t{1} << 32)) {
            m >>= 1;
            result += int32_t{1} << bit;
        }
    }
    return result;
}

int64_t xlog2x_fixed(uint64_t x) {
    if (x <= 1) return 0;
    static const std::vector<int64_t> table = [] {
        std::vector<int64_t> t(size_t{1} << 16);
        for (size_t i = 1; i < t.size(); ++i) t[i] = static_cast<int64_t>(i) * log2_fixed(i);
        return t;
    }();
    if (x < table.size()) return table[x];
    return static_cast<int64_t>(x) * log2_fixed(x);
}

namespace {

// -log2(count / total), with count 0 treated as 0.5. Doubling both avoids fractions.
void entropy_costs(std::span<const uint64_t> counts, std::span<int32_t> out) {
    assert(out.size() == counts.size());
    uint64_t total = 0;
    for (uint64_t c : counts) total += c;
    if (total == 0) total = 1;
    const int32_t log_total = log2_fixed(total);
    for (size_t s = 0; s < counts.size(); ++s) {
        out[s] = log_total - (counts[s] ? log2_fixed(counts[s]) : 0);
    }
}

void fill_lengths(const int32_t* litlen_cost, CostModel& m) {
    for (unsigned len = kMinMatch; len <= kMaxMatch; ++len) {
        m.length[len] = litlen_cost[length_symbol(len)] +
                        static_cast<int32_t>(length_extra_bits(len)) * kCostOneBit;
    }
}

}  // namespace

CostModel CostModel::fixed() {
    CostModel m;
    std::array<int32_t, kNumLitLenSymbols> ll{};
    for (unsigned s = 0; s < kNumLitLenSymbols; ++s) {
        ll[s] = static_cast<int32_t>(fixed_litlen_bits(s)) * kCostOneBit;
    }
    for (unsigned b = 0; b < 256; ++b) m.literal[b] = ll[b];
    fill_lengths(ll.data(), m);
    for (unsigned s = 0; s < kNumUsableDistSymbols; ++s) {
        m.dist[s] = static_cast<int32_t>(kFixedDistBits + kDistExtraBits[s]) * kCostOneBit;
    }
    return m;
}

CostModel CostModel::from_counts(const SymbolCounts& counts) {
    CostModel m;
    std::array<int32_t, kNumLitLenSymbols> ll{};
    entropy_costs(std::span(counts.litlen).first(kNumUsableLitLenSymbols),
                  std::span(ll).first(kNumUsableLitLenSymbols));
    std::array<int32_t, kNumDistSymbols> d{};
    entropy_costs(std::span(counts.dist).first(kNumUsableDistSymbols),
                  std::span(d).first(kNumUsableDistSymbols));

    for (unsigned b = 0; b < 256; ++b) m.literal[b] = ll[b];
    fill_lengths(ll.data(), m);
    for (unsigned s = 0; s < kNumUsableDistSymbols; ++s) {
        m.dist[s] = d[s] + static_cast<int32_t>(kDistExtraBits[s]) * kCostOneBit;
    }
    return m;
}

}  // namespace zr
