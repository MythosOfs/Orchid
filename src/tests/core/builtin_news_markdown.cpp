// SPDX-FileCopyrightText: Copyright 2026 Orchid Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <fstream>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "core/hle/service/bcat/news/builtin_news.h"
#include "tests/expect.h"

namespace {

constexpr std::string_view MarkdownEdgeCases =
    "\r\n#### Edge cases\r\n\n\n\n\n- first\n  * nested star\n - nested dash\n-no space\n"
    "a **bold** b *it* c ***both*** d **unclosed\n*x\n\ny* `code` [link](http://x) "
    "[a]() [b] (c) [**d**](e)\fx - y\n\n\n# Packages\n- dropped\n";

}

TEST_CASE("SanitizeMarkdown matches the reference output for release notes", "[expect][news]") {
    using Service::News::SanitizeMarkdown;
    REQUIRE(SanitizeMarkdown("# Title\n- item") == "Title\n• item");
    REQUIRE(SanitizeMarkdown("\f- form feed") == "\f• form feed");
    REQUIRE(SanitizeMarkdown("#5 is not a heading") == "#5 is not a heading");
    REQUIRE(SanitizeMarkdown("x\n##") == "x\n##");
    REQUIRE(SanitizeMarkdown("[a](b)") == "a");
    REQUIRE(SanitizeMarkdown("[end]") == "[end]");
    REQUIRE(SanitizeMarkdown("*ab* and **cd**") == "ab and cd");
    REQUIRE(SanitizeMarkdown("one\n\ntwo\nthree") == "one\n\ntwo\nthree");
    REQUIRE(SanitizeMarkdown("a\n\n\n\nb") == "a\n\nb");

    std::ifstream file{std::string{ORCHID_EXPECT_DIR} + "/release_notes_v0.11.1.md",
                       std::ios::binary};
    REQUIRE(file);
    std::string markdown{std::istreambuf_iterator<char>{file}, {}};
    markdown += MarkdownEdgeCases;
    Tests::CheckExpect("release_notes_v0.11.1.txt", SanitizeMarkdown(markdown));
}
