// SPDX-License-Identifier: MIT
#include "core/block_writer.hpp"

#include <algorithm>
#include <array>
#include <cassert>

#include "core/cost_model.hpp"
#include "core/huffman.hpp"

namespace zr {

using namespace deflate;

namespace {

constexpr unsigned codelen_extra_bits(unsigned symbol) {
    return symbol == 16 ? 2 : symbol == 17 ? 3 : symbol == 18 ? 7 : 0;
}

// Run-length codes the concatenated code length sequence. Each of the repeat
// symbols 16 (repeat previous 3-6x), 17 (3-10 zeros) and 18 (11-138 zeros) can be
// disabled, because using them is not always cheaper once their own code cost
// is taken into account.
void rle_code_lengths(std::span<const uint8_t> seq, bool use16, bool use17, bool use18,
                      std::vector<CodeLengthItem>& items) {
    // Every item covers at least one entry, so seq.size() items suffice. Filling
    // a sized buffer (instead of push_back) also avoids a GCC 13
    // -Wstringop-overflow false positive.
    items.resize(seq.size());
    size_t k = 0;
    size_t i = 0;
    while (i < seq.size()) {
        const uint8_t value = seq[i];
        size_t run = 1;
        while (i + run < seq.size() && seq[i + run] == value) ++run;
        i += run;

        if (value == 0) {
            while (use18 && run >= 11) {
                const size_t n = std::min<size_t>(run, 138);
                items[k++] = CodeLengthItem{18, static_cast<uint8_t>(n - 11)};
                run -= n;
            }
            while (use17 && run >= 3) {
                const size_t n = std::min<size_t>(run, 10);
                items[k++] = CodeLengthItem{17, static_cast<uint8_t>(n - 3)};
                run -= n;
            }
        } else {
            items[k++] = CodeLengthItem{value, 0};
            --run;
            while (use16 && run >= 3) {
                const size_t n = std::min<size_t>(run, 6);
                items[k++] = CodeLengthItem{16, static_cast<uint8_t>(n - 3)};
                run -= n;
            }
        }
        for (; run > 0; --run) items[k++] = CodeLengthItem{value, 0};
    }
    items.resize(k);
}

void write_tokens(BitWriter& out, std::span<const Token> tokens,
                  std::span<const uint8_t> ll_len, std::span<const uint16_t> ll_code,
                  std::span<const uint8_t> d_len, std::span<const uint16_t> d_code) {
    for (Token t : tokens) {
        if (t.is_literal()) {
            out.put_bits(ll_code[t.litlen], ll_len[t.litlen]);
            continue;
        }
        const unsigned li = length_index(t.litlen);
        const unsigned lsym = kFirstLengthSymbol + li;
        out.put_bits(ll_code[lsym], ll_len[lsym]);
        out.put_bits(t.litlen - kLengthBase[li], kLengthExtraBits[li]);
        const unsigned dsym = dist_symbol(t.dist);
        assert(d_len[dsym] != 0);
        out.put_bits(d_code[dsym], d_len[dsym]);
        out.put_bits(t.dist - kDistBase[dsym], kDistExtraBits[dsym]);
    }
    out.put_bits(ll_code[kEndOfBlock], ll_len[kEndOfBlock]);
}

struct FixedCode {
    std::array<uint8_t, kNumLitLenSymbols> ll_len{};
    std::array<uint16_t, kNumLitLenSymbols> ll_code{};
    std::array<uint8_t, kNumDistSymbols> d_len{};
    std::array<uint16_t, kNumDistSymbols> d_code{};

