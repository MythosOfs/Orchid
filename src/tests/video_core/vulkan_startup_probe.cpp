// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>
#include <catch2/catch_test_macros.hpp>
#include "common/dynamic_library.h"
#include "video_core/vulkan_common/vulkan_instance.h"
#include "video_core/vulkan_common/vulkan_library.h"

#ifndef _WIN32
namespace {
class ScopedEnv {
public:
    ScopedEnv(const char* name_, const char* value) : name{name_} {
        if (const char* old = std::getenv(name)) {
            previous = old;
        }
        setenv(name, value, 1);
    }
    ~ScopedEnv() {
        if (previous) {
            setenv(name, previous->c_str(), 1);
        } else {
            unsetenv(name);
        }
    }

private:
    const char* name;
    std::optional<std::string> previous;
};
}
#endif

TEST_CASE("Vulkan startup probe: a missing loader fails instead of throwing", "[vulkan_probe]") {
    const Common::DynamicLibrary missing_loader;
    CHECK_FALSE(Vulkan::CanCreateInstance(missing_loader));
}

#ifndef _WIN32
TEST_CASE("Vulkan startup probe: a loader without a driver fails instead of throwing",
          "[vulkan_probe]") {
    const ScopedEnv driver_files{"VK_DRIVER_FILES", "/nonexistent/orchid-probe-icd.json"};
    const ScopedEnv icd_files{"VK_ICD_FILENAMES", "/nonexistent/orchid-probe-icd.json"};
    const auto library = Vulkan::OpenLibrary();
    CHECK_FALSE(Vulkan::CanCreateInstance(*library));
}

TEST_CASE("Vulkan startup probe: a loader with the CPU driver passes", "[vulkan_probe]") {
    constexpr const char* lavapipe = "/usr/share/vulkan/icd.d/lvp_icd.x86_64.json";
    if (!std::filesystem::exists(lavapipe)) {
        SKIP("lavapipe is not installed");
    }
    const ScopedEnv driver_files{"VK_DRIVER_FILES", lavapipe};
    const ScopedEnv icd_files{"VK_ICD_FILENAMES", lavapipe};
    const auto library = Vulkan::OpenLibrary();
    CHECK(Vulkan::CanCreateInstance(*library));
}
#endif
