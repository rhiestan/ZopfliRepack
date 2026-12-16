// SPDX-License-Identifier: MIT
// Tests of the optimal-parsing engine: cost model, match finder, parser, block splitting.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "core/block_split.hpp"
#include "core/cost_model.hpp"
#include "core/deflate.hpp"
#include "core/inflate.hpp"
#include "core/lz77.hpp"
#include "core/lz77_parse.hpp"
#include "core/matches.hpp"
#include "core/optimal_parse.hpp"
#include "core/rng.hpp"
#include "test_util.hpp"

namespace {

using Bytes = std::vector<uint8_t>;

// Reproduces tokens as a continuation of input[0, begin) and returns the bytes after it.
// Returns false if a token is malformed.
bool decode(const Bytes& input, size_t begin, const std::vector<zr::Token>& tokens, Bytes& out) {
    out.assign(input.begin(), input.begin() + static_cast<std::ptrdiff_t>(begin));
    for (zr::Token t : tokens) {
        if (t.is_literal()) {
            out.push_back(static_cast<uint8_t>(t.litlen));
        } else {
            if (t.litlen < 3 || t.litlen > 258 || t.dist > out.size() || t.dist > 32768) {
                return false;
            }
            for (unsigned i = 0; i < t.litlen; ++i) out.push_back(out[out.size() - t.dist]);
        }
    }
    return true;
}

// Checks the table for [begin, end) against an exhaustive search.
void check_against_brute_force(const Bytes& input, size_t begin, size_t end,
                               const zr::MatchTable& table) {
    REQUIRE(table.begin() == begin);
    REQUIRE(table.end() == end);
    const size_t size = input.size();
    for (size_t p = begin; p < end; ++p) {
        const size_t cap = std::min<size_t>(258, end - p);
        const size_t max_d = std::min<size_t>(p, 32768);
        std::vector<unsigned> best(259, 0);  // smallest distance per length, 0 if none
        size_t longest = 2;
        for (size_t d = 1; d <= max_d && longest < cap; ++d) {
            size_t len = 0;
            while (len < cap && input[p - d + len] == input[p + len]) ++len;
            if (len > longest) {
                for (size_t l = longest + 1; l <= len; ++l) best[l] = static_cast<unsigned>(d);
                longest = len;
            }
        }
        for (unsigned len = 3; len <= 258; ++len) {
            const unsigned got = table.dist_for(p, len);
            if (best[len] == 0) {
                if (got != 0) {
                    FAIL("pos ", p, " len ", len, ": expected no match, got dist ", got);
                }
                continue;
            }
            if (got != best[len]) {
                FAIL("pos ", p, " len ", len, ": expected dist ", best[len], ", got ", got);
            }
            // The table's distance must really match.
            for (unsigned i = 0; i < len; ++i) {
                if (input[p - got + i] != input[p + i]) FAIL("pos ", p, " len ", len, " mismatch");
            }
        }
        (void)size;
    }
}

uint64_t sum_cost(const zr::CostModel& model, const std::vector<zr::Token>& tokens) {
    int64_t total = 0;
    for (zr::Token t : tokens) total += model.token_cost(t);
    return static_cast<uint64_t>(total);
}

}  // namespace

TEST_CASE("log2_fixed matches std::log2") {
    const double tol = 2.0 / zr::kCostOneBit;
    auto check = [&](uint64_t x) {
        const double got = double(zr::log2_fixed(x)) / zr::kCostOneBit;
        const double want = std::log2(double(x));
        if (std::fabs(got - want) > tol) FAIL("x=", x, " got ", got, " want ", want);
    };
    for (uint64_t x = 1; x <= 5000; ++x) check(x);
    for (int k = 0; k <= 62; ++k) {
        const uint64_t p = uint64_t{1} << k;
        check(p);
        check(p + 1);
        if (p > 1) check(p - 1);
    }
    zr::Rng rng(12345);
    for (int i = 0; i < 4000; ++i) {
        const uint64_t x = rng.next() >> (rng.next() % 64);
        if (x >= 1) check(x);
    }
}