    FixedCode() {
        for (unsigned s = 0; s < kNumLitLenSymbols; ++s) {
            ll_len[s] = static_cast<uint8_t>(fixed_litlen_bits(s));
        }
        d_len.fill(static_cast<uint8_t>(kFixedDistBits));
        build_canonical_codes(ll_len, ll_code);
        build_canonical_codes(d_len, d_code);
    }
};

const FixedCode& fixed_code() {
    static const FixedCode code;
    return code;
}

void write_stored(BitWriter& out, std::span<const uint8_t> bytes, bool final) {
    size_t pos = 0;
    do {
        const size_t n = std::min<size_t>(bytes.size() - pos, kMaxStoredBlockSize);
        const bool last = pos + n == bytes.size();
        out.put_bits(final && last ? 1u : 0u, 1);
        out.put_bits(0, 2);
        out.align_to_byte();
        out.put_bits(static_cast<uint32_t>(n), 16);
        out.put_bits(static_cast<uint32_t>(~n & 0xFFFFu), 16);
        out.put_bytes(bytes.subspan(pos, n));
        pos += n;
    } while (pos < bytes.size());
}

using CodeLengthCode = std::array<uint8_t, kNumCodeLengthSymbols>;

// Bits of the header part after BTYPE for the given items and code length code.
uint64_t header_bits_of(const std::vector<CodeLengthItem>& items, const CodeLengthCode& cl,
                        unsigned& hclen) {
    hclen = kNumCodeLengthSymbols;
    while (hclen > 4 && cl[kCodeLengthOrder[hclen - 1]] == 0) --hclen;
    uint64_t bits = 5 + 5 + 4 + 3 * uint64_t{hclen};
    for (const auto& item : items) bits += cl[item.symbol] + codelen_extra_bits(item.symbol);
    return bits;
}

CodeLengthCode code_for(const std::vector<CodeLengthItem>& items) {
    std::array<uint64_t, kNumCodeLengthSymbols> freqs{};
    for (const auto& item : items) ++freqs[item.symbol];
    CodeLengthCode cl{};
    build_code_lengths(freqs, kMaxCodeLengthCodeBits, cl);
    return cl;
}

// Cheapest run-length coding of `seq` under a given code length code
// (shortest path over sequence positions). Symbols without a code are not used.
// Returns false if the sequence cannot be coded with the available symbols.
bool rle_optimal(std::span<const uint8_t> seq, const CodeLengthCode& cl,
                 std::vector<CodeLengthItem>& items) {
    const size_t n = seq.size();
    struct Step {
        uint32_t cost;
        uint8_t len;  // sequence entries covered
        CodeLengthItem item;
    };
    constexpr uint32_t kInf = UINT32_MAX;
    std::vector<Step> best(n + 1, Step{kInf, 0, {0, 0}});
    std::vector<uint16_t> run(n + 1, 0);  // equal values starting at i
    for (size_t i = n; i-- > 0;) {
        run[i] = static_cast<uint16_t>(i + 1 < n && seq[i + 1] == seq[i] ? run[i + 1] + 1 : 1);
    }
    auto relax = [&](size_t from, size_t len, uint32_t cost, uint8_t symbol, size_t extra) {
        if (cost < best[from + len].cost) {
            best[from + len] = {cost, static_cast<uint8_t>(len),
                                {symbol, static_cast<uint8_t>(extra)}};
        }
    };
    best[0].cost = 0;
    for (size_t i = 0; i < n; ++i) {
        const uint32_t here = best[i].cost;
        if (here == kInf) continue;
        const uint8_t v = seq[i];
        if (cl[v]) relax(i, 1, here + cl[v], v, 0);
        if (v == 0) {
            const size_t max_run = std::min<size_t>(run[i], 138);
            if (cl[17]) {
                for (size_t r = 3; r <= std::min<size_t>(max_run, 10); ++r) {
                    relax(i, r, here + cl[17] + 3, 17, r - 3);
                }
            }
            if (cl[18]) {
                for (size_t r = 11; r <= max_run; ++r) relax(i, r, here + cl[18] + 7, 18, r - 11);
            }
        }
        // 16 repeats the previous length, whichever symbol produced it.
        if (cl[16] && i > 0 && seq[i - 1] == v) {
            for (size_t r = 3; r <= std::min<size_t>(run[i], 6); ++r) {
                relax(i, r, here + cl[16] + 2, 16, r - 3);
            }
        }
    }
    if (best[n].cost == kInf) return false;
    size_t num_items = 0;
    for (size_t t = n; t > 0; t -= best[t].len) ++num_items;
    items.resize(num_items);
    for (size_t t = n, k = num_items; t > 0; t -= best[t].len) items[--k] = best[t].item;
    return true;
}

// Finds a cheap header encoding of the code length sequence `seq`: the best
// greedy run-length coding is improved by alternating between an optimal
// coding for the current code length code and the code for that coding.
// Finds a cheap header encoding of `seq`. With `quick`, only the plain greedy
// run-length coding is tried (an estimate for ranking candidate codes).
void encode_code_lengths(std::span<const uint8_t> seq, bool quick, DynamicHeader& h) {
    std::vector<CodeLengthItem> items;
    h.header_bits = UINT64_MAX;
    auto consider = [&](const std::vector<CodeLengthItem>& candidate, const CodeLengthCode& cl) {
        unsigned hclen = 0;
        const uint64_t bits = header_bits_of(candidate, cl, hclen);
        if (bits < h.header_bits) {
            h.header_bits = bits;
            h.hclen = hclen;
            h.codelen_lengths = cl;
            h.items = candidate;
            return true;
        }
        return false;
    };
    if (quick) {
        rle_code_lengths(seq, true, true, true, items);
        consider(items, code_for(items));
        return;
    }
    for (unsigned variant = 0; variant < 8; ++variant) {
        rle_code_lengths(seq, variant & 1, variant & 2, variant & 4, items);
        consider(items, code_for(items));
    }
    CodeLengthCode cl = h.codelen_lengths;
    for (int round = 0; round < 4; ++round) {
        if (!rle_optimal(seq, cl, items)) break;
        cl = code_for(items);
        if (!consider(items, cl)) break;
    }
}

// Smoothing parameters: how far (in 1/4 bits of ideal code length) a symbol may
// be from the stretch average to join it; and how long a gap of unused symbols
// inside a stretch may be filled (0: never), provided the stretch's ideal code
// length is at least zero_join_bits or its average count at most abs_tolerance
// (only rare symbols are worth it). A symbol whose count is within
// abs_tolerance of the average joins in any case, which merges rare symbols
// into long runs.
struct Smoothing {
    int32_t tolerance_quarter_bits;
    uint32_t max_zero_gap;
    int32_t zero_join_bits;
    uint64_t abs_tolerance;
};

// Evens out stretches of symbols with similar ideal code lengths
// (log2(total / count)): they all get the stretch's average count, so they end
// up with equal code lengths, which the header codes as runs. Short gaps of
// unused symbols inside a stretch of rare symbols may be filled too: giving
// them a code wastes a little code space but removes zeros that would break the
// run. Long zero runs are not worth filling; codes 17 and 18 make them cheap.
template <size_t N>
void smooth_counts(const std::array<uint64_t, N>& in, size_t n, Smoothing sm,
                   std::array<uint64_t, N>& out) {
    out = in;
    uint64_t total = 0;
    for (size_t s = 0; s < n; ++s) total += in[s];
    if (total == 0) return;
    const int32_t log_total = log2_fixed(total);
    const int32_t tolerance = sm.tolerance_quarter_bits * (kCostOneBit / 4);

    size_t i = 0;
    while (i < n) {
        if (in[i] == 0) {
            ++i;
            continue;
        }
        uint64_t sum = in[i], used = 1;
        size_t j = i + 1;
        for (; j < n; ++j) {
            const uint64_t avg = std::max<uint64_t>(1, sum / used);
            const int32_t log_avg = log2_fixed(avg);
            if (in[j] == 0) {
                size_t gap = 1;
                while (j + gap < n && in[j + gap] == 0) ++gap;
                const bool rare = avg <= sm.abs_tolerance ||
                                  log_total - log_avg >= sm.zero_join_bits * kCostOneBit;
                if (gap > sm.max_zero_gap || j + gap == n || !rare) break;
                j += gap - 1;  // the loop increment steps onto the next used symbol
                continue;
            }
            const uint64_t abs_diff = in[j] > avg ? in[j] - avg : avg - in[j];
            if (abs_diff <= sm.abs_tolerance) {
                sum += in[j];
                ++used;
                continue;
            }
            const int32_t diff = log2_fixed(in[j]) - log_avg;
            if (diff > tolerance || -diff > tolerance) break;
            sum += in[j];
            ++used;
        }
        while (in[j - 1] == 0) --j;  // a stretch does not end with unused symbols
        if (j - i >= 4) {
            const uint64_t avg = std::max<uint64_t>(1, (sum + used / 2) / used);
            for (size_t k = i; k < j; ++k) out[k] = avg;
        }
        i = j;
    }
}

// Code lengths for `counts` and the header encoding them (see
// encode_code_lengths for `quick`).
void build_header_for(const SymbolCounts& counts, bool quick, DynamicHeader& h) {
    build_code_lengths(std::span(counts.litlen).first(kNumUsableLitLenSymbols), kMaxCodeBits,
                       std::span(h.litlen_lengths).first(kNumUsableLitLenSymbols));
    build_code_lengths(std::span(counts.dist).first(kNumUsableDistSymbols), kMaxCodeBits,
                       std::span(h.dist_lengths).first(kNumUsableDistSymbols));

    // Some decoders reject a distance code with fewer than two codes, even
    // though RFC 1951 allows it. Two 1-bit codes cost almost nothing.
    if (std::count_if(h.dist_lengths.begin(), h.dist_lengths.end(),
                      [](uint8_t l) { return l != 0; }) < 2) {
        h.dist_lengths[0] = 1;
        h.dist_lengths[1] = 1;
    }

    h.hlit = kNumUsableLitLenSymbols;
    while (h.hlit > 257 && h.litlen_lengths[h.hlit - 1] == 0) --h.hlit;
    h.hdist = kNumUsableDistSymbols;
    while (h.hdist > 1 && h.dist_lengths[h.hdist - 1] == 0) --h.hdist;

    std::vector<uint8_t> seq(h.litlen_lengths.begin(), h.litlen_lengths.begin() + h.hlit);
    seq.insert(seq.end(), h.dist_lengths.begin(), h.dist_lengths.begin() + h.hdist);
    encode_code_lengths(seq, quick, h);
}

uint64_t hash_counts(const SymbolCounts& counts) {
    uint64_t h = counts.extra_bits * 0x9E3779B97F4A7C15ull;
    auto mix = [&h](uint64_t v) { h = (h ^ v) * 0x100000001B3ull; };
    for (uint64_t c : counts.litlen) mix(c);
    for (uint64_t c : counts.dist) mix(c);
    return h;
}

}  // namespace

DynamicHeader build_dynamic_header(const SymbolCounts& counts) {
    // Candidate codes: the optimal one for the data, and codes built from
    // smoothed counts, whose runs of equal lengths make a cheaper header.
    // All are ranked with a quick header estimate; the best few get the full
    // header search, and the one with the smallest header + data wins.
    constexpr Smoothing kCandidates[] = {
        {0, 0, 0, 0}, {2, 0, 0, 0}, {4, 0, 0, 0}, {4, 2, 7, 0}, {6, 4, 8, 0},
        {0, 4, 99, 1}, {0, 8, 99, 2}, {2, 4, 99, 3}, {4, 8, 99, 4}, {4, 8, 99, 6},
    };
    constexpr size_t kNumCandidates = std::size(kCandidates);
    constexpr size_t kFullSearches = 2;

    std::array<DynamicHeader, kNumCandidates> headers;
    std::array<uint64_t, kNumCandidates> data;
    std::array<size_t, kNumCandidates> order;
    for (size_t c = 0; c < kNumCandidates; ++c) {
        const Smoothing& sm = kCandidates[c];
        SymbolCounts candidate = counts;
        if (sm.tolerance_quarter_bits || sm.abs_tolerance) {
            smooth_counts(counts.litlen, kNumUsableLitLenSymbols, sm, candidate.litlen);
            smooth_counts(counts.dist, kNumUsableDistSymbols, sm, candidate.dist);
        }
        build_header_for(candidate, true, headers[c]);
        data[c] = data_bits(counts, headers[c].litlen_lengths, headers[c].dist_lengths);
        order[c] = c;
    }
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return headers[a].header_bits + data[a] < headers[b].header_bits + data[b];
    });

    size_t best = order[0];
    uint64_t best_total = UINT64_MAX;
    size_t searched = 0;
    for (size_t k = 0; k < kNumCandidates && searched < kFullSearches; ++k) {
        DynamicHeader& h = headers[order[k]];
        // Skip candidates whose code equals one already searched.
        bool duplicate = false;
        for (size_t m = 0; m < k && !duplicate; ++m) {
            const DynamicHeader& o = headers[order[m]];
            duplicate = o.litlen_lengths == h.litlen_lengths && o.dist_lengths == h.dist_lengths;
        }
        if (duplicate) continue;
        ++searched;
        std::vector<uint8_t> seq(h.litlen_lengths.begin(), h.litlen_lengths.begin() + h.hlit);
        seq.insert(seq.end(), h.dist_lengths.begin(), h.dist_lengths.begin() + h.hdist);
        encode_code_lengths(seq, false, h);
        if (h.header_bits + data[order[k]] < best_total) {
            best_total = h.header_bits + data[order[k]];
            best = order[k];
        }
    }
    return std::move(headers[best]);
}

