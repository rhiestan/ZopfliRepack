// SPDX-License-Identifier: MIT
#include "core/block_writer.hpp"

#include <algorithm>
#include <cassert>

#include "core/huffman.hpp"

namespace zr {

using namespace deflate;

namespace {

constexpr unsigned codelen_extra_bits(unsigned symbol) {
    return symbol == 16 ? 2 : symbol == 17 ? 3 : symbol == 18 ? 7 : 0;
}

// Run-length codes the concatenated code length sequence. Each of the repeat
// symbols 16 (repeat previous 3-6x), 17 (3-10 zeros) and 18 (11-138 zeros) can be
// disabled, because using them is not always cheaper once their own code cost
// is taken into account.
void rle_code_lengths(std::span<const uint8_t> seq, bool use16, bool use17, bool use18,
                      std::vector<CodeLengthItem>& items) {
    items.clear();
    size_t i = 0;
    while (i < seq.size()) {
        const uint8_t value = seq[i];
        size_t run = 1;
        while (i + run < seq.size() && seq[i + run] == value) ++run;
        i += run;

        if (value == 0) {
            while (use18 && run >= 11) {
                const size_t n = std::min<size_t>(run, 138);
                items.push_back({18, static_cast<uint8_t>(n - 11)});
                run -= n;
            }
            while (use17 && run >= 3) {
                const size_t n = std::min<size_t>(run, 10);
                items.push_back({17, static_cast<uint8_t>(n - 3)});
                run -= n;
            }
        } else {
            items.push_back({value, 0});
            --run;
            while (use16 && run >= 3) {
                const size_t n = std::min<size_t>(run, 6);
                items.push_back({16, static_cast<uint8_t>(n - 3)});
                run -= n;
            }
        }
        for (; run > 0; --run) items.push_back({value, 0});
    }
}

void write_tokens(BitWriter& out, std::span<const Token> tokens,
                  std::span<const uint8_t> ll_len, std::span<const uint16_t> ll_code,
                  std::span<const uint8_t> d_len, std::span<const uint16_t> d_code) {
    for (Token t : tokens) {
        if (t.is_literal()) {
            out.put_bits(ll_code[t.litlen], ll_len[t.litlen]);
            continue;
        }
        const unsigned li = length_index(t.litlen);
        const unsigned lsym = kFirstLengthSymbol + li;
        out.put_bits(ll_code[lsym], ll_len[lsym]);
        out.put_bits(t.litlen - kLengthBase[li], kLengthExtraBits[li]);
        const unsigned dsym = dist_symbol(t.dist);
        assert(d_len[dsym] != 0);
        out.put_bits(d_code[dsym], d_len[dsym]);
        out.put_bits(t.dist - kDistBase[dsym], kDistExtraBits[dsym]);
    }
    out.put_bits(ll_code[kEndOfBlock], ll_len[kEndOfBlock]);
}

struct FixedCode {
    std::array<uint8_t, kNumLitLenSymbols> ll_len{};
    std::array<uint16_t, kNumLitLenSymbols> ll_code{};
    std::array<uint8_t, kNumDistSymbols> d_len{};
    std::array<uint16_t, kNumDistSymbols> d_code{};

