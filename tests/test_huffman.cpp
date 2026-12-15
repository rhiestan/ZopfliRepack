// SPDX-License-Identifier: MIT
#include <doctest/doctest.h>

#include <algorithm>
#include <functional>
#include <queue>
#include <vector>

#include "core/huffman.hpp"
#include "test_util.hpp"

namespace {

// Cost of an optimal unrestricted Huffman code: the sum of all merge weights.
uint64_t unlimited_huffman_cost(const std::vector<uint64_t>& freqs) {
    std::priority_queue<uint64_t, std::vector<uint64_t>, std::greater<>> q;
    for (uint64_t f : freqs) {
        if (f) q.push(f);
    }
    if (q.size() < 2) return q.empty() ? 0 : q.top();
    uint64_t cost = 0;
    while (q.size() > 1) {
        const uint64_t a = q.top();
        q.pop();
        const uint64_t b = q.top();
        q.pop();
        cost += a + b;
        q.push(a + b);
    }
    return cost;
}

uint64_t cost(const std::vector<uint64_t>& freqs, const std::vector<uint8_t>& lengths) {
    uint64_t c = 0;
    for (size_t i = 0; i < freqs.size(); ++i) c += freqs[i] * lengths[i];
    return c;
}

// Kraft sum scaled by 2^16; 65536 means the code is complete.
uint64_t kraft(const std::vector<uint8_t>& lengths) {
    uint64_t sum = 0;
    for (uint8_t l : lengths) {
        if (l) sum += uint64_t{1} << (16 - l);
    }
    return sum;
}

std::vector<uint8_t> lengths_for(const std::vector<uint64_t>& freqs, unsigned max_bits) {
    std::vector<uint8_t> lengths(freqs.size());
    zr::build_code_lengths(freqs, max_bits, lengths);
    return lengths;
}

}  // namespace

TEST_CASE("code lengths: trivial inputs") {
    CHECK(lengths_for({0, 0, 0}, 15) == std::vector<uint8_t>{0, 0, 0});
    CHECK(lengths_for({0, 0, 7}, 15) == std::vector<uint8_t>{1, 0, 1});
    CHECK(lengths_for({7, 0, 0}, 15) == std::vector<uint8_t>{1, 1, 0});
    CHECK(lengths_for({3, 5}, 15) == std::vector<uint8_t>{1, 1});
    CHECK(lengths_for({1, 1, 2}, 15) == std::vector<uint8_t>{2, 2, 1});
}

TEST_CASE("code lengths: optimal and complete when the limit is not binding") {
    zr::test::Rng rng(11);
    for (int round = 0; round < 200; ++round) {
        const size_t n = 2 + rng.below(287);
        std::vector<uint64_t> freqs(n);
        for (auto& f : freqs) f = rng.below(4) == 0 ? 0 : 1 + rng.below(1000);
        if (std::count_if(freqs.begin(), freqs.end(), [](uint64_t f) { return f != 0; }) < 2) {
            continue;
        }
        const auto lengths = lengths_for(freqs, 15);
        CHECK(cost(freqs, lengths) == unlimited_huffman_cost(freqs));
        CHECK(kraft(lengths) == 65536);
    }
}

TEST_CASE("code lengths: the length limit is respected and the code stays complete") {
    // Fibonacci frequencies produce a maximally deep unrestricted tree.
    std::vector<uint64_t> fib(19);
    fib[0] = fib[1] = 1;
    for (size_t i = 2; i < fib.size(); ++i) fib[i] = fib[i - 1] + fib[i - 2];
    for (unsigned max_bits : {5u, 7u, 15u}) {
        const auto lengths = lengths_for(fib, max_bits);
        CHECK(*std::max_element(lengths.begin(), lengths.end()) <= max_bits);
        CHECK(kraft(lengths) == 65536);
        // Limiting can only cost more.
        CHECK(cost(fib, lengths) >= unlimited_huffman_cost(fib));
    }
    // With exactly 2^max_bits symbols every code must have max_bits bits.
    const auto flat = lengths_for(std::vector<uint64_t>(32, 1), 5);
    CHECK(std::all_of(flat.begin(), flat.end(), [](uint8_t l) { return l == 5; }));
}

TEST_CASE("canonical codes match the RFC 1951 example") {
    // RFC 1951 section 3.2.2: lengths (3,3,3,3,3,2,4,4) give codes
    // 010, 011, 100, 101, 110, 00, 1110, 1111.
    const std::vector<uint8_t> lengths = {3, 3, 3, 3, 3, 2, 4, 4};
    std::vector<uint16_t> codes(lengths.size());
    zr::build_canonical_codes(lengths, codes);
    // Codes are stored bit-reversed.
    const std::vector<uint16_t> expected = {0b010, 0b110, 0b001, 0b101, 0b011, 0b00, 0b0111, 0b1111};
    CHECK(codes == expected);
}
