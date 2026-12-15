// SPDX-License-Identifier: MIT
// Command-line options shared by zrzip and zrpng.
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zr::cli {

struct ToolInfo {
    std::string_view name;         // e.g. "zrzip"
    std::string_view file_kind;    // e.g. "ARCHIVE"
    std::string_view description;  // one line
};

enum class Verbosity { Quiet, Normal, Verbose };

struct Options {
    unsigned iterations = 15;
    unsigned threads = 0;  // 0 = all hardware threads
    std::optional<std::filesystem::path> output;
    bool dry_run = false;
    bool verify = true;
    bool keep_time = false;
    Verbosity verbosity = Verbosity::Normal;
    bool show_help = false;
    bool show_version = false;
    std::vector<std::filesystem::path> inputs;
};

struct ParseResult {
    Options options;
    std::string error;  // empty on success

    [[nodiscard]] bool ok() const { return error.empty(); }
};

// Parses UTF-8 arguments (without the program name).
ParseResult parse_options(const std::vector<std::string>& args);

std::string usage(const ToolInfo& tool);
std::string version_text(const ToolInfo& tool);

}  // namespace zr::cli
