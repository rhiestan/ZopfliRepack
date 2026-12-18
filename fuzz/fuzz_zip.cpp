// SPDX-License-Identifier: MIT
// Fuzz target: ZIP parsing and recompression.
//
// Any input may be rejected, but an archive that is rewritten must hold the
// same members as the original (checked by verify_rewritten).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string>

#include "zip/io.hpp"
#include "zip/recompress.hpp"
#include "zip/zip_format.hpp"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    zr::zip::MemorySource in(std::span<const uint8_t>(data, size));
    zr::zip::Archive archive;
    if (!zr::zip::read_archive(in, archive).empty()) return 0;

    zr::zip::RecompressOptions options;
    options.deflate.iterations = 1;
    options.threads = 1;
    options.verify = true;
    options.memory_budget = uint64_t{64} << 20;
    zr::zip::MemorySink out;
    if (!zr::zip::recompress_archive(in, archive, out, options).error.empty()) return 0;

    zr::zip::MemorySource rewritten(out.data());
    const std::string err = zr::zip::verify_rewritten(in, archive, rewritten);
    if (!err.empty()) {
        std::fprintf(stderr, "fuzz_zip: rewritten archive differs: %s\n", err.c_str());
        std::abort();
    }
    return 0;
}
