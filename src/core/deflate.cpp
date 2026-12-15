// SPDX-License-Identifier: MIT
#include "core/deflate.hpp"

#include <algorithm>

#include "core/bit_writer.hpp"
#include "core/block_writer.hpp"
#include "core/checksum.hpp"
#include "core/lz77_parse.hpp"

namespace zr {

namespace {

// Baseline block layout: a new block every kTokensPerBlock tokens. The
// optimising engine will replace this with cost-driven block splitting.
constexpr size_t kTokensPerBlock = 16384;

void deflate_into(BitWriter& out, std::span<const uint8_t> input,
                  const DeflateOptions& /*options*/) {
    std::vector<Token> tokens;
    tokens.reserve(input.size() / 2 + 16);
    parse_lazy(input.data(), input.size(), LazyParseParams{}, tokens);

    if (tokens.empty()) {
        write_block(out, {}, {}, true);
        return;
    }
    size_t byte_pos = 0;
    for (size_t first = 0; first < tokens.size(); first += kTokensPerBlock) {
        const size_t count = std::min(kTokensPerBlock, tokens.size() - first);
        const std::span<const Token> block(tokens.data() + first, count);
        size_t block_bytes = 0;
        for (Token t : block) block_bytes += t.span_length();
        const bool final = first + count == tokens.size();
        write_block(out, block, input.subspan(byte_pos, block_bytes), final);
        byte_pos += block_bytes;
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
