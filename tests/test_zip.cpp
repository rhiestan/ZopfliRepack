// SPDX-License-Identifier: MIT
#include <doctest/doctest.h>

#include <string>
#include <utility>
#include <vector>

#include "core/checksum.hpp"
#include "core/deflate.hpp"
#include "test_util.hpp"
#include "zip/io.hpp"
#include "zip/recompress.hpp"
#include "zip/zip_format.hpp"

namespace {

using namespace zr::zip;

struct Member {
    std::string name;
    std::vector<uint8_t> data;
    uint16_t method = kMethodStored;
    bool descriptor = false;
    std::vector<uint8_t> extra;
    std::string comment;
};

Member member(std::string name, std::vector<uint8_t> data, uint16_t method = kMethodStored,
              bool descriptor = false, std::vector<uint8_t> extra = {}, std::string comment = {}) {
    return {std::move(name), std::move(data), method, descriptor, std::move(extra),
            std::move(comment)};
}

// Builds an archive with our own serialisers (members stored or deflated with
// few iterations), optionally behind a stub.
std::vector<uint8_t> build_archive(const std::vector<Member>& members, size_t stub_size = 0,
                                   bool relative_offsets = false,
                                   const std::string& comment = {}) {
    MemorySink out;
    std::vector<uint8_t> stub(stub_size, 0x5A);
    REQUIRE(out.write(stub));
    const uint64_t base = relative_offsets ? stub_size : 0;
    std::vector<Entry> entries;
    std::vector<EntryLayout> layouts;
    for (const Member& m : members) {
        Entry e;
        e.name = m.name;
        e.mod_time = 0x6000;
        e.mod_date = 0x5A21;
        e.external_attributes = 0x81A40000;
        e.local_extra = m.extra;
        e.central_extra = m.extra;
        e.comment.assign(m.comment.begin(), m.comment.end());
        std::vector<uint8_t> payload = m.data;
        if (m.method == kMethodDeflate) {
            zr::DeflateOptions o;
            o.iterations = 1;
            payload = zr::deflate_compress(m.data, o);
        }
        EntryLayout l{20,
                      static_cast<uint16_t>(m.descriptor ? kFlagDataDescriptor : 0),
                      m.method,
                      zr::crc32(m.data),
                      payload.size(),
                      m.data.size(),
                      out.position() - base};
        REQUIRE(out.write(local_header(e, l)));
        REQUIRE(out.write(payload));
        if (m.descriptor) REQUIRE(out.write(data_descriptor(l, false)));
        entries.push_back(e);
        layouts.push_back(l);
    }
    const uint64_t cd_start = out.position();
    for (size_t i = 0; i < entries.size(); ++i) REQUIRE(out.write(central_header(entries[i], layouts[i])));
    const uint64_t cd_end = out.position();
    REQUIRE(out.write(end_records(entries.size(), cd_start - base, cd_end - cd_start, cd_end - base,
                                  std::vector<uint8_t>(comment.begin(), comment.end()))));
    return out.data();
}

std::vector<uint8_t> recompress(const std::vector<uint8_t>& zip, std::string& error) {
    MemorySource in(zip);
    Archive archive;
    error = read_archive(in, archive);
    if (!error.empty()) return {};
    RecompressOptions options;
    options.deflate.iterations = 2;
    options.threads = 3;
    MemorySink out;
    RecompressResult result = recompress_archive(in, archive, out, options);
    error = result.error;
    if (!error.empty()) return {};
    MemorySource check(out.data());
    error = verify_rewritten(in, archive, check);
    return out.data();
}

std::vector<uint8_t> bytes(const std::string& s) { return {s.begin(), s.end()}; }

}  // namespace

TEST_CASE("strip_extra removes only the given field") {
    const std::vector<uint8_t> extra = {0x01, 0x00, 0x02, 0x00, 0xAA, 0xBB,  // id 1
                                        0x55, 0x54, 0x01, 0x00, 0xCC,        // id 0x5455
                                        0x01, 0x00, 0x00, 0x00};             // id 1, empty
    CHECK(strip_extra(extra, 0x0001) == std::vector<uint8_t>{0x55, 0x54, 0x01, 0x00, 0xCC});
    CHECK(strip_extra(extra, 0x9999) == extra);
}