uint64_t data_bits(const SymbolCounts& counts, std::span<const uint8_t> litlen_lengths,
                   std::span<const uint8_t> dist_lengths) {
    uint64_t bits = counts.extra_bits;
    for (unsigned s = 0; s < kNumUsableLitLenSymbols; ++s) {
        bits += counts.litlen[s] * litlen_lengths[s];
    }
    for (unsigned s = 0; s < kNumUsableDistSymbols; ++s) {
        bits += counts.dist[s] * dist_lengths[s];
    }
    return bits;
}

uint64_t fixed_block_bits(const SymbolCounts& counts) {
    const auto& f = fixed_code();
    return 3 + data_bits(counts, f.ll_len, f.d_len);
}

uint64_t dynamic_block_bits(const SymbolCounts& counts) {
    // The search is costly and asked for the same counts again and again:
    // iterations converge, and splitting, merging and writing re-check the
    // same blocks. Remember the most recent results of this thread.
    struct Entry {
        uint64_t hash = 0;
        uint64_t bits = 0;
        SymbolCounts counts;
    };
    constexpr size_t kEntries = 16;
    thread_local std::array<Entry, kEntries> cache{};
    thread_local size_t used = 0, next = 0;

    const uint64_t hash = hash_counts(counts);
    for (size_t i = 0; i < used; ++i) {
        const Entry& e = cache[i];
        if (e.hash == hash && e.counts.extra_bits == counts.extra_bits &&
            e.counts.litlen == counts.litlen && e.counts.dist == counts.dist) {
            return e.bits;
        }
    }
    const DynamicHeader h = build_dynamic_header(counts);
    const uint64_t bits = 3 + h.header_bits + data_bits(counts, h.litlen_lengths, h.dist_lengths);
    cache[next] = Entry{hash, bits, counts};
    next = (next + 1) % kEntries;
    used = std::max(used, next == 0 ? kEntries : next);
    return bits;
}