TEST_CASE("xlog2x_fixed matches x*log2(x)") {
    // xlog2x_fixed(x) = x * log2_fixed(x), in 1/4096 bit, so the error is at most
    // 2 units per unit of x.
    CHECK(zr::xlog2x_fixed(0) == 0);
    CHECK(zr::xlog2x_fixed(1) == 0);
    for (uint64_t x = 2; x <= 70000; ++x) {
        const double want = double(x) * std::log2(double(x)) * zr::kCostOneBit;
        const double got = double(zr::xlog2x_fixed(x));
        if (std::fabs(got - want) > 2.0 * double(x)) FAIL("x=", x, " got ", got, " want ", want);
        if (std::fabs(got - want) > 1e-3 * want) FAIL("relative error too large at x=", x);
    }
}

TEST_CASE("match table agrees with brute force") {
    Bytes repeats = zr::test::random_bytes(4000, 77);
    {
        zr::test::Rng rng(5);
        for (int i = 0; i < 30; ++i) {
            const size_t len = 3 + rng.below(120);
            const size_t from = rng.below(static_cast<uint32_t>(repeats.size() - len));
            const size_t to = rng.below(static_cast<uint32_t>(repeats.size() - len));
            std::copy_n(repeats.begin() + static_cast<std::ptrdiff_t>(from), len,
                        repeats.begin() + static_cast<std::ptrdiff_t>(to));
        }
    }
    Bytes period7(5000);
    for (size_t i = 0; i < period7.size(); ++i) period7[i] = static_cast<uint8_t>("abcdefg"[i % 7]);

    const std::vector<std::pair<std::string, Bytes>> inputs = {
        {"text", zr::test::text_like(5000, 1)},
        {"random with repeats", repeats},
        {"zeros", Bytes(5000, 0)},
        {"period 7", period7},
    };
    for (const auto& [name, input] : inputs) {
        CAPTURE(name);
        zr::MatchTable table;
        zr::find_matches(input, 0, input.size(), zr::MatchFinderParams{}, table);
        check_against_brute_force(input, 0, input.size(), table);
    }
}

TEST_CASE("match table of a sub-range uses history and respects the end") {
    const Bytes inputs[] = {zr::test::text_like(6000, 2), Bytes(3000, 0)};
    for (const Bytes& input : inputs) {
        const size_t begin = input.size() / 3;
        const size_t end = input.size() - 700;
        zr::MatchTable table;
        zr::find_matches(input, begin, end, zr::MatchFinderParams{}, table);
        check_against_brute_force(input, begin, end, table);
        // History must actually be used: something at `begin` reaches back before it.
        bool reaches_back = false;
        for (size_t p = begin; p < begin + 50; ++p) {
            for (const zr::Match& m : table.at(p)) {
                if (m.dist > p - begin) reaches_back = true;
            }
        }
        CHECK(reaches_back);
    }
}

TEST_CASE("optimal parse produces valid tokens and its cost is exact") {
    for (const auto& [name, full] : zr::test::corpus()) {
        CAPTURE(name);
        const Bytes input(full.begin(), full.begin() + static_cast<std::ptrdiff_t>(
                                                           std::min<size_t>(full.size(), 50000)));
        zr::MatchTable table;
        zr::find_matches(input, 0, input.size(), zr::MatchFinderParams{}, table);
        zr::ParseWorkspace ws;

        const zr::CostModel fixed = zr::CostModel::fixed();
        std::vector<zr::Token> tokens;
        const int64_t cost = zr::optimal_parse(input, 0, input.size(), table, fixed, ws, tokens);
        Bytes decoded;
        REQUIRE(decode(input, 0, tokens, decoded));
        CHECK(decoded == input);
        CHECK(static_cast<uint64_t>(cost) == sum_cost(fixed, tokens));

        // No parse by the lazy matcher may be cheaper under the same model.
        std::vector<zr::Token> lazy;
        zr::parse_lazy(input.data(), input.size(), zr::LazyParseParams{}, lazy);
        CHECK(static_cast<uint64_t>(cost) <= sum_cost(fixed, lazy));

        // Second pass with a model learned from the first.
        const zr::CostModel learned = zr::CostModel::from_counts(zr::SymbolCounts::of(tokens));
        std::vector<zr::Token> tokens2;
        const int64_t cost2 =
            zr::optimal_parse(input, 0, input.size(), table, learned, ws, tokens2);
        REQUIRE(decode(input, 0, tokens2, decoded));
        CHECK(decoded == input);
        CHECK(static_cast<uint64_t>(cost2) == sum_cost(learned, tokens2));
        CHECK(cost2 <= static_cast<int64_t>(sum_cost(learned, tokens)));
    }
}

