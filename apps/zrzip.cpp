// SPDX-License-Identifier: MIT
// zrzip: recompresses ZIP archives.
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

#include "cli/utf8.hpp"
#include "output_file.hpp"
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
    std::fprintf(stderr, "zrzip: %s: %s\n", utf8(path).c_str(),
                 zr::cli::printable(message).c_str());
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
                        r.old_compressed_size, r.new_compressed_size,
                        zr::cli::printable(r.entry->name).c_str());
        };
    }

    const fs::path target = zr::app::resolve_target(input, options.output ? &*options.output : nullptr);
    fs::path temp;
    zr::zip::RecompressResult result;
    if (options.dry_run) {
        zr::zip::CountingSink sink;
        result = zr::zip::recompress_archive(in, archive, sink, ropts);
    } else {
        temp = zr::app::temp_path_for(target);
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
        if (std::string err = zr::app::commit_output(temp, input, target, options.keep_time);
            !err.empty()) {
            print_error(target, err);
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
