// SPDX-FileCopyrightText: Copyright 2026 Orchid Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <memory>

#include <catch2/catch_test_macros.hpp>

#include "core/core.h"
#include "tests/core/system_test_context.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/gpu.h"
#include "video_core/host1x/gpu_device_memory_manager.h"
#include "video_core/memory_manager.h"
#include "video_core/renderer_null/null_rasterizer.h"

namespace {
using Tegra::Engines::Maxwell3D;

constexpr u32 AddImmediate(u32 result, u32 src_a, u32 immediate, bool exit = false) {
    return 1U | (result << 4) | (u32{exit} << 7) | (src_a << 11) | (immediate << 14);
}

constexpr std::array<u32, 3> StoreFirstParameter(u32 method) {
    return {AddImmediate(2, 0, method), AddImmediate(4, 1, 0, true), AddImmediate(1, 0, 0)};
}
}

TEST_CASE("An incrementing method run calls each macro it writes", "[video_core][macro_calls]") {
    ScopedSystemTestContext context;
    Core::System system;
    system.Initialize();
    Tegra::MaxwellDeviceMemoryManager device(system.DeviceMemory());
    Tegra::GPU gpu(system, false, false);
    Null::RasterizerNull rasterizer(gpu);
    Tegra::MemoryManager memory(system, device, 32, 1ULL << 31, 16);
    memory.BindRasterizer(&rasterizer);
    Maxwell3D maxwell(memory);
    maxwell.BindRasterizer(&rasterizer);

    constexpr u32 first_target = MAXWELL3D_REG_INDEX(shadow_scratch);
    constexpr u32 second_target = first_target + 1;
    const auto write = [&](u32 method, u32 argument) {
        maxwell.CallMethod(system, method, argument, true);
    };
    const auto upload = [&](u32 slot, u32 position, const std::array<u32, 3>& code) {
        write(MAXWELL3D_REG_INDEX(load_mme.instruction_ptr), position);
        for (const u32 word : code) {
            write(MAXWELL3D_REG_INDEX(load_mme.instruction), word);
        }
        write(MAXWELL3D_REG_INDEX(load_mme.start_address_ptr), slot);
        write(MAXWELL3D_REG_INDEX(load_mme.start_address), position);
    };
    upload(8, 0, StoreFirstParameter(first_target));
    upload(9, 3, StoreFirstParameter(second_target));

    constexpr std::array<u32, 4> arguments{11, 12, 21, 22};
    for (u32 i = 0; i < arguments.size(); ++i) {
        maxwell.CallMethod(system, 0xe10 + i, arguments[i], i + 1 == arguments.size());
    }
    CHECK(maxwell.regs.reg_array[first_target] == 11);
    CHECK(maxwell.regs.reg_array[second_target] == 21);
}
