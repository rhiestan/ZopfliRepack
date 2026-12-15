// SPDX-License-Identifier: MIT
// zrzip: recompresses ZIP archives.
#include "cli/utf8.hpp"
#include "tool_main.hpp"

namespace {

constexpr zr::cli::ToolInfo kTool{"zrzip", "ARCHIVE", "recompress ZIP archives to the smallest size"};

int process(const zr::cli::Options& /*options*/) {
    std::fputs("zrzip: ZIP recompression is not implemented yet\n", stderr);
    return zr::app::kExitFailed;
}

int tool_main(const std::vector<std::string>& args) {
    return zr::app::run_tool(kTool, args, process);
}

}  // namespace

ZR_DEFINE_MAIN(tool_main)
