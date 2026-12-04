// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <catch2/catch_test_macros.hpp>
#include "common/fs/path_util.h"
#include "core/core.h"
#include "core/reporter.h"

namespace {
struct TemporarySdmc {
    std::filesystem::path directory;
    std::filesystem::path previous;

    TemporarySdmc() {
        std::random_device random;
        do {
            directory = std::filesystem::temp_directory_path() /
                        ("orchid-fs-access-log-test-" + std::to_string(random()));
        } while (!std::filesystem::create_directory(directory));
        previous = Common::FS::GetEdenPath(Common::FS::EdenPath::SDMCDir);
        Common::FS::SetEdenPath(Common::FS::EdenPath::SDMCDir, directory);
    }
    ~TemporarySdmc() {
        Common::FS::SetEdenPath(Common::FS::EdenPath::SDMCDir, previous);
        std::filesystem::remove_all(directory);
    }

    std::string Read() const {
        std::ifstream file{directory / "FsAccessLog.txt"};
        std::stringstream contents;
        contents << file.rdbuf();
        return contents.str();
    }
};
}

TEST_CASE("Reporter: a new session replaces the previous FS access log", "[reporter]") {
    TemporarySdmc sdmc;
    std::ofstream{sdmc.directory / "FsAccessLog.txt"} << "previous session\n";

    Core::System system;
    CHECK(sdmc.Read() == "previous session\n");

    system.GetReporter().SaveFSAccessLog("first\n");
    system.GetReporter().SaveFSAccessLog("second\n");

    CHECK(sdmc.Read() == "first\nsecond\n");
}
