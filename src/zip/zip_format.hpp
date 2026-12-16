// SPDX-License-Identifier: MIT
// Reading and writing the ZIP container (PKWARE APPNOTE 6.3), including Zip64.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "zip/io.hpp"

namespace zr::zip {

inline constexpr uint16_t kMethodStored = 0;
inline constexpr uint16_t kMethodDeflate = 8;

inline constexpr uint16_t kFlagEncrypted = 1u << 0;
inline constexpr uint16_t kFlagDataDescriptor = 1u << 3;
inline constexpr uint16_t kFlagStrongEncryption = 1u << 6;
inline constexpr uint16_t kFlagMaskedHeaders = 1u << 13;

inline constexpr uint16_t kExtraZip64 = 0x0001;

// One archive member, as described by the central directory (with Zip64
// values resolved) and its local header.
struct Entry {
    uint16_t version_made_by = 0;
    uint16_t version_needed = 0;
    uint16_t flags = 0;
    uint16_t method = 0;
    uint16_t mod_time = 0;
    uint16_t mod_date = 0;
    uint32_t crc32 = 0;
    uint64_t compressed_size = 0;
    uint64_t uncompressed_size = 0;
    uint16_t internal_attributes = 0;
    uint32_t external_attributes = 0;
    std::string name;  // raw bytes as stored
    std::vector<uint8_t> central_extra;
    std::vector<uint8_t> local_extra;
    std::vector<uint8_t> comment;

    uint64_t local_header_offset = 0;  // absolute position in the file
    uint64_t data_offset = 0;          // absolute position of the compressed data
    bool local_has_zip64 = false;      // local header carries a Zip64 extra field

    [[nodiscard]] bool encrypted() const {
        return (flags & (kFlagEncrypted | kFlagStrongEncryption)) != 0;
    }
};

struct Archive {
    std::vector<Entry> entries;
    std::vector<uint8_t> comment;
    // Bytes before the first member (self-extractor stub etc.), kept verbatim.
    uint64_t prefix_size = 0;
    // Offsets in the archive are relative to this position in the file (non-zero
    // for archives that were appended to a stub without adjusting offsets).
    uint64_t offset_base = 0;
};

// Parses the archive structure. Returns an empty string on success, otherwise
// a description of the problem.
std::string read_archive(ByteSource& in, Archive& archive);

// Removes extra fields with the given header id from an extra-field block.
// Malformed trailing bytes are kept as they are.
std::vector<uint8_t> strip_extra(const std::vector<uint8_t>& extra, uint16_t id);

// What a rewritten member looks like.
struct EntryLayout {
    uint16_t version_needed;
    uint16_t flags;
    uint16_t method;
    uint32_t crc32;
    uint64_t compressed_size;
    uint64_t uncompressed_size;
    uint64_t local_header_offset;  // relative to the archive's offset base
};

// Serialised local header for `e` with the given layout (Zip64 extra field added
// when the sizes need it; any old one is dropped).
std::vector<uint8_t> local_header(const Entry& e, const EntryLayout& layout);
// Serialised data descriptor (with signature; 8-byte sizes if `zip64`).
std::vector<uint8_t> data_descriptor(const EntryLayout& layout, bool zip64);
// Whether local_header() writes a Zip64 extra field for this layout.
bool local_needs_zip64(const EntryLayout& layout);
// Serialised central directory header.
std::vector<uint8_t> central_header(const Entry& e, const EntryLayout& layout);
// Serialised end records (Zip64 ones when needed) for a central directory of
// `cd_size` bytes at `cd_offset` (relative to the offset base); `position` is
// where the records start, also relative to the offset base.
std::vector<uint8_t> end_records(uint64_t num_entries, uint64_t cd_offset, uint64_t cd_size,
                                 uint64_t position, const std::vector<uint8_t>& comment);

}  // namespace zr::zip
