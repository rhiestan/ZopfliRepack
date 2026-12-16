// SPDX-License-Identifier: MIT
// zrpng: recompresses PNG images.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "cli/utf8.hpp"
#include "output_file.hpp"
#include "png/optimize.hpp"
#include "tool_main.hpp"

namespace {

namespace fs = std::filesystem;
using zr::cli::Options;
using zr::cli::Verbosity;

constexpr zr::cli::ToolInfo kTool{"zrpng", "FILE", "recompress PNG images to the smallest size"};

std::string utf8(const fs::path& p) { return zr::cli::path_to_utf8(p); }

double percent(uint64_t part, uint64_t whole) {
    return whole == 0 ? 100.0 : 100.0 * static_cast<double>(part) / static_cast<double>(whole);
}

bool read_file(const fs::path& path, std::vector<uint8_t>& data) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    data.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return !f.bad();
}

bool write_file(const fs::path& path, const std::vector<uint8_t>& data) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    f.close();
    return !f.fail();
}

// The outcome of one file, printed in input order.
struct FileReport {
    bool ok = false;
    std::string message;  // stdout line(s), or the error for stderr
    uint64_t input_size = 0;
    uint64_t final_size = 0;
};

FileReport process_file(const fs::path& input, const Options& options, unsigned threads) {
    FileReport rep;
    const auto start = std::chrono::steady_clock::now();
    auto fail = [&](const fs::path& p, const std::string& msg) {
        rep.ok = false;
        rep.message = "zrpng: " + utf8(p) + ": " + msg + "\n";
        return rep;
    };

    std::vector<uint8_t> original;
    if (!read_file(input, original)) return fail(input, "cannot read file");

    zr::png::OptimizeOptions popts;
    popts.deflate.iterations = options.iterations;
    popts.threads = threads;
    popts.verify = options.verify;
    zr::png::OptimizeResult result = zr::png::optimize_png(original, popts);
    if (!result.error.empty()) return fail(input, result.error);

    const bool smaller = result.png.size() < original.size();
    const bool write = !options.dry_run && (options.output || smaller);
    if (write) {
        const fs::path target =
            zr::app::resolve_target(input, options.output ? &*options.output : nullptr);
        const fs::path temp = zr::app::temp_path_for(target);
        if (!write_file(temp, result.png)) {
            std::error_code ec;
            fs::remove(temp, ec);
            return fail(temp, "cannot write file");
        }
        if (std::string err = zr::app::commit_output(temp, input, target, options.keep_time);
            !err.empty()) {
            return fail(target, err);
        }
    }

    rep.ok = true;
    rep.input_size = original.size();
    rep.final_size = write || options.dry_run ? result.png.size() : original.size();
    if (options.verbosity != Verbosity::Quiet) {
        const double seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        const char* note = options.dry_run ? "  (dry run)"
                           : !write        ? "  (not smaller, unchanged)"
                                           : "";
        char line[128];
        std::snprintf(line, sizeof line, "%12" PRIu64 " -> %12" PRIu64 " %7.2f%% %8.2fs  ",
                      static_cast<uint64_t>(original.size()),
                      static_cast<uint64_t>(result.png.size()),
                      percent(result.png.size(), original.size()), seconds);
        rep.message = line + utf8(input) + note + "\n";
        if (options.verbosity == Verbosity::Verbose) {
            rep.message += "             " + result.description + "\n";
        }
    }
    return rep;
}

int process(const Options& options) {
    if (options.output && options.inputs.size() != 1) {
        std::fputs("zrpng: --output needs exactly one input file\n", stderr);
        return zr::app::kExitUsage;
    }
    unsigned threads = options.threads;
    if (threads == 0) threads = std::max(1u, std::thread::hardware_concurrency());
    // Files in parallel; the threads are shared among the files in flight.
    const size_t n = options.inputs.size();
    const unsigned workers = static_cast<unsigned>(std::min<size_t>(threads, n));
    const unsigned per_file = std::max(1u, threads / std::max(1u, workers));

    std::vector<FileReport> reports(n);
    std::vector<bool> done(n, false);
    std::atomic<size_t> next{0};
    std::mutex mutex;
    size_t printed = 0;
    auto print_ready = [&] {  // with mutex held
        while (printed < n && done[printed]) {
            const FileReport& r = reports[printed];
            if (!r.message.empty()) std::fputs(r.message.c_str(), r.ok ? stdout : stderr);
            std::fflush(r.ok ? stdout : stderr);
            ++printed;
        }
    };
    auto worker = [&] {
        for (size_t i; (i = next.fetch_add(1)) < n;) {
            FileReport r = process_file(options.inputs[i], options, per_file);
            std::lock_guard lock(mutex);
            reports[i] = std::move(r);
            done[i] = true;
            print_ready();
        }
    };
    std::vector<std::thread> pool;
    for (unsigned t = 1; t < workers; ++t) pool.emplace_back(worker);
    worker();
    for (std::thread& t : pool) t.join();

    bool ok = true;
    uint64_t total_in = 0, total_out = 0;
    unsigned files = 0;
    for (const FileReport& r : reports) {
        ok = ok && r.ok;
        if (r.ok) {
            total_in += r.input_size;
            total_out += r.final_size;
            ++files;
        }
    }
    if (options.verbosity != Verbosity::Quiet && files > 1) {
        std::printf("%12" PRIu64 " -> %12" PRIu64 " %7.2f%%            total of %u files\n",
                    total_in, total_out, percent(total_out, total_in), files);
    }
    return ok ? zr::app::kExitOk : zr::app::kExitFailed;
}

int tool_main(const std::vector<std::string>& args) {
    return zr::app::run_tool(kTool, args, process);
}

}  // namespace

ZR_DEFINE_MAIN(tool_main)
