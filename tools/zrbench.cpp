// SPDX-License-Identifier: MIT
// zrbench: compresses files to raw DEFLATE in memory and reports size and time.
//
//   zrbench [-i ITERATIONS] [-d MATCH_DEPTH] [-j THREADS] FILE...
//
// Prints one line per file: <path> TAB <input bytes> TAB <deflate bytes> TAB <seconds>.
// Every result is verified by decompression; a mismatch is a fatal error.

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "cli/utf8.hpp"
#include "core/deflate.hpp"
#include "core/inflate.hpp"

namespace {

bool read_file(const std::filesystem::path& path, std::vector<uint8_t>& data) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return !in.bad();
}

int bench_main(const std::vector<std::string>& args) {
    zr::DeflateOptions options;
    std::vector<std::string> files;
    for (size_t i = 0; i < args.size(); ++i) {
        if ((args[i] == "-i" || args[i] == "-d" || args[i] == "-j") && i + 1 < args.size()) {
            const unsigned value = static_cast<unsigned>(std::stoul(args[i + 1]));
            (args[i] == "-i"   ? options.iterations
             : args[i] == "-d" ? options.match_depth
                               : options.threads) = value;
            ++i;
        } else {
            files.push_back(args[i]);
        }
    }
    if (files.empty()) {
        std::fputs("usage: zrbench [-i ITERATIONS] [-d MATCH_DEPTH] [-j THREADS] FILE...\n", stderr);
        return 1;
    }

    for (const std::string& file : files) {
        std::vector<uint8_t> data;
        if (!read_file(zr::cli::path_from_utf8(file), data)) {
            std::fprintf(stderr, "zrbench: cannot read %s\n", file.c_str());
            return 2;
        }
        const auto start = std::chrono::steady_clock::now();
        const std::vector<uint8_t> compressed = zr::deflate_compress(data, options);
        const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
        if (!zr::verify_deflate(compressed, data)) {
            std::fprintf(stderr, "zrbench: VERIFICATION FAILED for %s\n", file.c_str());
            return 3;
        }
        std::printf("%s\t%zu\t%zu\t%.3f\n", file.c_str(), data.size(), compressed.size(),
                    elapsed.count());
        std::fflush(stdout);
    }
    return 0;
}

}  // namespace

ZR_DEFINE_MAIN(bench_main)
