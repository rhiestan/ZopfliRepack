// SPDX-License-Identifier: MIT
#include <doctest/doctest.h>

#include <algorithm>

#include "core/block_writer.hpp"
#include "core/checksum.hpp"
#include "core/deflate.hpp"
#include "core/inflate.hpp"
#include "core/lz77_parse.hpp"
#include "core/rng.hpp"
#include "test_util.hpp"

TEST_CASE("raw deflate round-trips the corpus") {
    for (const auto& [name, data] : zr::test::corpus()) {
        CAPTURE(name);
        const auto compressed = zr::deflate_compress(data);
        CHECK(zr::verify_deflate(compressed, data));
    }
}

TEST_CASE("zlib round-trips the corpus and has a valid header") {
    zr::DeflateOptions options;
    options.iterations = 2;  // the wrapper is under test; raw deflate is covered above
    for (const auto& [name, data] : zr::test::corpus()) {
        CAPTURE(name);
        const auto compressed = zr::zlib_compress(data, options);
        REQUIRE(compressed.size() >= 6);
        CHECK(compressed[0] == 0x78);
        CHECK((compressed[0] * 256 + compressed[1]) % 31 == 0);
        CHECK(zr::verify_zlib(compressed, data));
    }
}

TEST_CASE("compression ratios are sane") {
    SUBCASE("empty input is a 2-byte fixed block") {
        CHECK(zr::deflate_compress({}).size() == 2);
    }
    SUBCASE("incompressible data barely expands") {
        const auto data = zr::test::random_bytes(200000, 21);
        const auto compressed = zr::deflate_compress(data);
        // At worst stored blocks: 5 bytes of overhead per 65535 input bytes.
        CHECK(compressed.size() <= data.size() + 5 * (data.size() / 65535 + 1));
    }
    SUBCASE("runs compress extremely well") {
        const std::vector<uint8_t> zeros(1 << 20, 0);
        CHECK(zr::deflate_compress(zeros).size() < 2000);
    }
    SUBCASE("text compresses") {
        const auto text = zr::test::text_like(100000, 22);
        CHECK(zr::deflate_compress(text).size() < text.size() / 3);
    }
}

TEST_CASE("every block type round-trips and size estimates are exact") {
    const auto data = zr::test::text_like(20000, 23);
    std::vector<zr::Token> tokens;
    zr::parse_lazy(data.data(), data.size(), {}, tokens);
    const auto counts = zr::SymbolCounts::of(tokens);

    // Literal 144 has a 9-bit fixed code, so a fixed block holding just it is
    // 3 + 9 + 7 = 19 bits long. k such blocks put the tested block at bit offset
    // 19k mod 8, which takes every value 0..7 for k = 0..7.
    const zr::Token lead_token = zr::Token::literal(144);
    const uint8_t lead_byte = 144;

    for (unsigned lead_blocks = 0; lead_blocks < 8; ++lead_blocks) {
        CAPTURE(lead_blocks);
        std::vector<uint8_t> expected_output(lead_blocks, lead_byte);
        expected_output.insert(expected_output.end(), data.begin(), data.end());

        for (auto type : {zr::BlockType::Stored, zr::BlockType::Fixed, zr::BlockType::Dynamic}) {
            CAPTURE(static_cast<int>(type));
            zr::BitWriter w;
            for (unsigned i = 0; i < lead_blocks; ++i) {
                zr::write_block_as(zr::BlockType::Fixed, w, {&lead_token, 1}, {&lead_byte, 1},
                                   false);
            }
            const uint64_t start = w.bit_size();
            CHECK(start % 8 == (19 * lead_blocks) % 8);
            zr::write_block_as(type, w, tokens, data, true);
            const uint64_t written = w.bit_size() - start;

            uint64_t expected = 0;
            switch (type) {
                case zr::BlockType::Stored: expected = zr::stored_block_bits(start, data.size()); break;
                case zr::BlockType::Fixed: expected = zr::fixed_block_bits(counts); break;
                case zr::BlockType::Dynamic: expected = zr::dynamic_block_bits(counts); break;
            }
            CHECK(written == expected);

            const auto compressed = std::move(w).finish();
            CHECK(zr::verify_deflate(compressed, expected_output));
        }
    }
}

TEST_CASE("the dynamic block lower bound never exceeds the exact size") {
    // Random counts from a handful of symbols up to large blocks, flat and
    // skewed, where the entropy term of the bound is tight.
    zr::Rng rng(7);
    for (unsigned round = 0; round < 400; ++round) {
        CAPTURE(round);
        zr::SymbolCounts counts;
        const unsigned used = 1 + rng.below(round % 2 ? 286 : 8);
        const uint32_t scale = round % 3 == 0 ? 3 : round % 3 == 1 ? 1000 : 1000000;
        for (unsigned k = 0; k < used; ++k) {
            const unsigned s = rng.below(zr::deflate::kNumUsableLitLenSymbols);
            counts.litlen[s] += 1 + rng.below(scale) / (1 + k * (round % 4));
        }
        for (unsigned k = 0, d = rng.below(31); k < d; ++k) {
            const unsigned s = rng.below(zr::deflate::kNumUsableDistSymbols);
            counts.dist[s] += 1 + rng.below(scale);
            counts.extra_bits += rng.below(14);
        }
        counts.litlen[zr::deflate::kEndOfBlock] = 1;
        CHECK(zr::dynamic_block_bits_lower_bound(counts) <= zr::dynamic_block_bits(counts));
        // The shortcut never changes the result.
        CHECK(zr::smallest_block_bits(counts, 0, 1000) ==
              std::min({zr::fixed_block_bits(counts), zr::dynamic_block_bits(counts),
                        zr::stored_block_bits(0, 1000)}));
    }
}

TEST_CASE("verification rejects corrupt or mismatching streams") {
    const auto data = zr::test::text_like(5000, 24);
    auto compressed = zr::deflate_compress(data);
    CHECK(zr::verify_deflate(compressed, data));

    auto truncated = compressed;
    truncated.pop_back();
    CHECK_FALSE(zr::verify_deflate(truncated, data));

    auto trailing = compressed;
    trailing.push_back(0);
    CHECK_FALSE(zr::verify_deflate(trailing, data));

    auto other = data;
    other[100] ^= 1;
    CHECK_FALSE(zr::verify_deflate(compressed, other));
}

TEST_CASE("inflate refuses sizes DEFLATE cannot reach") {
    // An empty stored block; a stated size of 1 TiB must fail without allocating it.
    const std::vector<uint8_t> empty_block = {0x01, 0x00, 0x00, 0xFF, 0xFF};
    CHECK(zr::inflate_raw(empty_block, 0).has_value());
    CHECK_FALSE(zr::inflate_raw(empty_block, size_t{1} << 40).has_value());
    const auto big = zr::deflate_compress(std::vector<uint8_t>(1 << 20, 0));
    CHECK(zr::inflate_raw(big, 1 << 20).has_value());  // ~1000:1 is still accepted
}

TEST_CASE("checksums match known values") {
    const std::string s = "123456789";
    const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    CHECK(zr::crc32(bytes) == 0xCBF43926u);
    CHECK(zr::adler32(bytes) == 0x091E01DEu);
}
