// SPDX-License-Identifier: MIT
// Every SIMD target compiled into the binary and supported by this CPU must give
// the same results: output must never depend on the machine it was made on.
#include <doctest/doctest.h>

#include <hwy/targets.h>

#include <algorithm>
#include <vector>

#include "core/deflate.hpp"
#include "core/lz77_parse.hpp"
#include "png/filter_kernels.hpp"
#include "test_util.hpp"

namespace {

size_t scalar_match_length(const uint8_t* a, const uint8_t* b, size_t max_len) {
    size_t i = 0;
    while (i < max_len && a[i] == b[i]) ++i;
    return i;
}

// Runs `fn` once for each target, with dispatch forced to that target.
template <typename Fn>
void for_each_target(Fn fn) {
    const auto targets = hwy::SupportedAndGeneratedTargets();
    REQUIRE(!targets.empty());
    for (int64_t target : targets) {
        hwy::SetSupportedTargetsForTest(target);
        CAPTURE(hwy::TargetName(target));
        fn(target);
    }
    hwy::SetSupportedTargetsForTest(0);
}

int scalar_paeth(int a, int b, int c) {
    const int p = a + b - c;
    const int pa = p > a ? p - a : a - p;
    const int pb = p > b ? p - b : b - p;
    const int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

void scalar_filter_row(unsigned type, const uint8_t* cur, const uint8_t* prev, size_t n,
                       unsigned bpp, uint8_t* out) {
    for (size_t i = 0; i < n; ++i) {
        const int x = cur[i];
        const int a = i >= bpp ? cur[i - bpp] : 0;
        const int b = prev[i];
        const int c = i >= bpp ? prev[i - bpp] : 0;
        int pred = 0;
        switch (type) {
            case 1: pred = a; break;
            case 2: pred = b; break;
            case 3: pred = (a + b) / 2; break;
            case 4: pred = scalar_paeth(a, b, c); break;
            default: pred = 0; break;
        }
        out[i] = static_cast<uint8_t>((x - pred) & 0xFF);
    }
}

uint64_t scalar_abs_sum(const uint8_t* p, size_t n) {
    uint64_t sum = 0;
    for (size_t i = 0; i < n; ++i) sum += p[i] < 128 ? p[i] : 256u - p[i];
    return sum;
}

}  // namespace

TEST_CASE("match_length agrees with the scalar reference on every target") {
    for_each_target([](int64_t) {
        zr::test::Rng rng(31);
        for (int round = 0; round < 3000; ++round) {
            const size_t max_len = rng.below(259);
            const size_t mismatch = rng.below(300);  // may be beyond max_len
            std::vector<uint8_t> a = zr::test::random_bytes(max_len, uint64_t(round) + 100);
            std::vector<uint8_t> b = a;
            if (mismatch < max_len) b[mismatch] ^= static_cast<uint8_t>(1 + rng.below(255));
            CHECK(zr::match_length(a.data(), b.data(), max_len) ==
                  scalar_match_length(a.data(), b.data(), max_len));
        }
    });
}

TEST_CASE("compressed output is identical on every target") {
    // Entries cut to 48 KiB and few iterations keep this affordable in Debug
    // builds; every SIMD path and the perturbation still run.
    auto corpus = zr::test::corpus();
    for (auto& entry : corpus) {
        if (entry.second.size() > 48 * 1024) entry.second.resize(48 * 1024);
    }
    zr::DeflateOptions options;
    options.iterations = 4;
    std::vector<std::vector<uint8_t>> reference;
    for (const auto& entry : corpus) {
        reference.push_back(zr::deflate_compress(entry.second, options));
    }

    for_each_target([&](int64_t) {
        for (size_t i = 0; i < corpus.size(); ++i) {
            CAPTURE(corpus[i].first);
            CHECK(zr::deflate_compress(corpus[i].second, options) == reference[i]);
        }
    });
}

TEST_CASE("PNG filter kernels agree with the scalar reference on every target") {
    constexpr uint8_t kGuard = 0xA5;
    constexpr size_t kGuardLen = 32;
    const size_t lengths[] = {0,  1,  2,  3,  4,  5,  7,  8,  9,   15,  16,  17,  31,
                              32, 33, 47, 48, 63, 64, 65, 100, 127, 128, 129, 255, 300};
    const unsigned bpps[] = {1, 2, 3, 4, 6, 8};

    for_each_target([&](int64_t) {
        zr::test::Rng rng(77);
        for (int round = 0; round < 40; ++round) {
            for (size_t n : lengths) {
                const unsigned bpp = bpps[rng.below(6)];
                std::vector<uint8_t> cur(n), prev(n);
                switch (round % 5) {
                    case 0:
                    case 1:
                    case 2:
                        cur = zr::test::random_bytes(n, rng.next());
                        prev = zr::test::random_bytes(n, rng.next());
                        break;
                    case 3: {
                        // Extremes: constant and alternating 0/255 rows.
                        for (size_t i = 0; i < n; ++i) {
                            const unsigned mode = static_cast<unsigned>(round / 5) % 4;
                            cur[i] = (mode & 1) ? uint8_t(255) : uint8_t(0);
                            prev[i] = (mode & 2) ? uint8_t(255) : uint8_t(0);
                        }
                        break;
                    }
                    default:
                        for (size_t i = 0; i < n; ++i) {
                            cur[i] = (i & 1) ? uint8_t(255) : uint8_t(0);
                            prev[i] = ((i + static_cast<size_t>(round / 5)) & 1) ? uint8_t(255)
                                                                                 : uint8_t(0);
                        }
                        break;
                }
                for (unsigned type = 0; type < 5; ++type) {
                    CAPTURE(type);
                    CAPTURE(n);
                    CAPTURE(bpp);
                    CAPTURE(round);
                    std::vector<uint8_t> expected(n + kGuardLen, kGuard);
                    std::vector<uint8_t> actual(n + kGuardLen, kGuard);
                    scalar_filter_row(type, cur.data(), prev.data(), n, bpp, expected.data());
                    zr::png::filter_row(type, cur.data(), prev.data(), n, bpp, actual.data());
                    CHECK(actual == expected);  // includes the untouched guard bytes
                }
            }
        }
    });
}

TEST_CASE("PNG abs_sum agrees with the scalar reference on every target") {
    for_each_target([](int64_t) {
        zr::test::Rng rng(99);
        const uint8_t specials[] = {0, 127, 128, 129, 255};
        for (int round = 0; round < 300; ++round) {
            const size_t n = rng.below(1001);
            std::vector<uint8_t> v = zr::test::random_bytes(n, rng.next());
            if (round % 3 == 1) {
                for (auto& b : v) b = specials[rng.below(5)];
            } else if (round % 3 == 2 && n > 0) {
                std::fill(v.begin(), v.end(), specials[rng.below(5)]);
            }
            CAPTURE(n);
            CHECK(zr::png::abs_sum(v.data(), n) == scalar_abs_sum(v.data(), n));
        }
    });
}
