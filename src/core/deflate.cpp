// SPDX-License-Identifier: MIT
//
// The compression pipeline, per chunk of input:
//
//   1. Find all useful matches once (binary-tree match finder).
//   2. First parse: shortest path under fixed-code costs, then once more under
//      the statistics of that result.
//   3. Split the first parse into blocks.
//   4. Optimise every block on its own (in parallel): repeatedly parse under
//      the statistics of the best parse so far; when that stops improving,
//      perturb the statistics to escape the local optimum. Two such chains
//      from different starting points; keep the smallest exact size.
//   5. Merge blocks on exact sizes, or re-split the optimised tokens, whichever
//      is smaller.
//   6. Write each block as stored, fixed or dynamic, whichever is smallest.

#include "core/deflate.hpp"

#include <algorithm>
#include <optional>
#include <thread>

#include "core/bit_writer.hpp"
#include "core/block_split.hpp"
#include "core/block_writer.hpp"
#include "core/checksum.hpp"
#include "core/cost_model.hpp"
#include "core/matches.hpp"
#include "core/optimal_parse.hpp"
#include "core/rng.hpp"
#include "core/thread_pool.hpp"

namespace zr {

namespace {

// Blocks smaller than this also get a parse tuned for the fixed code.
constexpr size_t kTryFixedBelowBytes = 16 * 1024;

// Chunks smaller than this are compressed on the calling thread alone: their
// work is too short to pay for handing out tasks, and with many small inputs
// (archive members) the other threads are busy with their own anyway.
constexpr size_t kSerialBelowBytes = 4 * 1024;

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

// The blocks of one chunk: tokens and the token index where each block ends.
struct ChunkResult {
    std::vector<Token> tokens;
    std::vector<size_t> ends;
};

class ChunkCompressor {
public:
    ChunkCompressor(std::span<const uint8_t> input, const DeflateOptions& options,
                    ThreadPool* pool)
        : input_(input), options_(options), pool_(pool) {}

    ChunkResult compress(size_t begin, size_t end) const {
        ThreadPool* const pool = end - begin < kSerialBelowBytes ? nullptr : pool_;
        MatchTable matches;
        find_matches(input_, begin, end, MatchFinderParams{options_.match_depth}, matches, pool);
        ParseWorkspace ws;

        // First parse: from the fixed code, then under its own statistics; or
        // under the statistics of all bytes as literals, whichever is smaller.
        std::vector<Token> first, alt;
        parallel_for(pool, 2, [&](size_t k) {
            if (k == 0) {
                ParseWorkspace own;
                optimal_parse(input_, begin, end, matches,
                              CostModel::from_counts(literal_counts(begin, end)), own, alt);
                return;
            }
            optimal_parse(input_, begin, end, matches, CostModel::fixed(), ws, first);
            const CostModel model = CostModel::from_counts(SymbolCounts::of(first));
            first.clear();
            optimal_parse(input_, begin, end, matches, model, ws, first);
        });
        if (block_bits(alt) < block_bits(first)) first.swap(alt);

        // Optimise each block of the first split, in parallel, largest first.
        struct Job {
            size_t begin, end;
            std::span<const Token> initial;
            std::vector<Token> out;
        };
        const std::vector<size_t> first_ends = split_blocks(first, pool);
        std::vector<Job> jobs;
        size_t token_begin = 0, byte_pos = begin;
        for (size_t e : first_ends) {
            const std::span<const Token> initial(first.data() + token_begin, e - token_begin);
            const size_t block_end = byte_pos + bytes_of(initial);
            jobs.push_back({byte_pos, block_end, initial, {}});
            token_begin = e;
            byte_pos = block_end;
        }
        std::vector<size_t> order(jobs.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return jobs[a].end - jobs[a].begin > jobs[b].end - jobs[b].begin;
        });
        parallel_for(pool, jobs.size(), [&](size_t k) {
            const size_t i = order[k];
            Job& job = jobs[i];
            optimize_block(matches, job.begin, job.end, job.initial, begin * 31 + i, pool, job.out);
        });

        ChunkResult result;
        for (Job& job : jobs) {
            result.tokens.insert(result.tokens.end(), job.out.begin(), job.out.end());
            result.ends.push_back(result.tokens.size());
        }

        // Merge where that helps, and also try a fresh split of the optimised
        // tokens; keep the smaller.
        std::vector<size_t> resplit;
        parallel_for(pool, 2, [&](size_t k) {
            if (k == 0) {
                merge_blocks(result.tokens, result.ends, pool);
            } else {
                resplit = split_blocks(result.tokens, pool);
            }
        });
        if (split_bits(result.tokens, resplit, pool) < split_bits(result.tokens, result.ends, pool)) {
            result.ends = resplit;
        }
        return result;
    }

private:
    SymbolCounts literal_counts(size_t begin, size_t end) const {
        SymbolCounts c{};
        for (size_t i = begin; i < end; ++i) ++c.litlen[input_[i]];
        c.litlen[deflate::kEndOfBlock] = 1;
        return c;
    }

