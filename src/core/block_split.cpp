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
// 3. Refinement on exact sizes: each block is split at its best point while
//    that helps, every boundary moves to its best position between its
//    neighbours, and blocks are merged again. Exact sizes of arbitrary token
//    ranges come from prefix histograms at checkpoints, so each evaluation
//    costs one header construction rather than a pass over the tokens.

#include "core/block_split.hpp"

#include <algorithm>
#include <array>
#include <limits>

#include "core/block_writer.hpp"
#include "core/cost_model.hpp"
#include "core/thread_pool.hpp"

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

std::vector<size_t> segment(std::span<const Token> tokens, ThreadPool* pool) {
    const size_t n = tokens.size();
    const size_t cell = std::max(kMinCellTokens, (n + kMaxCells - 1) / kMaxCells);
    const size_t cells = (n + cell - 1) / cell;
    const Cells cell_data = build_cells(tokens, cell, cells);

    // est[(k - 1) * kMaxSpanCells + j]: estimate of the block of cells
    // [k - 1 - j, k). Independent per k, so computed in parallel.
    std::vector<int64_t> est(cells * kMaxSpanCells);
    constexpr size_t kRowsPerTask = 32;
    parallel_for(pool, (cells + kRowsPerTask - 1) / kRowsPerTask, [&](size_t task) {
        BlockEstimate block;
        const size_t last = std::min(cells, (task + 1) * kRowsPerTask);
        for (size_t k = task * kRowsPerTask + 1; k <= last; ++k) {
            const size_t lo = k > kMaxSpanCells ? k - kMaxSpanCells : 0;
            block.clear();
            for (size_t i = k; i-- > lo;) {
                block.add_cell(cell_data, i);
                est[(k - 1) * kMaxSpanCells + (k - 1 - i)] = block.bits();
            }
        }
    });

    std::vector<int64_t> best(cells + 1, std::numeric_limits<int64_t>::max());
    std::vector<size_t> from(cells + 1, 0);
    best[0] = 0;
    for (size_t k = 1; k <= cells; ++k) {
        const size_t lo = k > kMaxSpanCells ? k - kMaxSpanCells : 0;
        for (size_t i = k; i-- > lo;) {
            const int64_t c = best[i] + est[(k - 1) * kMaxSpanCells + (k - 1 - i)];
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

uint64_t split_bits(std::span<const Token> tokens, std::span<const size_t> block_ends,
                    ThreadPool* pool) {
    std::vector<uint64_t> bits(block_ends.size());
    parallel_for(pool, block_ends.size(), [&](size_t i) {
        const size_t begin = i == 0 ? 0 : block_ends[i - 1];
        bits[i] = block_bits(tokens.subspan(begin, block_ends[i] - begin));
    });
    uint64_t total = 0;
    for (uint64_t b : bits) total += b;
    return total;
}

std::vector<size_t> segment_blocks(std::span<const Token> tokens, ThreadPool* pool) {
    if (tokens.empty()) return {};
    return segment(tokens, pool);
}

namespace {

// Exact block sizes of token ranges, from prefix histograms every
// kCheckpoint tokens.
class RangeSizer {
public:
    explicit RangeSizer(std::span<const Token> tokens) : tokens_(tokens) {
        const size_t points = tokens.size() / kCheckpoint + 1;
        prefix_.assign(points * kNumSymbols, 0);
        extra_.assign(points, 0);
        bytes_.assign(points, 0);
        std::array<uint32_t, kNumSymbols> count{};
        uint64_t extra = 0, bytes = 0;
        for (size_t i = 0; i <= tokens.size(); ++i) {
            if (i % kCheckpoint == 0) {
                const size_t c = i / kCheckpoint;
                std::copy(count.begin(), count.end(), prefix_.begin() + static_cast<ptrdiff_t>(c * kNumSymbols));
                extra_[c] = extra;
                bytes_[c] = bytes;
            }
            if (i == tokens.size()) break;
            const Token t = tokens[i];
            ++count[symbol_a(t)];
            if (!t.is_literal()) {
                ++count[kNumUsableLitLenSymbols + dist_symbol(t.dist)];
                extra += length_extra_bits(t.litlen) + dist_extra_bits(t.dist);
            }
            bytes += t.span_length();
        }
    }

    // Exact size in bits of tokens[a, b) as one block (see block_bits), or
    // with `quick` a close upper bound that is much faster to compute.
    uint64_t bits(size_t a, size_t b, bool quick = false) const {
        if (a == b) return 0;
        SymbolCounts c;
        uint64_t bytes = 0;
        const size_t ca = (a + kCheckpoint - 1) / kCheckpoint;
        const size_t cb = b / kCheckpoint;
        if (ca < cb) {
            const uint32_t* pa = &prefix_[ca * kNumSymbols];
            const uint32_t* pb = &prefix_[cb * kNumSymbols];
            for (size_t s = 0; s < kNumUsableLitLenSymbols; ++s) c.litlen[s] = pb[s] - pa[s];
            for (size_t s = 0; s < kNumUsableDistSymbols; ++s) {
                c.dist[s] = pb[kNumUsableLitLenSymbols + s] - pa[kNumUsableLitLenSymbols + s];
            }
            c.extra_bits = extra_[cb] - extra_[ca];
            bytes = bytes_[cb] - bytes_[ca];
            for (size_t i = a; i < ca * kCheckpoint; ++i) add(c, bytes, tokens_[i]);
            for (size_t i = cb * kCheckpoint; i < b; ++i) add(c, bytes, tokens_[i]);
        } else {
            for (size_t i = a; i < b; ++i) add(c, bytes, tokens_[i]);
        }
        c.litlen[kEndOfBlock] = 1;
        const uint64_t dynamic = quick ? dynamic_block_bits_estimate(c) : dynamic_block_bits(c);
        return std::min({fixed_block_bits(c), dynamic, stored_block_bits(0, bytes)});
    }

private:
    static constexpr size_t kCheckpoint = 256;

    static size_t symbol_a(Token t) {
        return t.is_literal() ? t.litlen : length_symbol(t.litlen);
    }
    static void add(SymbolCounts& c, uint64_t& bytes, Token t) {
        c.add(t);
        bytes += t.span_length();
    }

    std::span<const Token> tokens_;
    std::vector<uint32_t> prefix_;
    std::vector<uint64_t> extra_;
    std::vector<uint64_t> bytes_;
};

// Smallest block refinement considered, in tokens.
constexpr size_t kMinRefineTokens = 32;

// The best boundary p in [lo, hi] for the blocks [a, p) and [p, b), by a
// coarse-to-fine search on estimated sizes; returns {p, exact total bits}.
std::pair<size_t, uint64_t> best_boundary(const RangeSizer& sizer, size_t a, size_t b, size_t lo,
                                          size_t hi) {
    auto total = [&](size_t p) { return sizer.bits(a, p, true) + sizer.bits(p, b, true); };
    size_t best = lo;
    uint64_t best_total = total(lo);
    constexpr size_t kPoints = 8;
    while (true) {
        const size_t span = hi - lo;
        const size_t step = std::max<size_t>(1, span / (kPoints + 1));
        for (size_t p = lo; p <= hi; p += step) {
            const uint64_t t = total(p);
            if (t < best_total) {
                best_total = t;
                best = p;
            }
        }
        if (step == 1) break;
        lo = best > lo + step ? best - step : lo;
        hi = std::min(hi, best + step);
    }
    return {best, sizer.bits(a, best) + sizer.bits(best, b)};
}

// Appends the ends of the best split of tokens[a, b), found by splitting
// recursively while that helps.
void split_range(const RangeSizer& sizer, size_t a, size_t b, std::vector<size_t>& ends) {
    if (b - a >= 2 * kMinRefineTokens) {
        const auto [p, t] = best_boundary(sizer, a, b, a + kMinRefineTokens, b - kMinRefineTokens);
        if (t < sizer.bits(a, b)) {
            split_range(sizer, a, p, ends);
            split_range(sizer, p, b, ends);
            return;
        }
    }
    ends.push_back(b);
}

}  // namespace

void refine_blocks(std::span<const Token> tokens, std::vector<size_t>& ends, ThreadPool* pool) {
    if (tokens.size() < 2 * kMinRefineTokens || ends.empty()) return;
    const RangeSizer sizer(tokens);
    auto begin_of = [&](size_t i) { return i == 0 ? size_t{0} : ends[i - 1]; };

    // Split blocks while that helps; each block on its own.
    {
        std::vector<std::vector<size_t>> parts(ends.size());
        parallel_for(pool, ends.size(),
                     [&](size_t i) { split_range(sizer, begin_of(i), ends[i], parts[i]); });
        std::vector<size_t> split;
        for (const std::vector<size_t>& part : parts) split.insert(split.end(), part.begin(), part.end());
        ends.swap(split);
    }
    // Move every boundary to its best position between its neighbours: the
    // even ones, then the odd ones, each set in parallel.
    for (size_t parity = 0; parity < 2; ++parity) {
        const size_t count = ends.size() > parity + 1 ? (ends.size() - 1 - parity + 1) / 2 : 0;
        std::vector<size_t> moved(count);
        parallel_for(pool, count, [&](size_t k) {
            const size_t i = parity + 2 * k;
            const size_t a = begin_of(i), b = ends[i + 1];
            moved[k] = ends[i];
            if (b - a < 2 * kMinRefineTokens) return;
            const uint64_t current = sizer.bits(a, ends[i]) + sizer.bits(ends[i], b);
            const auto [p, t] =
                best_boundary(sizer, a, b, a + kMinRefineTokens, b - kMinRefineTokens);
            if (t < current) moved[k] = p;
        });
        for (size_t k = 0; k < count; ++k) ends[parity + 2 * k] = moved[k];
    }
    merge_blocks(tokens, ends, pool);
}

std::vector<size_t> split_blocks(std::span<const Token> tokens, ThreadPool* pool) {
    std::vector<size_t> ends = segment_blocks(tokens, pool);
    merge_blocks(tokens, ends, pool);
    refine_blocks(tokens, ends, pool);
    return ends;
}

void merge_blocks(std::span<const Token> tokens, std::vector<size_t>& ends, ThreadPool* pool) {
    if (ends.size() < 2) return;
    // Greedy merging on exact sizes. cost[i] is block i; gain[i] the saving of
    // merging blocks i and i+1.
    auto begin_of = [&](size_t i) { return i == 0 ? size_t{0} : ends[i - 1]; };
    auto bits_of = [&](size_t first, size_t last_end) {
        return static_cast<int64_t>(block_bits(tokens.subspan(first, last_end - first)));
    };
    std::vector<int64_t> cost(ends.size());
    std::vector<int64_t> gain(ends.size(), 0);
    auto update_gain = [&](size_t i) {
        if (i + 1 < ends.size()) {
            gain[i] = cost[i] + cost[i + 1] - bits_of(begin_of(i), ends[i + 1]);
        }
    };
    parallel_for(pool, ends.size(), [&](size_t i) { cost[i] = bits_of(begin_of(i), ends[i]); });
    parallel_for(pool, ends.size() - 1, [&](size_t i) { update_gain(i); });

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
