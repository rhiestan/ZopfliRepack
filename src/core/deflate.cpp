// SPDX-License-Identifier: MIT
//
// The compression pipeline, per chunk of input:
//
//   1. Find all useful matches once (binary-tree match finder).
//   2. First parse: shortest path under fixed-code costs, then once more under
//      the statistics of that result.
//   3. Split the first parse into blocks.
//   4. Optimise every block on its own: repeatedly parse under the statistics of
//      the best parse so far; when that stops improving, perturb the statistics
//      to escape the local optimum. Keep the parse with the smallest exact size.
//   5. Merge blocks on exact sizes, or re-split the optimised tokens, whichever
//      is smaller.
//   6. Write each block as stored, fixed or dynamic, whichever is smallest.

#include "core/deflate.hpp"

#include <algorithm>

#include "core/bit_writer.hpp"
#include "core/block_split.hpp"
#include "core/block_writer.hpp"
#include "core/checksum.hpp"
#include "core/cost_model.hpp"
#include "core/matches.hpp"
#include "core/optimal_parse.hpp"
#include "core/rng.hpp"

namespace zr {

namespace {

// Blocks smaller than this also get a parse tuned for the fixed code.
constexpr size_t kTryFixedBelowBytes = 16 * 1024;

size_t bytes_of(std::span<const Token> tokens) {
    size_t n = 0;
    for (Token t : tokens) n += t.span_length();
    return n;
}

// Multiplies each count by a random factor in {1/2, 3/4, 1, 5/4, 3/2} and
// occasionally makes an unused symbol look used.
SymbolCounts perturb(const SymbolCounts& counts, Rng& rng) {
    SymbolCounts p = counts;
    auto shake = [&](uint64_t& c) {
        if (c == 0) {
            if (rng.below(16) == 0) c = 1;
        } else {
            c = c * (2 + rng.below(5)) / 4;
        }
    };
    for (size_t s = 0; s < deflate::kNumUsableLitLenSymbols; ++s) shake(p.litlen[s]);
    for (size_t s = 0; s < deflate::kNumUsableDistSymbols; ++s) shake(p.dist[s]);
    p.litlen[deflate::kEndOfBlock] = 1;
    return p;
}

class ChunkCompressor {
public:
    ChunkCompressor(std::span<const uint8_t> input, const DeflateOptions& options)
        : input_(input), options_(options) {}

