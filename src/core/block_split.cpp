// SPDX-License-Identifier: MIT
//
// Block splitting in two stages:
//
// 1. Segmentation. Candidate boundaries lie on a grid of token indices. With
//    prefix histograms at every grid point, the size of any candidate block can
//    be estimated in O(alphabet) from its symbol entropy plus a header model.
//    A dynamic program then finds the segmentation with the smallest estimated
//    total, considering all blocks of up to kMaxSpanCells cells.
// 2. Merging. The estimate cannot see header details, the fixed code or stored
//    blocks, so adjacent blocks are merged greedily, best gain first, as long as
//    the exact encoded size goes down.

#include "core/block_split.hpp"

#include <algorithm>
#include <array>
#include <limits>

#include "core/block_writer.hpp"
#include "core/cost_model.hpp"

namespace zr {

using namespace deflate;

namespace {

constexpr size_t kMinCellTokens = 128;
constexpr size_t kMaxCells = 1024;
constexpr size_t kMaxSpanCells = 128;
constexpr size_t kNumSymbols = kNumUsableLitLenSymbols + kNumUsableDistSymbols;

// Header size model for a dynamic block, in bits: a fixed part plus a few bits
// per used symbol for its code length.
constexpr int64_t kHeaderBaseBits = 64;
constexpr int64_t kHeaderBitsPerSymbol16 = 3 * 16 + 8;  // 3.5 bits, in 1/16 bits

// Symbol counts of one cell, stored sparsely.
struct CellEntry {
    uint16_t symbol;  // litlen symbols, then kNumUsableLitLenSymbols + distance symbol
    uint32_t count;
};

struct Cells {
    std::vector<uint32_t> first;  // index into entries, one per cell plus end
    std::vector<CellEntry> entries;
    std::vector<uint64_t> extra_bits;
};

Cells build_cells(std::span<const Token> tokens, size_t cell, size_t cells) {
    Cells c;
    std::array<uint32_t, kNumSymbols> count{};
    for (size_t i = 0; i < cells; ++i) {
        c.first.push_back(static_cast<uint32_t>(c.entries.size()));
        uint64_t extra = 0;
        const size_t last = std::min(tokens.size(), (i + 1) * cell);
        for (size_t t = i * cell; t < last; ++t) {
            const Token tok = tokens[t];
            if (tok.is_literal()) {
                ++count[tok.litlen];
            } else {
                ++count[length_symbol(tok.litlen)];
                ++count[kNumUsableLitLenSymbols + dist_symbol(tok.dist)];
                extra += length_extra_bits(tok.litlen) + dist_extra_bits(tok.dist);
            }
        }
        for (size_t s = 0; s < kNumSymbols; ++s) {
            if (count[s]) c.entries.push_back({static_cast<uint16_t>(s), count[s]});
            count[s] = 0;
        }
        c.extra_bits.push_back(extra);
    }
    c.first.push_back(static_cast<uint32_t>(c.entries.size()));
    return c;
}

// Running size estimate (1/4096 bits) of a block that grows cell by cell:
// symbol entropy plus extra bits plus a header model.
class BlockEstimate {
public:
    void clear() {
        for (uint16_t s : touched_) count_[s] = 0;
        touched_.clear();
        sum_xlogx_ = 0;
        ll_total_ = 1;  // the end-of-block symbol
        d_total_ = 0;
        extra_bits_ = 0;
    }

    void add_cell(const Cells& cells, size_t i) {
        for (uint32_t e = cells.first[i]; e < cells.first[i + 1]; ++e) {
            const CellEntry& entry = cells.entries[e];
            uint32_t& c = count_[entry.symbol];
            if (c == 0) touched_.push_back(entry.symbol);
            sum_xlogx_ += xlog2x_fixed(c + entry.count) - xlog2x_fixed(c);
            c += entry.count;
            (entry.symbol < kNumUsableLitLenSymbols ? ll_total_ : d_total_) += entry.count;
        }
        extra_bits_ += cells.extra_bits[i];
    }

