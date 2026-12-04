// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <memory>
#include <string>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "common/settings.h"

namespace {
struct StoredBackend {
    std::string stored;
    Settings::RendererBackend loaded;
};
}

TEST_CASE("Settings: stored renderer backends load as Vulkan or Null", "[settings]") {
    const auto [stored, loaded] = GENERATE(StoredBackend{"0", Settings::RendererBackend::Vulkan},
                                           StoredBackend{"1", Settings::RendererBackend::Vulkan},
                                           StoredBackend{"2", Settings::RendererBackend::Null},
                                           StoredBackend{"3", Settings::RendererBackend::Vulkan},
                                           StoredBackend{"4", Settings::RendererBackend::Vulkan},
                                           StoredBackend{"-1", Settings::RendererBackend::Vulkan},
                                           StoredBackend{"99", Settings::RendererBackend::Vulkan},
                                           StoredBackend{"abc", Settings::RendererBackend::Vulkan},
                                           StoredBackend{"4294967298", Settings::RendererBackend::Vulkan},
                                           StoredBackend{"2junk", Settings::RendererBackend::Vulkan},
                                           StoredBackend{"1junk", Settings::RendererBackend::Vulkan},
                                           StoredBackend{"", Settings::RendererBackend::Vulkan});
    CAPTURE(stored);
    const auto per_game = GENERATE(false, true);
    CAPTURE(per_game);

    auto values = std::make_unique<Settings::Values>();
    auto& backend = values->renderer_backend;
    backend.SetValue(Settings::RendererBackend::Null);
    backend.SetGlobal(!per_game);
    backend.SetValue(loaded == Settings::RendererBackend::Null ? Settings::RendererBackend::Vulkan
                                                               : Settings::RendererBackend::Null);
    backend.LoadString(stored);

    CHECK(backend.GetValue() == loaded);
    CHECK(backend.ToString() == std::to_string(static_cast<u32>(loaded)));
    if (per_game) {
        CHECK(backend.GetValue(true) == Settings::RendererBackend::Null);
    }
}

TEST_CASE("Settings: other enum settings keep clamping stored values", "[settings]") {
    auto values = std::make_unique<Settings::Values>();
    auto& vsync = values->vsync_mode;
    vsync.LoadString("99");
    CHECK(vsync.GetValue() == Settings::VSyncMode::FifoRelaxed);
    vsync.LoadString("0");
    CHECK(vsync.GetValue() == Settings::VSyncMode::Immediate);
}
