// SPDX-License-Identifier: MIT
#include <doctest/doctest.h>

#include "core/deflate_tables.hpp"

using namespace zr::deflate;

TEST_CASE("length symbols cover 3..258 exactly") {
    for (unsigned len = kMinMatch; len <= kMaxMatch; ++len) {
        const unsigned idx = length_index(len);
        REQUIRE(idx < 29);
        CHECK(kLengthBase[idx] <= len);
        CHECK(len - kLengthBase[idx] < (1u << kLengthExtraBits[idx]));
    }
    CHECK(length_symbol(3) == 257);
    CHECK(length_symbol(10) == 264);
    CHECK(length_symbol(11) == 265);
    CHECK(length_symbol(257) == 284);
    CHECK(length_symbol(258) == 285);
}

TEST_CASE("distance symbols cover 1..32768 exactly") {
    for (unsigned dist = 1; dist <= kWindowSize; ++dist) {
        const unsigned sym = dist_symbol(dist);
        REQUIRE(sym < 30);
        CHECK(kDistBase[sym] <= dist);
        CHECK(dist - kDistBase[sym] < (1u << kDistExtraBits[sym]));
    }
    CHECK(dist_symbol(1) == 0);
    CHECK(dist_symbol(4) == 3);
    CHECK(dist_symbol(5) == 4);
    CHECK(dist_symbol(24577) == 29);
    CHECK(dist_symbol(32768) == 29);
}
