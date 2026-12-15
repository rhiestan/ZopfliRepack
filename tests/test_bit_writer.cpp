// SPDX-License-Identifier: MIT
#include <doctest/doctest.h>

#include "core/bit_writer.hpp"

TEST_CASE("bit writer packs bits LSB first") {
    zr::BitWriter w;
    w.put_bits(1, 1);
    w.put_bits(0b10, 2);
    w.put_bits(0b11111, 5);
    CHECK(w.bit_size() == 8);
    w.put_bits(0xABCD, 16);
    w.put_bits(0x3, 3);
    CHECK(w.bit_size() == 27);
    const auto bytes = std::move(w).finish();
    CHECK(bytes == std::vector<uint8_t>{0b11111101, 0xCD, 0xAB, 0x03});
}

TEST_CASE("bit writer handles 32-bit values and alignment") {
    zr::BitWriter w({0x11});
    w.put_bits(0x5, 3);
    w.put_bits(0xDEADBEEF, 32);
    w.align_to_byte();
    CHECK(w.bit_size() % 8 == 0);
    const uint8_t raw[] = {1, 2, 3};
    w.put_bytes(raw);
    const auto bytes = std::move(w).finish();
    // 0x11 prefix, then 0xDEADBEEF << 3 | 5 as 35 bits (5 bytes), then 1 2 3.
    const uint64_t v = (uint64_t{0xDEADBEEF} << 3) | 5;
    std::vector<uint8_t> expected = {0x11};
    for (int i = 0; i < 5; ++i) expected.push_back(static_cast<uint8_t>(v >> (8 * i)));
    expected.insert(expected.end(), {1, 2, 3});
    CHECK(bytes == expected);
}