uint64_t dynamic_block_bits_estimate(const SymbolCounts& counts) {
    DynamicHeader h;
    build_header_for(counts, true, h);
    return 3 + h.header_bits + data_bits(counts, h.litlen_lengths, h.dist_lengths);
}

namespace {

// Lower bound on the bits of `counts` under any prefix code: every used
// symbol costs at least one bit, and on average at least the entropy.
uint64_t code_bits_lower_bound(std::span<const uint64_t> counts) {
    uint64_t total = 0;
    int64_t sum_xlogx = 0;
    for (uint64_t c : counts) {
        total += c;
        sum_xlogx += xlog2x_fixed(c);
    }
    if (total == 0) return 0;
    // total * log2(total) - sum(c * log2(c)), in 1/kCostOneBit bits. The fixed
    // point logs are rounded down by less than a unit each, which can raise the
    // difference by up to `total` units; four per symbol is a safe margin.
    const int64_t entropy = xlog2x_fixed(total) - sum_xlogx;
    const int64_t margin = 4 * static_cast<int64_t>(total) + kCostOneBit;
    const int64_t entropy_bits = std::max<int64_t>(0, (entropy - margin) / kCostOneBit);
    return std::max(total, static_cast<uint64_t>(entropy_bits));
}

}  // namespace

