// SPDX-License-Identifier: MIT
#include "cli/utf8.hpp"

#include <cstdio>
#include <cwchar>
#include <exception>

#ifdef _WIN32
#include <windows.h>
#endif

namespace zr::cli {

std::string printable(std::string_view text) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(text.size());
    auto escape = [&](unsigned char c) {
        out += "\\x";
        out += kHex[c >> 4];
        out += kHex[c & 15];
    };
    for (size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c < 0x20 || c == 0x7F) {
            escape(c);
        } else if (c == 0xC2 && i + 1 < text.size() &&
                   static_cast<unsigned char>(text[i + 1]) >= 0x80 &&
                   static_cast<unsigned char>(text[i + 1]) <= 0x9F) {
            escape(c);  // UTF-8 C1 control (U+0080..U+009F)
            escape(static_cast<unsigned char>(text[++i]));
        } else {
            out += static_cast<char>(c);
        }
    }
    return out;
}

std::filesystem::path path_from_utf8(std::string_view utf8) {
    return std::filesystem::path(
        std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string path_to_utf8(const std::filesystem::path& path) {
    const std::u8string s = path.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

namespace {

int guarded_call(MainFunction main_fn, const std::vector<std::string>& args) {
    try {
        return main_fn(args);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "fatal error: %s\n", e.what());
    } catch (...) {
        std::fprintf(stderr, "fatal error: unknown exception\n");
    }
    return 3;
}

}  // namespace

#ifdef _WIN32

int run_main(int argc, wchar_t** argv, MainFunction main_fn) {
    // Our output is UTF-8; make the console display it correctly.
    SetConsoleOutputCP(CP_UTF8);

    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        const int wlen = static_cast<int>(wcslen(argv[i]));
        const int len = WideCharToMultiByte(CP_UTF8, 0, argv[i], wlen, nullptr, 0, nullptr, nullptr);
        std::string arg(static_cast<size_t>(len), '\0');
        WideCharToMultiByte(CP_UTF8, 0, argv[i], wlen, arg.data(), len, nullptr, nullptr);
        args.push_back(std::move(arg));
    }
    return guarded_call(main_fn, args);
}

#else

int run_main(int argc, char** argv, MainFunction main_fn) {
    std::vector<std::string> args(argv + (argc > 0 ? 1 : 0), argv + argc);
    return guarded_call(main_fn, args);
}

#endif

}  // namespace zr::cli