TEST_CASE("archives round-trip through recompression") {
    const auto text = zr::test::text_like(60000, 3);
    const auto noise = zr::test::random_bytes(5000, 4);
    std::vector<Member> members = {
        member("mimetype", bytes("application/epub+zip")),
        member("dir/", {}),
        member("dir/empty.txt", {}),
        member("dir/text.txt", text, kMethodStored),
        member("dir/text2.txt", text, kMethodDeflate, true, {0x55, 0x54, 0x05, 0x00, 1, 2, 3, 4, 5},
               "c"),
        member("noise.bin", noise, kMethodStored),
        member("noise2.bin", noise, kMethodDeflate),
    };
    for (size_t stub : {size_t{0}, size_t{1000}}) {
        for (bool relative : {false, true}) {
            if (stub == 0 && relative) continue;
            CAPTURE(stub);
            CAPTURE(relative);
            const auto zip = build_archive(members, stub, relative, "archive comment");
            std::string error;
            const auto out = recompress(zip, error);
            REQUIRE(error.empty());
            CHECK(out.size() < zip.size());
            // The stub is kept verbatim.
            CHECK(std::equal(zip.begin(), zip.begin() + static_cast<ptrdiff_t>(stub), out.begin()));

            MemorySource src(out);
            Archive a;
            REQUIRE(read_archive(src, a).empty());
            REQUIRE(a.entries.size() == members.size());
            CHECK(a.comment == bytes("archive comment"));
            CHECK(a.entries[0].method == kMethodStored);  // mimetype stays stored and first
            CHECK(a.entries[3].method == kMethodDeflate);
            CHECK(a.entries[4].comment == bytes("c"));
            CHECK((a.entries[4].flags & kFlagDataDescriptor) == 0);
            CHECK(strip_extra(a.entries[4].local_extra, kExtraZip64) == members[4].extra);
            CHECK(a.entries[5].compressed_size <= noise.size());
            for (const Entry& e : a.entries) CHECK(e.external_attributes == 0x81A40000);
        }
    }
}

TEST_CASE("encrypted and unknown-method members are copied unchanged") {
    std::vector<Member> members = {member("a.txt", zr::test::text_like(20000, 5)),
                                   member("b.lzma", zr::test::random_bytes(3000, 6), 14)};
    auto zip = build_archive(members);
    // Turn "a.txt" into an encrypted-looking member: set flag bit 0 in both headers.
    MemorySource src(zip);
    Archive a;
    REQUIRE(read_archive(src, a).empty());
    zip[a.entries[0].local_header_offset + 6] |= 1;
    // Central header of the first member follows the last member's data.
    const size_t cd = a.entries[1].data_offset + a.entries[1].compressed_size;
    zip[cd + 8] |= 1;

    std::string error;
    const auto out = recompress(zip, error);
    REQUIRE(error.empty());
    MemorySource o(out);
    Archive b;
    REQUIRE(read_archive(o, b).empty());
    for (size_t i = 0; i < 2; ++i) {
        CHECK(b.entries[i].method == a.entries[i].method);
        CHECK(b.entries[i].compressed_size == a.entries[i].compressed_size);
        CHECK(std::equal(out.begin() + static_cast<ptrdiff_t>(b.entries[i].data_offset),
                         out.begin() + static_cast<ptrdiff_t>(b.entries[i].data_offset +
                                                              b.entries[i].compressed_size),
                         zip.begin() + static_cast<ptrdiff_t>(a.entries[i].data_offset)));
    }
}

TEST_CASE("corrupt archives are rejected") {
    std::vector<Member> members = {member("a.txt", zr::test::text_like(20000, 7), kMethodDeflate)};
    const auto zip = build_archive(members);
    std::string error;

    SUBCASE("not a ZIP") {
        const auto junk = zr::test::random_bytes(1000, 8);
        recompress(junk, error);
        CHECK_FALSE(error.empty());
    }
    SUBCASE("truncated") {
        const std::vector<uint8_t> cut(zip.begin(), zip.begin() + static_cast<ptrdiff_t>(zip.size() / 2));
        recompress(cut, error);
        CHECK_FALSE(error.empty());
    }
    SUBCASE("CRC mismatch") {
        auto bad = zip;
        MemorySource src(bad);
        Archive a;
        REQUIRE(read_archive(src, a).empty());
        // Change the stored CRC in the central directory.
        const size_t cd = a.entries[0].data_offset + a.entries[0].compressed_size;
        bad[cd + 16] ^= 0xFF;
        recompress(bad, error);
        CHECK(error.find("CRC") != std::string::npos);
    }
    SUBCASE("impossible uncompressed size") {
        // 4 GiB claimed for 20 kB of data: refused without allocating 4 GiB.
        auto bad = zip;
        MemorySource src(bad);
        Archive a;
        REQUIRE(read_archive(src, a).empty());
        const size_t cd = a.entries[0].data_offset + a.entries[0].compressed_size;
        for (int i = 0; i < 4; ++i) bad[cd + 24 + static_cast<size_t>(i)] = 0xF0;
        recompress(bad, error);
        CHECK(error.find("cannot decompress") != std::string::npos);
    }
}
