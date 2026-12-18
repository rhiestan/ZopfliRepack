// SPDX-License-Identifier: MIT
#include <doctest/doctest.h>

#include "cli/options.hpp"
#include "cli/utf8.hpp"

using zr::cli::parse_options;

TEST_CASE("defaults") {
    const auto r = parse_options({"a.zip"});
    REQUIRE(r.ok());
    CHECK(r.options.iterations == 15);
    CHECK(r.options.threads == 0);
    CHECK(r.options.verify);
    CHECK_FALSE(r.options.dry_run);
    CHECK_FALSE(r.options.keep_time);
    CHECK_FALSE(r.options.output.has_value());
    REQUIRE(r.options.inputs.size() == 1);
    CHECK(r.options.inputs[0] == "a.zip");
}

TEST_CASE("option spellings") {
    for (const auto& args : std::vector<std::vector<std::string>>{
             {"-i", "30", "-j", "4", "f"},
             {"-i30", "-j4", "f"},
             {"--iterations", "30", "--threads", "4", "f"},
             {"--iterations=30", "--threads=4", "f"}}) {
        const auto r = parse_options(args);
        REQUIRE(r.ok());
        CHECK(r.options.iterations == 30);
        CHECK(r.options.threads == 4);
    }
}

TEST_CASE("grouped flags and flags") {
    const auto r = parse_options({"-nkq", "--no-verify", "x", "y"});
    REQUIRE(r.ok());
    CHECK(r.options.dry_run);
    CHECK(r.options.keep_time);
    CHECK(r.options.verbosity == zr::cli::Verbosity::Quiet);
    CHECK_FALSE(r.options.verify);
    CHECK(r.options.inputs.size() == 2);
}

TEST_CASE("double dash ends options") {
    const auto r = parse_options({"--", "-n"});
    REQUIRE(r.ok());
    CHECK_FALSE(r.options.dry_run);
    REQUIRE(r.options.inputs.size() == 1);
    CHECK(r.options.inputs[0] == "-n");
}

TEST_CASE("errors") {
    CHECK_FALSE(parse_options({}).ok());
    CHECK_FALSE(parse_options({"-x", "f"}).ok());
    CHECK_FALSE(parse_options({"--bogus", "f"}).ok());
    CHECK_FALSE(parse_options({"-i", "0", "f"}).ok());
    CHECK_FALSE(parse_options({"-i", "abc", "f"}).ok());
    CHECK_FALSE(parse_options({"-i"}).ok());
    CHECK_FALSE(parse_options({"--dry-run=1", "f"}).ok());
    CHECK_FALSE(parse_options({"-o", "out.zip", "a.zip", "b.zip"}).ok());
    CHECK(parse_options({"-o", "out.zip", "a.zip"}).ok());
    CHECK(parse_options({"--help"}).ok());
    CHECK(parse_options({"-V"}).ok());
}

TEST_CASE("UTF-8 paths survive the round trip") {
    const std::string name = "B\xC3\xA4ume-\xE6\x97\xA5\xE6\x9C\xAC.png";  // "Bäume-日本.png"
    CHECK(zr::cli::path_to_utf8(zr::cli::path_from_utf8(name)) == name);
}

TEST_CASE("printable escapes control characters from file contents") {
    using zr::cli::printable;
    CHECK(printable("dir/file.txt") == "dir/file.txt");
    CHECK(printable("a\x1b[2Jb") == "a\\x1b[2Jb");
    CHECK(printable(std::string("x\0y\n", 4)) == "x\\x00y\\x0a");
    CHECK(printable("\x7f") == "\\x7f");
    CHECK(printable("caf\xc3\xa9") == "caf\xc3\xa9");          // UTF-8 text is kept
    CHECK(printable("\xc2\x9b" "2J") == "\\xc2\\x9b2J");       // C1 control (CSI)
    CHECK(printable("\xc2") == "\xc2");                         // truncated sequence kept
}