    void compress(size_t begin, size_t end, bool final, BitWriter& out) {
        find_matches(input_, begin, end, MatchFinderParams{options_.match_depth}, matches_);

        // First parse: from the fixed code, then under its own statistics; or
        // under the statistics of all bytes as literals, whichever is smaller.
        std::vector<Token> first;
        optimal_parse(input_, begin, end, matches_, CostModel::fixed(), ws_, first);
        const CostModel model = CostModel::from_counts(SymbolCounts::of(first));
        first.clear();
        optimal_parse(input_, begin, end, matches_, model, ws_, first);
        {
            SymbolCounts literal_stats{};
            for (size_t i = begin; i < end; ++i) ++literal_stats.litlen[input_[i]];
            literal_stats.litlen[deflate::kEndOfBlock] = 1;
            std::vector<Token> alt;
            optimal_parse(input_, begin, end, matches_, CostModel::from_counts(literal_stats), ws_,
                          alt);
            if (block_bits(alt) < block_bits(first)) first.swap(alt);
        }

        // Optimise each block of the first split.
        const std::vector<size_t> first_ends = split_blocks(first);
        std::vector<Token> tokens;
        std::vector<size_t> ends;
        size_t token_begin = 0, byte_pos = begin;
        for (size_t i = 0; i < first_ends.size(); ++i) {
            const std::span<const Token> initial(first.data() + token_begin,
                                                 first_ends[i] - token_begin);
            const size_t block_end = byte_pos + bytes_of(initial);
            optimize_block(byte_pos, block_end, initial, begin * 31 + i, tokens);
            ends.push_back(tokens.size());
            token_begin = first_ends[i];
            byte_pos = block_end;
        }

        // Merge where that helps, and also try a fresh split of the optimised
        // tokens; keep the smaller.
        merge_blocks(tokens, ends);
        const std::vector<size_t> resplit = split_blocks(tokens);
        if (split_bits(tokens, resplit) < split_bits(tokens, ends)) ends = resplit;

        size_t t0 = 0;
        byte_pos = begin;
        for (size_t i = 0; i < ends.size(); ++i) {
            const std::span<const Token> block(tokens.data() + t0, ends[i] - t0);
            const size_t n = bytes_of(block);
            write_block(out, block, input_.subspan(byte_pos, n), final && i + 1 == ends.size());
            t0 = ends[i];
            byte_pos += n;
        }
    }

private:
    // Appends the best tokens found for input[begin, end) to `out`.
    void optimize_block(size_t begin, size_t end, std::span<const Token> initial, uint64_t seed,
                        std::vector<Token>& out) {
        std::vector<Token> best(initial.begin(), initial.end());
        uint64_t best_bits = block_bits(best);
        Rng rng(seed + 1);
        std::vector<Token> candidate;

        // A second starting point: statistics of the bytes as literals only.
        // On data with many cheap literals (e.g. filtered images) it leads to
        // a better optimum than the match-heavy first parse.
        {
            SymbolCounts literal_stats{};
            for (size_t i = begin; i < end; ++i) ++literal_stats.litlen[input_[i]];
            literal_stats.litlen[deflate::kEndOfBlock] = 1;
            optimal_parse(input_, begin, end, matches_, CostModel::from_counts(literal_stats), ws_,
                          candidate);
            const uint64_t bits = block_bits(candidate);
            if (bits < best_bits) {
                best_bits = bits;
                best.swap(candidate);
            }
        }
        SymbolCounts stats = SymbolCounts::of(best);
        unsigned stalled = 0;

        for (unsigned it = 0; it < options_.iterations; ++it) {
            candidate.clear();
            optimal_parse(input_, begin, end, matches_, CostModel::from_counts(stats), ws_,
                          candidate);
            const uint64_t bits = block_bits(candidate);
            if (bits < best_bits) {
                best_bits = bits;
                best.swap(candidate);
                stats = SymbolCounts::of(best);
                stalled = 0;
            } else if (++stalled == 1) {
                // Follow the new statistics once even without a gain: the next
                // parse often improves on both.
                stats = SymbolCounts::of(candidate);
            } else {
                stats = perturb(SymbolCounts::of(best), rng);
            }
        }

        if (end - begin < kTryFixedBelowBytes) {
            candidate.clear();
            optimal_parse(input_, begin, end, matches_, CostModel::fixed(), ws_, candidate);
            if (block_bits(candidate) < best_bits) best.swap(candidate);
        }
        out.insert(out.end(), best.begin(), best.end());
    }

    std::span<const uint8_t> input_;
    const DeflateOptions& options_;
    MatchTable matches_;
    ParseWorkspace ws_;
};

void deflate_into(BitWriter& out, std::span<const uint8_t> input, const DeflateOptions& options) {
    if (input.empty()) {
        write_block(out, {}, {}, true);
        return;
    }
    const size_t chunk = std::max<size_t>(options.chunk_size, 1);
    ChunkCompressor compressor(input, options);
    for (size_t begin = 0; begin < input.size(); begin += chunk) {
        const size_t end = std::min(input.size(), begin + chunk);
        compressor.compress(begin, end, end == input.size(), out);
    }
}

}  // namespace

std::vector<uint8_t> deflate_compress(std::span<const uint8_t> input,
                                      const DeflateOptions& options) {
    BitWriter out;
    deflate_into(out, input, options);
    return std::move(out).finish();
}

std::vector<uint8_t> zlib_compress(std::span<const uint8_t> input,
                                   const DeflateOptions& options) {
    // CMF 0x78: deflate, 32 KiB window. FLG 0xDA: "maximum compression" level,
    // no preset dictionary, check bits making 0x78DA a multiple of 31.
    BitWriter out(std::vector<uint8_t>{0x78, 0xDA});
    deflate_into(out, input, options);
    std::vector<uint8_t> result = std::move(out).finish();
    const uint32_t adler = adler32(input);
    for (int shift = 24; shift >= 0; shift -= 8) {
        result.push_back(static_cast<uint8_t>(adler >> shift));
    }
    return result;
}

}  // namespace zr