uint64_t dynamic_block_bits_lower_bound(const SymbolCounts& counts) {
    // Block header (3), HLIT, HDIST and HCLEN (14), at least four 3-bit code
    // length code lengths (12), and at least two code length symbols of one
    // bit or more, since one covers at most 138 of the >= 258 code lengths.
    constexpr uint64_t kMinHeaderBits = 3 + 14 + 12 + 2;
    return kMinHeaderBits + counts.extra_bits +
           code_bits_lower_bound(std::span(counts.litlen).first(kNumUsableLitLenSymbols)) +
           code_bits_lower_bound(std::span(counts.dist).first(kNumUsableDistSymbols));
}

uint64_t smallest_block_bits(const SymbolCounts& counts, uint64_t bit_pos, size_t bytes,
                             bool quick) {
    const uint64_t simple = std::min(fixed_block_bits(counts), stored_block_bits(bit_pos, bytes));
    if (dynamic_block_bits_lower_bound(counts) > simple) return simple;
    return std::min(simple, quick ? dynamic_block_bits_estimate(counts) : dynamic_block_bits(counts));
}

uint64_t stored_block_bits(uint64_t bit_pos, size_t size) {
    const uint64_t blocks = size == 0 ? 1 : (size + kMaxStoredBlockSize - 1) / kMaxStoredBlockSize;
    // The first block header may start anywhere; later ones start byte aligned
    // and so always need 5 bits of padding after their 3 header bits.
    const uint64_t first_pad = (8 - (bit_pos + 3) % 8) % 8;
    return blocks * (3 + 32) + first_pad + (blocks - 1) * 5 + 8 * uint64_t{size};
}

