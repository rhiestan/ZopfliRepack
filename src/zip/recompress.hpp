// SPDX-License-Identifier: MIT
// Rewrites a ZIP archive with every member recompressed as small as possible.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "core/deflate.hpp"
#include "zip/io.hpp"
#include "zip/zip_format.hpp"

namespace zr::zip {

enum class EntryAction {
    Recompressed,  // new DEFLATE data
    Stored,        // now stored uncompressed (smallest)
    Kept,          // original data was already smallest
    Copied,        // encrypted or unsupported method: copied unchanged
};

struct EntryReport {
    const Entry* entry;
    EntryAction action;
    uint16_t method;  // method written
    uint64_t old_compressed_size;
    uint64_t new_compressed_size;
};

struct RecompressOptions {
    DeflateOptions deflate;
    unsigned threads = 0;  // 0: one per hardware thread
    bool verify = true;    // decompress every new DEFLATE stream and compare
    // Upper bound for the data held in memory by entries in flight (input and
    // output of entries being compressed or waiting to be written). A single
    // larger entry is still processed, alone.
    uint64_t memory_budget = uint64_t{1} << 30;
    // Called in archive order from the calling thread as members are written.
    std::function<void(const EntryReport&)> on_entry;
};

struct RecompressResult {
    std::string error;  // empty on success
    uint64_t input_size = 0;
    uint64_t output_size = 0;
};

// Writes `archive` (read from `in`) to `out` with recompressed members. Each
// member keeps whichever is smallest: its original data, a new DEFLATE stream
// or stored data. Names, times, attributes, comments and extra fields are kept.
RecompressResult recompress_archive(ByteSource& in, const Archive& archive, ByteSink& out,
                                    const RecompressOptions& options);

// Checks that `rewritten` holds the same members as `original` (read from
// `original_in`): same names, sizes and CRCs, every member decompressing to
// data with that CRC, and unchanged data for members that were copied.
// Returns an empty string on success.
std::string verify_rewritten(ByteSource& original_in, const Archive& original,
                             ByteSource& rewritten);

}  // namespace zr::zip