    [[nodiscard]] int64_t bits() const {
        const int64_t data = xlog2x_fixed(ll_total_) + xlog2x_fixed(d_total_) - sum_xlogx_;
        const int64_t used = static_cast<int64_t>(touched_.size()) + 1;
        const int64_t header =
            kHeaderBaseBits * kCostOneBit + used * kHeaderBitsPerSymbol16 * (kCostOneBit / 16);
        return data + static_cast<int64_t>(extra_bits_) * kCostOneBit + header;
    }

private:
    std::array<uint32_t, kNumSymbols> count_{};
    std::vector<uint16_t> touched_;
    int64_t sum_xlogx_ = 0;
    uint64_t ll_total_ = 1, d_total_ = 0, extra_bits_ = 0;
};

std::vector<size_t> segment(std::span<const Token> tokens) {
    const size_t n = tokens.size();
    const size_t cell = std::max(kMinCellTokens, (n + kMaxCells - 1) / kMaxCells);
    const size_t cells = (n + cell - 1) / cell;
    const Cells cell_data = build_cells(tokens, cell, cells);

    std::vector<int64_t> best(cells + 1, std::numeric_limits<int64_t>::max());
    std::vector<size_t> from(cells + 1, 0);
    best[0] = 0;
    BlockEstimate block;
    for (size_t k = 1; k <= cells; ++k) {
        // Candidate blocks ending at cell k, growing backwards one cell at a time.
        const size_t lo = k > kMaxSpanCells ? k - kMaxSpanCells : 0;
        block.clear();
        for (size_t i = k; i-- > lo;) {
            block.add_cell(cell_data, i);
            const int64_t c = best[i] + block.bits();
            if (c < best[k]) {
                best[k] = c;
                from[k] = i;
            }
        }
    }

    std::vector<size_t> ends;
    for (size_t k = cells; k > 0; k = from[k]) ends.push_back(std::min(n, k * cell));
    std::reverse(ends.begin(), ends.end());
    return ends;
}

}  // namespace

uint64_t block_bits(std::span<const Token> tokens) {
    const SymbolCounts counts = SymbolCounts::of(tokens);
    size_t bytes = 0;
    for (Token t : tokens) bytes += t.span_length();
    return std::min({fixed_block_bits(counts), dynamic_block_bits(counts),
                     stored_block_bits(0, bytes)});
}

uint64_t split_bits(std::span<const Token> tokens, std::span<const size_t> block_ends) {
    uint64_t total = 0;
    size_t begin = 0;
    for (size_t end : block_ends) {
        total += block_bits(tokens.subspan(begin, end - begin));
        begin = end;
    }
    return total;
}

std::vector<size_t> segment_blocks(std::span<const Token> tokens) {
    if (tokens.empty()) return {};
    return segment(tokens);
}

std::vector<size_t> split_blocks(std::span<const Token> tokens) {
    std::vector<size_t> ends = segment_blocks(tokens);
    merge_blocks(tokens, ends);
    return ends;
}

void merge_blocks(std::span<const Token> tokens, std::vector<size_t>& ends) {
    if (ends.size() < 2) return;
    // Greedy merging on exact sizes. cost[i] is block i; gain[i] the saving of
    // merging blocks i and i+1.
    auto begin_of = [&](size_t i) { return i == 0 ? size_t{0} : ends[i - 1]; };
    auto bits_of = [&](size_t first, size_t last_end) {
        return static_cast<int64_t>(block_bits(tokens.subspan(first, last_end - first)));
    };
    std::vector<int64_t> cost(ends.size());
    for (size_t i = 0; i < ends.size(); ++i) cost[i] = bits_of(begin_of(i), ends[i]);
    std::vector<int64_t> gain(ends.size(), 0);
    auto update_gain = [&](size_t i) {
        if (i + 1 < ends.size()) {
            gain[i] = cost[i] + cost[i + 1] - bits_of(begin_of(i), ends[i + 1]);
        }
    };
    for (size_t i = 0; i + 1 < ends.size(); ++i) update_gain(i);

    while (ends.size() > 1) {
        size_t best = 0;
        for (size_t i = 1; i + 1 < ends.size(); ++i) {
            if (gain[i] > gain[best]) best = i;
        }
        if (gain[best] <= 0) break;
        cost[best] = cost[best] + cost[best + 1] - gain[best];
        ends.erase(ends.begin() + static_cast<std::ptrdiff_t>(best));
        cost.erase(cost.begin() + static_cast<std::ptrdiff_t>(best) + 1);
        gain.erase(gain.begin() + static_cast<std::ptrdiff_t>(best) + 1);
        gain.back() = 0;
        update_gain(best);
        if (best > 0) update_gain(best - 1);
    }
}

}  // namespace zr