    // Appends the best tokens found for input[begin, end) to `out`. Two
    // independent chains share the iterations: one continues from the first
    // parse, the other starts from the statistics of the bytes as literals,
    // which leads to a better optimum on data with many cheap literals (e.g.
    // filtered images). They run in parallel; the smaller result wins.
    void optimize_block(const MatchTable& matches, size_t begin, size_t end,
                        std::span<const Token> initial, uint64_t seed, ThreadPool* pool,
                        std::vector<Token>& out) const {
        std::vector<Token> chain[2];
        uint64_t bits[2];
        parallel_for(end - begin < kSerialBelowBytes ? nullptr : pool, 2, [&](size_t c) {
            ParseWorkspace ws;
            std::vector<Token> start;
            if (c == 0) {
                start.assign(initial.begin(), initial.end());
            } else {
                optimal_parse(input_, begin, end, matches,
                              CostModel::from_counts(literal_counts(begin, end)), ws, start);
            }
            const unsigned iterations = (options_.iterations + 1 - static_cast<unsigned>(c)) / 2;
            bits[c] = iterate(matches, ws, begin, end, std::move(start), iterations,
                              seed * 2 + c + 1, chain[c]);
        });
        const size_t won = bits[1] < bits[0] ? 1 : 0;
        std::vector<Token>& best = chain[won];

        if (end - begin < kTryFixedBelowBytes) {
            ParseWorkspace ws;
            std::vector<Token> fixed;
            optimal_parse(input_, begin, end, matches, CostModel::fixed(), ws, fixed);
            if (block_bits(fixed) < bits[won]) best.swap(fixed);
        }
        out.insert(out.end(), best.begin(), best.end());
    }

    // Repeatedly parses under the statistics of the best parse so far; when
    // that stops improving, follows the last statistics once, then perturbs.
    // Leaves the best parse in `best` and returns its size in bits.
    uint64_t iterate(const MatchTable& matches, ParseWorkspace& ws, size_t begin, size_t end,
                     std::vector<Token> start, unsigned iterations, uint64_t seed,
                     std::vector<Token>& best) const {
        best = std::move(start);
        uint64_t best_bits = block_bits(best);
        SymbolCounts stats = SymbolCounts::of(best);
        Rng rng(seed);
        std::vector<Token> candidate;
        unsigned stalled = 0;
        for (unsigned it = 0; it < iterations; ++it) {
            candidate.clear();
            optimal_parse(input_, begin, end, matches, CostModel::from_counts(stats), ws,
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
        return best_bits;
    }

    std::span<const uint8_t> input_;
    const DeflateOptions& options_;
    ThreadPool* pool_;
};

void write_chunk(BitWriter& out, std::span<const uint8_t> input, size_t begin,
                 const ChunkResult& chunk, bool final) {
    size_t t0 = 0, byte_pos = begin;
    for (size_t i = 0; i < chunk.ends.size(); ++i) {
        const std::span<const Token> block(chunk.tokens.data() + t0, chunk.ends[i] - t0);
        const size_t n = bytes_of(block);
        write_block(out, block, input.subspan(byte_pos, n), final && i + 1 == chunk.ends.size());
        t0 = chunk.ends[i];
        byte_pos += n;
    }
}

void deflate_into(BitWriter& out, std::span<const uint8_t> input, const DeflateOptions& options) {
    if (input.empty()) {
        write_block(out, {}, {}, true);
        return;
    }
    // A pool from the caller, or our own for options.threads.
    std::optional<ThreadPool> own_pool;
    ThreadPool* pool = options.pool;
    if (!pool) {
        unsigned threads = options.threads;
        if (threads == 0) threads = std::max(1u, std::thread::hardware_concurrency());
        if (threads > 1) pool = &own_pool.emplace(threads - 1);
    }

    // Chunks are independent; compress a batch in parallel, then write it.
    // The output does not depend on the number of threads.
    const size_t chunk = std::max<size_t>(options.chunk_size, 1);
    const size_t chunks = (input.size() + chunk - 1) / chunk;
    const size_t batch = pool ? size_t{pool->size()} + 1 : 1;
    const ChunkCompressor compressor(input, options, pool);
    std::vector<ChunkResult> results;
    for (size_t first = 0; first < chunks; first += batch) {
        const size_t count = std::min(batch, chunks - first);
        results.assign(count, {});
        parallel_for(pool, count, [&](size_t k) {
            const size_t begin = (first + k) * chunk;
            results[k] = compressor.compress(begin, std::min(input.size(), begin + chunk));
        });
        for (size_t k = 0; k < count; ++k) {
            write_chunk(out, input, (first + k) * chunk, results[k], first + k + 1 == chunks);
        }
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
