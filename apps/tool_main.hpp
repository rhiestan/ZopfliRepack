// SPDX-License-Identifier: MIT
// Shared front end of zrzip and zrpng.
#pragma once

#include <cstdio>
#include <string>
#include <vector>

#include "cli/options.hpp"

namespace zr::app {

// Exit codes.
inline constexpr int kExitOk = 0;
inline constexpr int kExitUsage = 1;
inline constexpr int kExitFailed = 2;

using ProcessFunction = int (*)(const cli::Options& options);

inline int run_tool(const cli::ToolInfo& tool, const std::vector<std::string>& args,
                    ProcessFunction process) {
    const cli::ParseResult parsed = cli::parse_options(args);
    if (!parsed.ok()) {
        std::fprintf(stderr, "%.*s: %s\nTry '%.*s --help'.\n", static_cast<int>(tool.name.size()),
                     tool.name.data(), parsed.error.c_str(), static_cast<int>(tool.name.size()),
                     tool.name.data());
        return kExitUsage;
    }
    if (parsed.options.show_help) {
        std::fputs(cli::usage(tool).c_str(), stdout);
        return kExitOk;
    }
    if (parsed.options.show_version) {
        std::fputs(cli::version_text(tool).c_str(), stdout);
        return kExitOk;
    }
    return process(parsed.options);
}

}  // namespace zr::app
