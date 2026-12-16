// SPDX-License-Identifier: MIT
// zrzip: recompresses ZIP archives.
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

#include "cli/utf8.hpp"
#include "tool_main.hpp"
#include "zip/io.hpp"
#include "zip/recompress.hpp"
#include "zip/zip_format.hpp"

namespace {

namespace fs = std::filesystem;
using zr::cli::Options;
using zr::cli::Verbosity;

constexpr zr::cli::ToolInfo kTool{"zrzip", "ARCHIVE", "recompress ZIP archives to the smallest size"};

std::string utf8(const fs::path& p) { return zr::cli::path_to_utf8(p); }

void print_error(const fs::path& path, const std::string& message) {
    std::fprintf(stderr, "zrzip: %s: %s\n", utf8(path).c_str(), message.c_str());
}

double percent(uint64_t part, uint64_t whole) {
    return whole == 0 ? 100.0 : 100.0 * static_cast<double>(part) / static_cast<double>(whole);
}

const char* action_name(zr::zip::EntryAction a) {
    switch (a) {
        case zr::zip::EntryAction::Recompressed: return "deflated";
        case zr::zip::EntryAction::Stored: return "stored  ";
        case zr::zip::EntryAction::Kept: return "kept    ";
        case zr::zip::EntryAction::Copied: return "copied  ";
    }
    return "?";
}

// A temporary file next to `target`, which is not in use yet.
fs::path temp_path_for(const fs::path& target) {
    for (unsigned n = 0;; ++n) {
        fs::path p = target;
        p += n == 0 ? std::string(".zrtmp") : ".zrtmp" + std::to_string(n);
        std::error_code ec;
        if (!fs::exists(p, ec) && !ec) return p;
        if (n > 1000) return p;
    }
}

struct Totals {
    uint64_t input = 0;
    uint64_t output = 0;
    unsigned files = 0;
};

// Recompresses one archive. Returns false on failure (already reported).
bool process_file(const fs::path& input, const Options& options, Totals& totals) {
    const auto start = std::chrono::steady_clock::now();
    zr::zip::FileSource in;
    if (!in.open(input)) {
        print_error(input, "cannot open file");
        return false;
    }
    zr::zip::Archive archive;
    if (std::string err = zr::zip::read_archive(in, archive); !err.empty()) {
        print_error(input, err);
        return false;
    }

    zr::zip::RecompressOptions ropts;
    ropts.deflate.iterations = options.iterations;
    ropts.threads = options.threads;
    ropts.verify = options.verify;
    if (options.verbosity == Verbosity::Verbose) {
        ropts.on_entry = [](const zr::zip::EntryReport& r) {
            std::printf("  %s %12" PRIu64 " -> %12" PRIu64 "  %s\n", action_name(r.action),
                        r.old_compressed_size, r.new_compressed_size, r.entry->name.c_str());
        };
    }

    // In place, a symbolic link stays a link: its target is rewritten.
    fs::path target = options.output ? *options.output : input;
    {
        std::error_code ec;
        if (!options.output && fs::is_symlink(input, ec)) {
            const fs::path resolved = fs::canonical(input, ec);
            if (!ec) target = resolved;
        }
    }
    fs::path temp;
    zr::zip::RecompressResult result;
    if (options.dry_run) {
        zr::zip::CountingSink sink;
        result = zr::zip::recompress_archive(in, archive, sink, ropts);
    } else {
        temp = temp_path_for(target);
        zr::zip::FileSink sink;
        if (!sink.create(temp)) {
            print_error(temp, "cannot create file");
            return false;
        }
        result = zr::zip::recompress_archive(in, archive, sink, ropts);
        if (!sink.close() && result.error.empty()) result.error = "write error";
    }

    std::error_code ec;
    auto discard_temp = [&] {
        if (!temp.empty()) fs::remove(temp, ec);
    };
    if (!result.error.empty()) {
        discard_temp();
        print_error(input, result.error);
        return false;
    }

    if (!options.dry_run && options.verify) {
        zr::zip::FileSource check;
        std::string err = check.open(temp) ? zr::zip::verify_rewritten(in, archive, check)
                                           : std::string("cannot reopen output");
        check.close();
        if (!err.empty()) {
            discard_temp();
            print_error(input, "verification failed, file left unchanged: " + err);
            return false;
        }
    }
    in.close();

    // In place, only a smaller result replaces the original.
    const bool smaller = result.output_size < result.input_size;
    const bool write = !options.dry_run && (options.output || smaller);
    if (!options.dry_run && !write) discard_temp();
    if (write) {
#ifndef _WIN32
        // On Windows this would only carry over the read-only attribute, which
        // would then block the rename.
        const auto status = fs::status(input, ec);
        if (!ec) fs::permissions(temp, status.permissions(), ec);
#endif
        if (options.keep_time) {
            const auto time = fs::last_write_time(input, ec);
            if (!ec) fs::last_write_time(temp, time, ec);
        }
        fs::rename(temp, target, ec);
        if (ec) {
            discard_temp();
            print_error(target, "cannot replace file: " + ec.message());
            return false;
        }
    }

    const uint64_t final_size = write || options.dry_run ? result.output_size : result.input_size;
    totals.input += result.input_size;
    totals.output += final_size;
    ++totals.files;
    if (options.verbosity != Verbosity::Quiet) {
        const double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        const char* note = options.dry_run ? "  (dry run)"
                           : !write        ? "  (not smaller, unchanged)"
                                           : "";
        std::printf("%12" PRIu64 " -> %12" PRIu64 " %7.2f%% %8.2fs  %s%s\n", result.input_size,
                    result.output_size, percent(result.output_size, result.input_size), seconds,
                    utf8(input).c_str(), note);
    }
    return true;
}

int process(const Options& options) {
    if (options.output && options.inputs.size() != 1) {
        std::fputs("zrzip: --output needs exactly one input file\n", stderr);
        return zr::app::kExitUsage;
    }
    Totals totals;
    bool ok = true;
    for (const fs::path& input : options.inputs) ok = process_file(input, options, totals) && ok;
    if (options.verbosity != Verbosity::Quiet && totals.files > 1) {
        std::printf("%12" PRIu64 " -> %12" PRIu64 " %7.2f%%            total of %u files\n",
                    totals.input, totals.output, percent(totals.output, totals.input),
                    totals.files);
    }
    return ok ? zr::app::kExitOk : zr::app::kExitFailed;
}

int tool_main(const std::vector<std::string>& args) {
    return zr::app::run_tool(kTool, args, process);
}

}  // namespace

ZR_DEFINE_MAIN(tool_main)