void write_block_as(BlockType type, BitWriter& out, std::span<const Token> tokens,
                    std::span<const uint8_t> bytes, bool final) {
    switch (type) {
        case BlockType::Stored:
            write_stored(out, bytes, final);
            return;
        case BlockType::Fixed: {
            const auto& f = fixed_code();
            out.put_bits(final ? 1u : 0u, 1);
            out.put_bits(1, 2);
            write_tokens(out, tokens, f.ll_len, f.ll_code, f.d_len, f.d_code);
            return;
        }
        case BlockType::Dynamic: {
            const DynamicHeader h = build_dynamic_header(SymbolCounts::of(tokens));
            out.put_bits(final ? 1u : 0u, 1);
            out.put_bits(2, 2);
            out.put_bits(h.hlit - 257, 5);
            out.put_bits(h.hdist - 1, 5);
            out.put_bits(h.hclen - 4, 4);
            for (unsigned i = 0; i < h.hclen; ++i) {
                out.put_bits(h.codelen_lengths[kCodeLengthOrder[i]], 3);
            }
            std::array<uint16_t, kNumCodeLengthSymbols> cl_code{};
            build_canonical_codes(h.codelen_lengths, cl_code);
            for (const auto& item : h.items) {
                out.put_bits(cl_code[item.symbol], h.codelen_lengths[item.symbol]);
                out.put_bits(item.extra, codelen_extra_bits(item.symbol));
            }
            std::array<uint16_t, kNumLitLenSymbols> ll_code{};
            std::array<uint16_t, kNumDistSymbols> d_code{};
            build_canonical_codes(h.litlen_lengths, ll_code);
            build_canonical_codes(h.dist_lengths, d_code);
            write_tokens(out, tokens, h.litlen_lengths, ll_code, h.dist_lengths, d_code);
            return;
        }
    }
}

BlockType write_block(BitWriter& out, std::span<const Token> tokens,
                      std::span<const uint8_t> bytes, bool final) {
    const SymbolCounts counts = SymbolCounts::of(tokens);
    const uint64_t fixed = fixed_block_bits(counts);
    const uint64_t stored = stored_block_bits(out.bit_size(), bytes.size());
    // Skipping the code search where a dynamic block cannot win makes the
    // same choice: dynamic then exceeds both, so it never ties either.
    const uint64_t dynamic = dynamic_block_bits_lower_bound(counts) > std::min(fixed, stored)
                                 ? UINT64_MAX
                                 : dynamic_block_bits(counts);

    BlockType type = BlockType::Dynamic;
    if (fixed <= dynamic) type = BlockType::Fixed;
    if (stored < std::min(fixed, dynamic)) type = BlockType::Stored;
    write_block_as(type, out, tokens, bytes, final);
    return type;
}

}  // namespace zr
