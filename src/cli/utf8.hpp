// SPDX-License-Identifier: MIT
// UTF-8 command lines and paths on every platform.
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace zr::cli {

// Path from a UTF-8 string, and back.
std::filesystem::path path_from_utf8(std::string_view utf8);
std::string path_to_utf8(const std::filesystem::path& path);

// `text` from a file (a ZIP member name, say) made safe to print: control
// characters, which a terminal could act on, become \xNN escapes.
std::string printable(std::string_view text);

// Program arguments (without argv[0]) as UTF-8 strings.
using MainFunction = int (*)(const std::vector<std::string>& args);

#ifdef _WIN32
// Converts the wide-character command line to UTF-8 and calls `main_fn`.
int run_main(int argc, wchar_t** argv, MainFunction main_fn);
#define ZR_DEFINE_MAIN(fn) \
    int wmain(int argc, wchar_t** argv) { return ::zr::cli::run_main(argc, argv, fn); }
#else
int run_main(int argc, char** argv, MainFunction main_fn);
#define ZR_DEFINE_MAIN(fn) \
    int main(int argc, char** argv) { return ::zr::cli::run_main(argc, argv, fn); }
#endif

}  // namespace zr::cli
