// SPDX-License-Identifier: MIT
#include "cli/options.hpp"

#include <charconv>
#include <limits>

#include "cli/utf8.hpp"
#include "zr/version.hpp"

namespace zr::cli {

namespace {

enum class Opt { Iterations, Threads, Output, DryRun, NoVerify, KeepTime, Quiet, Verbose, Help, Version };

struct OptionSpec {
    Opt id;
    char short_name;  // '\0' if none
    std::string_view long_name;
    bool takes_value;
};

constexpr OptionSpec kOptions[] = {
    {Opt::Iterations, 'i', "iterations", true},
    {Opt::Threads, 'j', "threads", true},
    {Opt::Output, 'o', "output", true},
    {Opt::DryRun, 'n', "dry-run", false},
    {Opt::NoVerify, '\0', "no-verify", false},
    {Opt::KeepTime, 'k', "keep-time", false},
    {Opt::Quiet, 'q', "quiet", false},
    {Opt::Verbose, 'v', "verbose", false},
    {Opt::Help, 'h', "help", false},
    {Opt::Version, 'V', "version", false},
};

const OptionSpec* find_short(char c) {
    for (const auto& spec : kOptions) {
        if (spec.short_name == c) return &spec;
    }
    return nullptr;
}

const OptionSpec* find_long(std::string_view name) {
    for (const auto& spec : kOptions) {
        if (spec.long_name == name) return &spec;
    }
    return nullptr;
}

bool parse_unsigned(std::string_view text, unsigned min, unsigned max, unsigned& out) {
    unsigned value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc() || end != text.data() + text.size() || value < min || value > max) {
        return false;
    }
    out = value;
    return true;
}

// Applies one option; returns an error message or an empty string.
std::string apply(const OptionSpec& spec, std::string_view value, Options& o) {
    switch (spec.id) {
        case Opt::Iterations:
            if (!parse_unsigned(value, 1, 1000000, o.iterations)) {
                return "invalid iteration count '" + std::string(value) + "'";
            }
            break;
        case Opt::Threads:
            if (!parse_unsigned(value, 0, 4096, o.threads)) {
                return "invalid thread count '" + std::string(value) + "'";
            }
            break;
        case Opt::Output: o.output = path_from_utf8(value); break;
        case Opt::DryRun: o.dry_run = true; break;
        case Opt::NoVerify: o.verify = false; break;
        case Opt::KeepTime: o.keep_time = true; break;
        case Opt::Quiet: o.verbosity = Verbosity::Quiet; break;
        case Opt::Verbose: o.verbosity = Verbosity::Verbose; break;
        case Opt::Help: o.show_help = true; break;
        case Opt::Version: o.show_version = true; break;
    }
    return {};
}

}  // namespace

ParseResult parse_options(const std::vector<std::string>& args) {
    ParseResult r;
    Options& o = r.options;
    bool only_files = false;

    for (size_t i = 0; i < args.size() && r.ok(); ++i) {
        const std::string_view arg = args[i];

        if (only_files || arg.size() < 2 || arg[0] != '-') {
            o.inputs.push_back(path_from_utf8(arg));
            continue;
        }
        if (arg == "--") {
            only_files = true;
            continue;
        }

        if (arg.starts_with("--")) {
            std::string_view name = arg.substr(2);
            std::optional<std::string_view> inline_value;
            if (const size_t eq = name.find('='); eq != std::string_view::npos) {
                inline_value = name.substr(eq + 1);
                name = name.substr(0, eq);
            }
            const OptionSpec* spec = find_long(name);
            if (!spec) {
                r.error = "unknown option '--" + std::string(name) + "'";
            } else if (spec->takes_value) {
                if (inline_value) {
                    r.error = apply(*spec, *inline_value, o);
                } else if (i + 1 < args.size()) {
                    r.error = apply(*spec, args[++i], o);
                } else {
                    r.error = "option '--" + std::string(name) + "' requires a value";
                }
            } else if (inline_value) {
                r.error = "option '--" + std::string(name) + "' does not take a value";
            } else {
                r.error = apply(*spec, {}, o);
            }
            continue;
        }

        // One or more short options: "-qk", "-i20", "-i 20".
        for (size_t k = 1; k < arg.size() && r.ok(); ++k) {
            const OptionSpec* spec = find_short(arg[k]);
            if (!spec) {
                r.error = "unknown option '-" + std::string(1, arg[k]) + "'";
            } else if (spec->takes_value) {
                if (k + 1 < arg.size()) {
                    r.error = apply(*spec, arg.substr(k + 1), o);
                } else if (i + 1 < args.size()) {
                    r.error = apply(*spec, args[++i], o);
                } else {
                    r.error = "option '-" + std::string(1, arg[k]) + "' requires a value";
                }
                break;
            } else {
                r.error = apply(*spec, {}, o);
            }
        }
    }

    if (r.ok() && !o.show_help && !o.show_version) {
        if (o.inputs.empty()) {
            r.error = "no input files";
        } else if (o.output && o.inputs.size() != 1) {
            r.error = "--output requires exactly one input file";
        }
    }
    return r;
}

std::string usage(const ToolInfo& tool) {
    const std::string name(tool.name);
    const std::string kind(tool.file_kind);
    std::string text;
    text += name + " - " + std::string(tool.description) + "\n\n";
    text += "Usage: " + name + " [options] " + kind + "...\n\n";
    text += "Recompresses each " + kind + " in place. A file is only replaced if the result\n";
    text += "is smaller and has been verified by decompressing it.\n\n";
    text += "Options:\n";
    text += "  -i, --iterations N  optimisation iterations (default 15); more is smaller and slower\n";
    text += "  -j, --threads N     worker threads (default 0 = all hardware threads)\n";
    text += "  -o, --output PATH   write the result to PATH instead of replacing the input\n";
    text += "  -n, --dry-run       compress and report, but do not write anything\n";
    text += "      --no-verify     skip the decompression check before writing\n";
    text += "  -k, --keep-time     keep the modification time of replaced files\n";
    text += "  -q, --quiet         print errors only\n";
    text += "  -v, --verbose       print details\n";
    text += "  -h, --help          show this help\n";
    text += "  -V, --version       show version information\n";
    return text;
}

std::string version_text(const ToolInfo& tool) {
    return std::string(tool.name) + " (ZopfliRepack) " + kVersion + "\n" + kHomepage +
           "\nMIT License. Copyright (c) 2026 Roman Hiestand.\n";
}

}  // namespace zr::cli
