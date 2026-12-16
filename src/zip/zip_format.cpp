// SPDX-License-Identifier: MIT
#include "zip/zip_format.hpp"

#include <algorithm>
#include <limits>

namespace zr::zip {

namespace {

constexpr uint32_t kSigLocal = 0x04034b50;
constexpr uint32_t kSigCentral = 0x02014b50;
constexpr uint32_t kSigEnd = 0x06054b50;
constexpr uint32_t kSigZip64End = 0x06064b50;
constexpr uint32_t kSigZip64Locator = 0x07064b50;
constexpr uint32_t kSigDescriptor = 0x08074b50;

constexpr size_t kLocalSize = 30;
constexpr size_t kCentralSize = 46;
constexpr size_t kEndSize = 22;
constexpr size_t kZip64EndSize = 56;
constexpr size_t kZip64LocatorSize = 20;
constexpr uint32_t kMax32 = 0xFFFFFFFF;
constexpr uint16_t kMax16 = 0xFFFF;

constexpr uint16_t kVersionZip64 = 45;

uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t get32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint64_t get64(const uint8_t* p) {
    return static_cast<uint64_t>(get32(p)) | (static_cast<uint64_t>(get32(p + 4)) << 32);
}

void put16(std::vector<uint8_t>& v, uint64_t x) {
    v.push_back(static_cast<uint8_t>(x));
    v.push_back(static_cast<uint8_t>(x >> 8));
}
void put32(std::vector<uint8_t>& v, uint64_t x) {
    put16(v, x & 0xFFFF);
    put16(v, (x >> 16) & 0xFFFF);
}
void put64(std::vector<uint8_t>& v, uint64_t x) {
    put32(v, x & kMax32);
    put32(v, x >> 32);
}
void put_bytes(std::vector<uint8_t>& v, const void* data, size_t n) {
    const auto* p = static_cast<const uint8_t*>(data);
    v.insert(v.end(), p, p + n);
}

// Finds the data of the first extra field with header `id`.
bool find_extra(const std::vector<uint8_t>& extra, uint16_t id, const uint8_t*& data,
                size_t& size) {
    size_t pos = 0;
    while (pos + 4 <= extra.size()) {
        const uint16_t field_id = get16(&extra[pos]);
        const uint16_t field_size = get16(&extra[pos + 2]);
        if (pos + 4 + field_size > extra.size()) return false;
        if (field_id == id) {
            data = extra.data() + pos + 4;
            size = field_size;
            return true;
        }
        pos += 4 + size_t{field_size};
    }
    return false;
}

bool read_vector(ByteSource& in, uint64_t offset, size_t n, std::vector<uint8_t>& out) {
    out.resize(n);
    return in.read_at(offset, out);
}

// Locates the end of central directory record. Prefers a record that ends
// exactly at the end of the file (its comment included); otherwise accepts the
// last plausible one (archives with trailing garbage).
bool find_end_record(ByteSource& in, uint64_t& end_pos, std::vector<uint8_t>& record) {
    const uint64_t size = in.size();
    if (size < kEndSize) return false;
    const size_t tail_size =
        static_cast<size_t>(std::min<uint64_t>(size, kEndSize + std::numeric_limits<uint16_t>::max()));
    std::vector<uint8_t> tail;
    if (!read_vector(in, size - tail_size, tail_size, tail)) return false;
    size_t fallback = SIZE_MAX;
    for (size_t p = tail_size - kEndSize + 1; p-- > 0;) {
        if (get32(&tail[p]) != kSigEnd) continue;
        const size_t comment_size = get16(&tail[p + 20]);
        if (p + kEndSize + comment_size == tail_size) {
            fallback = p;
            break;
        }
        if (fallback == SIZE_MAX && p + kEndSize + comment_size <= tail_size) fallback = p;
    }
    if (fallback == SIZE_MAX) return false;
    end_pos = size - tail_size + fallback;
    const size_t comment_size = get16(&tail[fallback + 20]);
    record.assign(tail.begin() + static_cast<ptrdiff_t>(fallback),
                  tail.begin() + static_cast<ptrdiff_t>(fallback + kEndSize + comment_size));
    return true;
}

}  // namespace

std::vector<uint8_t> strip_extra(const std::vector<uint8_t>& extra, uint16_t id) {
    std::vector<uint8_t> out;
    size_t pos = 0;
    while (pos + 4 <= extra.size()) {
        const uint16_t field_id = get16(&extra[pos]);
        const size_t field_size = get16(&extra[pos + 2]);
        if (pos + 4 + field_size > extra.size()) break;
        if (field_id != id) put_bytes(out, &extra[pos], 4 + field_size);
        pos += 4 + field_size;
    }
    put_bytes(out, extra.data() + pos, extra.size() - pos);
    return out;
}

std::string read_archive(ByteSource& in, Archive& archive) {
    archive = {};
    uint64_t end_pos = 0;
    std::vector<uint8_t> end;
    if (!find_end_record(in, end_pos, end)) return "not a ZIP archive (no end of central directory)";

    const uint16_t disk = get16(&end[4]);
    const uint16_t cd_disk = get16(&end[6]);
    const uint16_t entries_on_disk = get16(&end[8]);
    uint64_t num_entries = get16(&end[10]);
    uint64_t cd_size = get32(&end[12]);
    uint64_t cd_offset = get32(&end[16]);
    archive.comment.assign(end.begin() + kEndSize, end.end());

    // Zip64 end records, if present, take precedence.
    uint64_t cd_end = end_pos;
    bool zip64 = false;
    if (end_pos >= kZip64LocatorSize) {
        std::vector<uint8_t> loc;
        if (read_vector(in, end_pos - kZip64LocatorSize, kZip64LocatorSize, loc) &&
            get32(&loc[0]) == kSigZip64Locator) {
            if (get32(&loc[4]) != 0 || get32(&loc[16]) > 1) {
                return "multi-volume archives are not supported";
            }
            // The locator's offset may be relative to a stub; the record normally
            // sits right before the locator.
            const uint64_t stated = get64(&loc[8]);
            std::vector<uint8_t> rec;
            uint64_t rec_pos = UINT64_MAX;
            if (end_pos >= kZip64LocatorSize + kZip64EndSize) {
                const uint64_t guess = end_pos - kZip64LocatorSize - kZip64EndSize;
                if (read_vector(in, guess, kZip64EndSize, rec) && get32(&rec[0]) == kSigZip64End) {
                    rec_pos = guess;
                }
            }
            if (rec_pos == UINT64_MAX && read_vector(in, stated, kZip64EndSize, rec) &&
                get32(&rec[0]) == kSigZip64End) {
                rec_pos = stated;
            }
            if (rec_pos == UINT64_MAX) return "Zip64 end of central directory record not found";
            if (get32(&rec[16]) != 0 || get32(&rec[20]) != 0 ||
                get64(&rec[24]) != get64(&rec[32])) {
                return "multi-volume archives are not supported";
            }
            num_entries = get64(&rec[32]);
            cd_size = get64(&rec[40]);
            cd_offset = get64(&rec[48]);
            cd_end = rec_pos;
            zip64 = true;
        }
    }
    if (!zip64 && (disk != 0 || cd_disk != 0 || entries_on_disk != num_entries)) {
        return "multi-volume archives are not supported";
    }
    if (cd_size > cd_end) return "corrupt central directory size";
    const uint64_t cd_start = cd_end - cd_size;
    if (cd_start < cd_offset) return "corrupt central directory offset";
    archive.offset_base = cd_start - cd_offset;
    if (cd_size > std::numeric_limits<size_t>::max()) return "central directory too large";

    std::vector<uint8_t> cd;
    if (!read_vector(in, cd_start, static_cast<size_t>(cd_size), cd)) {
        return "cannot read central directory";
    }
    size_t pos = 0;
    while (pos < cd.size()) {
        if (cd.size() - pos < kCentralSize || get32(&cd[pos]) != kSigCentral) {
            return "corrupt central directory entry";
        }
        const uint8_t* h = &cd[pos];
        Entry e;
        e.version_made_by = get16(h + 4);
        e.version_needed = get16(h + 6);
        e.flags = get16(h + 8);
        e.method = get16(h + 10);
        e.mod_time = get16(h + 12);
        e.mod_date = get16(h + 14);
        e.crc32 = get32(h + 16);
        e.compressed_size = get32(h + 20);
        e.uncompressed_size = get32(h + 24);
        const size_t name_size = get16(h + 28);
        const size_t extra_size = get16(h + 30);
        const size_t comment_size = get16(h + 32);
        uint32_t disk_start = get16(h + 34);
        e.internal_attributes = get16(h + 36);
        e.external_attributes = get32(h + 38);
        e.local_header_offset = get32(h + 42);
        if (cd.size() - pos - kCentralSize < name_size + extra_size + comment_size) {
            return "corrupt central directory entry";
        }
        const uint8_t* var = h + kCentralSize;
        e.name.assign(reinterpret_cast<const char*>(var), name_size);
        e.central_extra.assign(var + name_size, var + name_size + extra_size);
        e.comment.assign(var + name_size + extra_size, var + name_size + extra_size + comment_size);
        pos += kCentralSize + name_size + extra_size + comment_size;

        if (e.flags & kFlagMaskedHeaders) return "archives with encrypted central directory are not supported";

        // Zip64 values appear in a fixed order, only for saturated fields.
        const bool need_usize = e.uncompressed_size == kMax32;
        const bool need_csize = e.compressed_size == kMax32;
        const bool need_offset = e.local_header_offset == kMax32;
        const bool need_disk = disk_start == kMax16;
        if (need_usize || need_csize || need_offset || need_disk) {
            const uint8_t* z = nullptr;
            size_t z_size = 0;
            if (!find_extra(e.central_extra, kExtraZip64, z, z_size)) {
                return "missing Zip64 extra field in " + e.name;
            }
            size_t zp = 0;
            auto take64 = [&](uint64_t& field) {
                if (zp + 8 > z_size) return false;
                field = get64(z + zp);
                zp += 8;
                return true;
            };
            if ((need_usize && !take64(e.uncompressed_size)) ||
                (need_csize && !take64(e.compressed_size)) ||
                (need_offset && !take64(e.local_header_offset))) {
                return "corrupt Zip64 extra field in " + e.name;
            }
            if (need_disk) {
                if (zp + 4 > z_size) return "corrupt Zip64 extra field in " + e.name;
                disk_start = get32(z + zp);
            }
        }
        if (disk_start != 0) return "multi-volume archives are not supported";
        e.local_header_offset += archive.offset_base;
        archive.entries.push_back(std::move(e));
    }
    if (zip64 ? archive.entries.size() != num_entries
              : (archive.entries.size() & 0xFFFF) != num_entries) {
        return "central directory entry count mismatch";
    }

    uint64_t first_member = cd_start;
    for (Entry& e : archive.entries) {
        std::vector<uint8_t> h;
        if (!read_vector(in, e.local_header_offset, kLocalSize, h) || get32(&h[0]) != kSigLocal) {
            return "corrupt local header of " + e.name;
        }
        const size_t name_size = get16(&h[26]);
        const size_t extra_size = get16(&h[28]);
        if (!read_vector(in, e.local_header_offset + kLocalSize + name_size, extra_size,
                         e.local_extra)) {
            return "corrupt local header of " + e.name;
        }
        const uint8_t* z = nullptr;
        size_t z_size = 0;
        e.local_has_zip64 = find_extra(e.local_extra, kExtraZip64, z, z_size);
        e.data_offset = e.local_header_offset + kLocalSize + name_size + extra_size;
        if (e.data_offset > in.size() || e.compressed_size > in.size() - e.data_offset) {
            return "truncated data of " + e.name;
        }
        first_member = std::min(first_member, e.local_header_offset);
    }
    archive.prefix_size = first_member;
    return {};
}

bool local_needs_zip64(const EntryLayout& layout) {
    return layout.compressed_size >= kMax32 || layout.uncompressed_size >= kMax32;
}

std::vector<uint8_t> local_header(const Entry& e, const EntryLayout& layout) {
    const bool zip64 = local_needs_zip64(layout);
    // With a data descriptor, the local header carries zeros instead.
    const bool deferred = (layout.flags & kFlagDataDescriptor) != 0;
    const uint64_t csize = deferred ? 0 : layout.compressed_size;
    const uint64_t usize = deferred ? 0 : layout.uncompressed_size;

    std::vector<uint8_t> extra = strip_extra(e.local_extra, kExtraZip64);
    if (zip64) {
        std::vector<uint8_t> z;
        put16(z, kExtraZip64);
        put16(z, 16);
        put64(z, usize);
        put64(z, csize);
        extra.insert(extra.begin(), z.begin(), z.end());
    }

    std::vector<uint8_t> h;
    h.reserve(kLocalSize + e.name.size() + extra.size());
    put32(h, kSigLocal);
    put16(h, zip64 ? std::max(layout.version_needed, kVersionZip64) : layout.version_needed);
    put16(h, layout.flags);
    put16(h, layout.method);
    put16(h, e.mod_time);
    put16(h, e.mod_date);
    put32(h, deferred ? 0 : layout.crc32);
    put32(h, zip64 ? kMax32 : csize);
    put32(h, zip64 ? kMax32 : usize);
    put16(h, e.name.size());
    put16(h, extra.size());
    put_bytes(h, e.name.data(), e.name.size());
    put_bytes(h, extra.data(), extra.size());
    return h;
}

std::vector<uint8_t> data_descriptor(const EntryLayout& layout, bool zip64) {
    std::vector<uint8_t> d;
    put32(d, kSigDescriptor);
    put32(d, layout.crc32);
    if (zip64) {
        put64(d, layout.compressed_size);
        put64(d, layout.uncompressed_size);
    } else {
        put32(d, layout.compressed_size);
        put32(d, layout.uncompressed_size);
    }
    return d;
}

std::vector<uint8_t> central_header(const Entry& e, const EntryLayout& layout) {
    const bool big_usize = layout.uncompressed_size >= kMax32;
    const bool big_csize = layout.compressed_size >= kMax32;
    const bool big_offset = layout.local_header_offset >= kMax32;
    const bool zip64 = big_usize || big_csize || big_offset;

    std::vector<uint8_t> extra = strip_extra(e.central_extra, kExtraZip64);
    if (zip64) {
        std::vector<uint8_t> z;
        put16(z, kExtraZip64);
        put16(z, 8u * (unsigned{big_usize} + unsigned{big_csize} + unsigned{big_offset}));
        if (big_usize) put64(z, layout.uncompressed_size);
        if (big_csize) put64(z, layout.compressed_size);
        if (big_offset) put64(z, layout.local_header_offset);
        extra.insert(extra.begin(), z.begin(), z.end());
    }

    std::vector<uint8_t> h;
    h.reserve(kCentralSize + e.name.size() + extra.size() + e.comment.size());
    put32(h, kSigCentral);
    put16(h, e.version_made_by);
    put16(h, zip64 || local_needs_zip64(layout)
                 ? std::max(layout.version_needed, kVersionZip64)
                 : layout.version_needed);
    put16(h, layout.flags);
    put16(h, layout.method);
    put16(h, e.mod_time);
    put16(h, e.mod_date);
    put32(h, layout.crc32);
    put32(h, big_csize ? kMax32 : layout.compressed_size);
    put32(h, big_usize ? kMax32 : layout.uncompressed_size);
    put16(h, e.name.size());
    put16(h, extra.size());
    put16(h, e.comment.size());
    put16(h, 0);  // disk number start
    put16(h, e.internal_attributes);
    put32(h, e.external_attributes);
    put32(h, big_offset ? kMax32 : layout.local_header_offset);
    put_bytes(h, e.name.data(), e.name.size());
    put_bytes(h, extra.data(), extra.size());
    put_bytes(h, e.comment.data(), e.comment.size());
    return h;
}

std::vector<uint8_t> end_records(uint64_t num_entries, uint64_t cd_offset, uint64_t cd_size,
                                 uint64_t position, const std::vector<uint8_t>& comment) {
    const bool big_count = num_entries >= kMax16;
    const bool big_size = cd_size >= kMax32;
    const bool big_offset = cd_offset >= kMax32;
    std::vector<uint8_t> r;
    if (big_count || big_size || big_offset) {
        put32(r, kSigZip64End);
        put64(r, kZip64EndSize - 12);  // size of the rest of the record
        put16(r, kVersionZip64);       // version made by
        put16(r, kVersionZip64);       // version needed
        put32(r, 0);                   // this disk
        put32(r, 0);                   // disk with the central directory
        put64(r, num_entries);
        put64(r, num_entries);
        put64(r, cd_size);
        put64(r, cd_offset);

        put32(r, kSigZip64Locator);
        put32(r, 0);
        put64(r, position);
        put32(r, 1);  // total number of disks
    }
    put32(r, kSigEnd);
    put16(r, 0);
    put16(r, 0);
    put16(r, big_count ? kMax16 : num_entries);
    put16(r, big_count ? kMax16 : num_entries);
    put32(r, big_size ? kMax32 : cd_size);
    put32(r, big_offset ? kMax32 : cd_offset);
    put16(r, comment.size());
    put_bytes(r, comment.data(), comment.size());
    return r;
}

}  // namespace zr::zip
