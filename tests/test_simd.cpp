// SPDX-License-Identifier: MIT
// Every SIMD target compiled into the binary and supported by this CPU must give
// the same results: output must never depend on the machine it was made on.
#include <doctest/doctest.h>

#include <hwy/targets.h>

#include "core/deflate.hpp"
#include "core/lz77_parse.hpp"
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
