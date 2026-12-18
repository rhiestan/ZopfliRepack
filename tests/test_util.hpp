// SPDX-License-Identifier: MIT
// Deterministic test data.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace zr::test {

// xorshift64*: small, fast and identical on every platform.
class Rng {
public:
    explicit Rng(uint64_t seed) : state_(seed ? seed : 0x9E3779B97F4A7C15ull) {}
    uint64_t next() {
        state_ ^= state_ >> 12;
        state_ ^= state_ << 25;
        state_ ^= state_ >> 27;
        return state_ * 0x2545F4914F6CDD1Dull;
    }
    uint32_t below(uint32_t n) { return static_cast<uint32_t>(next() % n); }

private:
    uint64_t state_;
};

inline std::vector<uint8_t> random_bytes(size_t n, uint64_t seed) {
    Rng rng(seed);
    std::vector<uint8_t> v(n);
    for (auto& b : v) b = static_cast<uint8_t>(rng.next() >> 56);
    return v;
}

// Pseudo text: words from a small vocabulary, so it has many matches of varying
// length and distance plus a skewed literal distribution.
inline std::vector<uint8_t> text_like(size_t n, uint64_t seed) {
    static const char* const kWords[] = {
        "the ",     "quick ",  "brown ",   "fox ",       "jumps ",  "over ",   "lazy ",
        "dog. ",    "lorem ",  "ipsum ",   "dolor ",     "sit ",    "amet, ",  "compression ",
        "deflate ", "huffman ", "window ", "repack ",    "zip ",    "png ",    "\n",
        "and ",     "of ",     "to ",      "in ",        "is ",     "that ",   "it "};
    constexpr uint32_t kNumWords = sizeof(kWords) / sizeof(kWords[0]);
    Rng rng(seed);
    std::vector<uint8_t> v;
    v.reserve(n + 16);
    while (v.size() < n) {
        const std::string word = kWords[rng.below(kNumWords)];
        v.insert(v.end(), word.begin(), word.end());
    }
    v.resize(n);
    return v;
}

// `block` written `times` times in a row. (Built with std::copy: GCC 11 gives a
// false -Wstringop-overread for vector::insert of a vector's own size here.)
inline std::vector<uint8_t> repeated(const std::vector<uint8_t>& block, size_t times) {
    std::vector<uint8_t> v(block.size() * times);
    for (size_t k = 0; k < times; ++k)
        std::copy(block.begin(), block.end(), v.begin() + static_cast<std::ptrdiff_t>(k * block.size()));
    return v;
}

// A collection of inputs covering the interesting cases for an encoder.
inline std::vector<std::pair<std::string, std::vector<uint8_t>>> corpus() {
    std::vector<std::pair<std::string, std::vector<uint8_t>>> c;
    c.emplace_back("empty", std::vector<uint8_t>{});
    c.emplace_back("one byte", std::vector<uint8_t>{42});
    c.emplace_back("two bytes", std::vector<uint8_t>{1, 2});
    c.emplace_back("abcabc", std::vector<uint8_t>{'a', 'b', 'c', 'a', 'b', 'c'});
    c.emplace_back("zeros 1 MiB", std::vector<uint8_t>(1 << 20, 0));
    c.emplace_back("zeros 258+3", std::vector<uint8_t>(261, 0));
    c.emplace_back("random 200 KiB", random_bytes(200 * 1024, 1));
    c.emplace_back("random 65535", random_bytes(65535, 2));
    c.emplace_back("random 65536", random_bytes(65536, 3));
    c.emplace_back("text 300 KiB", text_like(300 * 1024, 4));
    // Long-distance repetition near the window limit.
    c.emplace_back("repeat at distance 32768", repeated(random_bytes(32768, 5), 3));
    // Repetition just beyond the window: must not be referenced.
    c.emplace_back("repeat at distance 32769", repeated(random_bytes(32769, 6), 2));
    {
        // Mixed: incompressible, then text, then runs.
        auto v = random_bytes(50000, 7);
        auto t = text_like(80000, 8);
        v.insert(v.end(), t.begin(), t.end());
        for (int i = 0; i < 2000; ++i) v.insert(v.end(), static_cast<size_t>(i % 300), uint8_t(i));
        c.emplace_back("mixed", std::move(v));
    }
    {
        // Small alphabet, as in palette images.
        Rng rng(9);
        std::vector<uint8_t> v(150000);
        for (auto& b : v) b = static_cast<uint8_t>(rng.below(4));
        c.emplace_back("4-symbol alphabet", std::move(v));
    }
    return c;
}

}  // namespace zr::test
