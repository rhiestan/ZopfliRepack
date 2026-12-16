// SPDX-License-Identifier: MIT
// Writing results safely: a temporary file next to the target, renamed over it
// once complete and verified.
#pragma once

#include <filesystem>
#include <string>
#include <system_error>

namespace zr::app {

// The path a tool writes to in place of `path` when run on `input`: in place,
// a symbolic link stays a link and its target is rewritten.
inline std::filesystem::path resolve_target(const std::filesystem::path& input,
                                            const std::filesystem::path* output) {
    if (output) return *output;
    std::error_code ec;
    if (std::filesystem::is_symlink(input, ec)) {
        std::filesystem::path resolved = std::filesystem::canonical(input, ec);
        if (!ec) return resolved;
    }
    return input;
}

// A temporary file next to `target`, which is not in use yet.
inline std::filesystem::path temp_path_for(const std::filesystem::path& target) {
    for (unsigned n = 0;; ++n) {
        std::filesystem::path p = target;
        p += n == 0 ? std::string(".zrtmp") : ".zrtmp" + std::to_string(n);
        std::error_code ec;
        if ((!std::filesystem::exists(p, ec) && !ec) || n > 1000) return p;
    }
}

// Moves the finished `temp` over `target`, taking permissions (POSIX) and, if
// `keep_time`, the modification time from `input`. Returns an empty string on
// success; on failure `temp` is removed.
inline std::string commit_output(const std::filesystem::path& temp,
                                 const std::filesystem::path& input,
                                 const std::filesystem::path& target, bool keep_time) {
    namespace fs = std::filesystem;
    std::error_code ec;
#ifndef _WIN32
    // On Windows this would only carry over the read-only attribute, which would
    // then block the rename.
    const auto status = fs::status(input, ec);
    if (!ec) fs::permissions(temp, status.permissions(), ec);
#endif
    if (keep_time) {
        const auto time = fs::last_write_time(input, ec);
        if (!ec) fs::last_write_time(temp, time, ec);
    }
    fs::rename(temp, target, ec);
    if (ec) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        return "cannot replace file: " + ec.message();
    }
    return {};
}

}  // namespace zr::app
