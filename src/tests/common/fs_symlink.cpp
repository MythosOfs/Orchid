// SPDX-FileCopyrightText: Copyright 2026 Orchid Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <filesystem>
#include <random>
#include <system_error>

#include <catch2/catch_test_macros.hpp>
#include <fmt/format.h>

#include "common/fs/symlink.h"

#ifdef _WIN32
#include <cstdlib>
#include <string>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

struct ProbeDir {
    fs::path owned;
    fs::path root;

    ProbeDir() {
        std::random_device random;
        do {
            owned = fs::temp_directory_path() / fmt::format("orchid-fs-symlink-{:08x}", random());
        } while (!fs::create_directory(owned));
        root = owned / fs::path(u8"symlink 漢字 Ä");
        fs::create_directories(root / "ordinary dir");
    }

    ~ProbeDir() {
        std::error_code ec;
        fs::permissions(root / "locked", fs::perms::owner_all, ec);
        fs::remove_all(owned, ec);
    }
};

bool IsLinkWithoutError(const fs::path& path) {
    std::error_code ec = std::make_error_code(std::errc::io_error);
    const bool link = Common::FS::IsSymlink(path, ec);
    REQUIRE_FALSE(ec);
    return link;
}

}

TEST_CASE("IsSymlink separates links, plain entries and status errors", "[common][fs]") {
    ProbeDir probe;
    const fs::path& root = probe.root;

    CHECK_FALSE(IsLinkWithoutError(root / "ordinary dir"));
    CHECK_FALSE(IsLinkWithoutError(root / "missing"));
    CHECK_FALSE(IsLinkWithoutError(root / "missing" / "child"));

#ifdef _WIN32
    const fs::path junction = root / "junction";
    const std::wstring command =
        L"mklink /J \"" + junction.wstring() + L"\" \"" + (root / "ordinary dir").wstring() + L"\" >NUL";
    REQUIRE(_wsystem(command.c_str()) == 0);
    CHECK(IsLinkWithoutError(junction));
    CHECK(IsLinkWithoutError(fs::path(junction.wstring() + L"\\")));
    CHECK(IsLinkWithoutError(fs::path(junction.wstring() + L"/")));

    std::error_code ec;
    CHECK_FALSE(Common::FS::IsSymlink(root / "bad<name", ec));
    CHECK(ec);
#else
    fs::create_directory_symlink(root / "ordinary dir", root / "symbol link");
    fs::create_symlink(root / "missing", root / "dangling");
    CHECK(IsLinkWithoutError(root / "symbol link"));
    CHECK(IsLinkWithoutError(root / "dangling"));

    if (geteuid() != 0) {
        fs::create_directories(root / "locked" / "child");
        fs::permissions(root / "locked", fs::perms::none);
        std::error_code ec;
        CHECK_FALSE(Common::FS::IsSymlink(root / "locked" / "child", ec));
        CHECK(ec);
    }
#endif
}