    FixedCode() {
        for (unsigned s = 0; s < kNumLitLenSymbols; ++s) {
            ll_len[s] = static_cast<uint8_t>(fixed_litlen_bits(s));
        }
        d_len.fill(static_cast<uint8_t>(kFixedDistBits));
        build_canonical_codes(ll_len, ll_code);
        build_canonical_codes(d_len, d_code);
    }
};

const FixedCode& fixed_code() {
    static const FixedCode code;
    return code;
}

void write_stored(BitWriter& out, std::span<const uint8_t> bytes, bool final) {
    size_t pos = 0;
    do {
        const size_t n = std::min<size_t>(bytes.size() - pos, kMaxStoredBlockSize);
        const bool last = pos + n == bytes.size();
        out.put_bits(final && last ? 1u : 0u, 1);
        out.put_bits(0, 2);
        out.align_to_byte();
        out.put_bits(static_cast<uint32_t>(n), 16);
        out.put_bits(static_cast<uint32_t>(~n & 0xFFFFu), 16);
        out.put_bytes(bytes.subspan(pos, n));
        pos += n;
    } while (pos < bytes.size());
}

}  // namespace

DynamicHeader build_dynamic_header(const SymbolCounts& counts) {
    DynamicHeader h;
    build_code_lengths(std::span(counts.litlen).first(kNumUsableLitLenSymbols), kMaxCodeBits,
                       std::span(h.litlen_lengths).first(kNumUsableLitLenSymbols));
    build_code_lengths(std::span(counts.dist).first(kNumUsableDistSymbols), kMaxCodeBits,
                       std::span(h.dist_lengths).first(kNumUsableDistSymbols));

    // Some decoders reject a distance code with fewer than two codes, even
    // though RFC 1951 allows it. Two 1-bit codes cost almost nothing.
    if (std::count_if(h.dist_lengths.begin(), h.dist_lengths.end(),
                      [](uint8_t l) { return l != 0; }) < 2) {
        h.dist_lengths[0] = 1;
        h.dist_lengths[1] = 1;
    }

    h.hlit = kNumUsableLitLenSymbols;
    while (h.hlit > 257 && h.litlen_lengths[h.hlit - 1] == 0) --h.hlit;
    h.hdist = kNumUsableDistSymbols;
    while (h.hdist > 1 && h.dist_lengths[h.hdist - 1] == 0) --h.hdist;

    std::vector<uint8_t> seq(h.litlen_lengths.begin(), h.litlen_lengths.begin() + h.hlit);
    seq.insert(seq.end(), h.dist_lengths.begin(), h.dist_lengths.begin() + h.hdist);

    std::vector<CodeLengthItem> items;
    h.header_bits = UINT64_MAX;
    for (unsigned variant = 0; variant < 8; ++variant) {
        rle_code_lengths(seq, variant & 1, variant & 2, variant & 4, items);

        std::array<uint64_t, kNumCodeLengthSymbols> freqs{};
        for (const auto& item : items) ++freqs[item.symbol];
        std::array<uint8_t, kNumCodeLengthSymbols> cl_len{};
        build_code_lengths(freqs, kMaxCodeLengthCodeBits, cl_len);

        unsigned hclen = kNumCodeLengthSymbols;
        while (hclen > 4 && cl_len[kCodeLengthOrder[hclen - 1]] == 0) --hclen;

        uint64_t bits = 5 + 5 + 4 + 3 * uint64_t{hclen};
        for (const auto& item : items) bits += cl_len[item.symbol] + codelen_extra_bits(item.symbol);

        if (bits < h.header_bits) {
            h.header_bits = bits;
            h.hclen = hclen;
            h.codelen_lengths = cl_len;
            h.items = items;
        }
    }
    return h;
}

uint64_t data_bits(const SymbolCounts& counts, std::span<const uint8_t> litlen_lengths,
                   std::span<const uint8_t> dist_lengths) {
    uint64_t bits = counts.extra_bits;
    for (unsigned s = 0; s < kNumUsableLitLenSymbols; ++s) {
        bits += counts.litlen[s] * litlen_lengths[s];
    }
    for (unsigned s = 0; s < kNumUsableDistSymbols; ++s) {
        bits += counts.dist[s] * dist_lengths[s];
    }
    return bits;
}

uint64_t fixed_block_bits(const SymbolCounts& counts) {
    const auto& f = fixed_code();
    return 3 + data_bits(counts, f.ll_len, f.d_len);
}

uint64_t dynamic_block_bits(const SymbolCounts& counts) {
    const DynamicHeader h = build_dynamic_header(counts);
    return 3 + h.header_bits + data_bits(counts, h.litlen_lengths, h.dist_lengths);
}

uint64_t stored_block_bits(uint64_t bit_pos, size_t size) {
    const uint64_t blocks = size == 0 ? 1 : (size + kMaxStoredBlockSize - 1) / kMaxStoredBlockSize;
    // The first block header may start anywhere; later ones start byte aligned
    // and so always need 5 bits of padding after their 3 header bits.
    const uint64_t first_pad = (8 - (bit_pos + 3) % 8) % 8;
    return blocks * (3 + 32) + first_pad + (blocks - 1) * 5 + 8 * uint64_t{size};
}

void write_block_as(BlockType type, BitWriter& out, std::span<const Token> tokens,
                    std::span<const uint8_t> bytes, bool final) {
    switch (type) {
        case BlockType::Stored:
            write_stored(out, bytes, final);
            return;
        case BlockType::Fixed: {
            const auto& f = fixed_code();
            out.put_bits(final ? 1u : 0u, 1);
            out.put_bits(1, 2);
            write_tokens(out, tokens, f.ll_len, f.ll_code, f.d_len, f.d_code);
            return;
        }
        case BlockType::Dynamic: {
            const DynamicHeader h = build_dynamic_header(SymbolCounts::of(tokens));
            out.put_bits(final ? 1u : 0u, 1);
            out.put_bits(2, 2);
            out.put_bits(h.hlit - 257, 5);
            out.put_bits(h.hdist - 1, 5);
            out.put_bits(h.hclen - 4, 4);
            for (unsigned i = 0; i < h.hclen; ++i) {
                out.put_bits(h.codelen_lengths[kCodeLengthOrder[i]], 3);
            }
            std::array<uint16_t, kNumCodeLengthSymbols> cl_code{};
            build_canonical_codes(h.codelen_lengths, cl_code);
            for (const auto& item : h.items) {
                out.put_bits(cl_code[item.symbol], h.codelen_lengths[item.symbol]);
                out.put_bits(item.extra, codelen_extra_bits(item.symbol));
            }
            std::array<uint16_t, kNumLitLenSymbols> ll_code{};
            std::array<uint16_t, kNumDistSymbols> d_code{};
            build_canonical_codes(h.litlen_lengths, ll_code);
            build_canonical_codes(h.dist_lengths, d_code);
            write_tokens(out, tokens, h.litlen_lengths, ll_code, h.dist_lengths, d_code);
            return;
        }
    }
}

BlockType write_block(BitWriter& out, std::span<const Token> tokens,
                      std::span<const uint8_t> bytes, bool final) {
    const SymbolCounts counts = SymbolCounts::of(tokens);
    const uint64_t fixed = fixed_block_bits(counts);
    const uint64_t dynamic = dynamic_block_bits(counts);
    const uint64_t stored = stored_block_bits(out.bit_size(), bytes.size());

    BlockType type = BlockType::Dynamic;
    if (fixed <= dynamic) type = BlockType::Fixed;
    if (stored < std::min(fixed, dynamic)) type = BlockType::Stored;
    write_block_as(type, out, tokens, bytes, final);
    return type;
}

}  // namespace zr