TEST_CASE("optimal parse of a sub-range continues from the history") {
    const Bytes input = zr::test::text_like(20000, 3);
    const size_t begin = 8000, end = 15000;
    zr::MatchTable table;
    zr::find_matches(input, begin, end, zr::MatchFinderParams{}, table);
    zr::ParseWorkspace ws;
    std::vector<zr::Token> tokens;
    const zr::CostModel model = zr::CostModel::fixed();
    const int64_t cost = zr::optimal_parse(input, begin, end, table, model, ws, tokens);
    Bytes decoded;
    REQUIRE(decode(input, begin, tokens, decoded));
    CHECK(decoded.size() == end);
    CHECK(std::equal(decoded.begin(), decoded.end(), input.begin()));
    CHECK(static_cast<uint64_t>(cost) == sum_cost(model, tokens));
}

TEST_CASE("block splitting") {
    Bytes input = zr::test::text_like(40000, 10);
    const Bytes noise = zr::test::random_bytes(40000, 11);
    const Bytes text2 = zr::test::text_like(40000, 12);
    input.insert(input.end(), noise.begin(), noise.end());
    input.insert(input.end(), text2.begin(), text2.end());
    std::vector<zr::Token> tokens;
    zr::parse_lazy(input.data(), input.size(), zr::LazyParseParams{}, tokens);
    REQUIRE(!tokens.empty());

    const std::vector<size_t> ends = zr::split_blocks(tokens);
    REQUIRE(!ends.empty());
    CHECK(ends.back() == tokens.size());
    for (size_t i = 0; i < ends.size(); ++i) {
        CHECK(ends[i] > (i ? ends[i - 1] : 0));
    }
    CHECK(zr::split_bits(tokens, ends) <= zr::block_bits(tokens));
    CHECK(ends.size() > 1);

    // The raw segmentation merged further never grows the total.
    std::vector<size_t> segs = zr::segment_blocks(tokens);
    REQUIRE(!segs.empty());
    CHECK(segs.back() == tokens.size());
    const uint64_t before = zr::split_bits(tokens, segs);
    zr::merge_blocks(tokens, segs);
    CHECK(segs.back() == tokens.size());
    CHECK(zr::split_bits(tokens, segs) <= before);

    // A single block spanning everything equals block_bits.
    const size_t one[] = {tokens.size()};
    CHECK(zr::split_bits(tokens, one) == zr::block_bits(tokens));

    CHECK(zr::segment_blocks({}).empty());
    CHECK(zr::split_blocks({}).empty());
}

TEST_CASE("output does not depend on the number of threads") {
    // Several chunks and match-finder segments, so every parallel path runs:
    // text-like data with repeats, then noise, then a long run.
    Bytes input;
    zr::Rng rng(77);
    while (input.size() < 700 * 1024) {
        if (input.size() > 2048 && rng.below(3) == 0) {
            const size_t from = input.size() - 1 - rng.below(2000);
            const size_t len = 3 + rng.below(60);
            for (size_t i = 0; i < len; ++i) input.push_back(input[from + i]);
        } else {
            input.push_back(static_cast<uint8_t>('a' + rng.below(20)));
        }
    }
    const Bytes noise = zr::test::random_bytes(40 * 1024, 9);
    input.insert(input.end(), noise.begin(), noise.end());
    input.insert(input.end(), 20000, uint8_t{7});

    zr::DeflateOptions options;
    options.iterations = 2;
    options.chunk_size = 300 * 1024;
    options.threads = 1;
    const Bytes one = zr::deflate_compress(input, options);
    options.threads = 8;
    const Bytes many = zr::deflate_compress(input, options);
    CHECK(one == many);
    CHECK(zr::verify_deflate(many, input));
}
