// SPDX-FileCopyrightText: Copyright 2026 Orchid Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <memory>
#include <span>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "common/scope_exit.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/device_memory.h"
#include "core/hle/kernel/k_page_table.h"
#include "core/hle/kernel/k_process.h"
#include "core/memory.h"
#include "tests/core/system_test_context.h"
#include "video_core/control/channel_state.h"
#include "video_core/dma_pusher.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/gpu.h"
#include "video_core/gpu_split.h"
#include "video_core/host1x/gpu_device_memory_manager.h"
#include "video_core/macro.h"
#include "video_core/memory_manager.h"
#include "video_core/nx2.h"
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

namespace Tegra {
struct DmaPusherTestAccess {
    static void RunAll(DmaPusher& pusher) {
        while (pusher.Step()) {
        }
    }
};
}

namespace {
constexpr std::array<u32, 42> DrawIndexedInstancedMacro{
    0x00000003, 0x1D180000, 0x31C20300, 0x00940003, 0x18C0017D, 0xF1C10300, 0x3C745437,
    0x1D000111, 0xB1C08300, 0x6A201903, 0x18C00638, 0xF00C0300, 0x20200003, 0x00C00000,
    0x301C0300, 0x00000003, 0x18C02001, 0x702C7700, 0x2C3417E3, 0x03C00161, 0xB04C0300,
    0x01140003, 0x18C00161, 0x718C0300, 0x00000007, 0x22109A10, 0x34424300, 0x00000003,
    0x18C007FF, 0x702C7700, 0x9D141437, 0x18C00111, 0xB18C0300, 0x0D14638F, 0x18C00143,
    0xB18C0300, 0x60A00003, 0x18C00190, 0x318C0301, 0x00A00003, 0x18C00000, 0x318C0300,
};

struct CommandListRasterizer final : Null::RasterizerNull {
    using RasterizerNull::RasterizerNull;
    GpuWrittenList ReadGpuWrittenCommandList(DAddr, std::span<u8>) override {
        ++gpu_written_reads;
        return GpuWrittenList::Synced;
    }
    void DrawIndirect() override {
        ++indirect_draws;
    }
    int gpu_written_reads{};
    int indirect_draws{};
};

struct FrontMacroResult {
    int gpu_written_reads;
    int indirect_draws;
};

FrontMacroResult RunDrawMacroSplitAcrossEntries(Tegra::SubmissionMode mode) {
    constexpr u64 phys = 0x80000, guest = 0x200000, device_base = 0x40000, span = 0x10000;
    constexpr GPUVAddr commands = 0x100000;
    constexpr u32 draw_call = 0xe00;
    constexpr u32 triangles = 4;
    ScopedSystemTestContext context;
    Core::System system;
    system.Initialize();
    Kernel::KProcess process(system.Kernel());
    SCOPE_EXIT {
        system.Kernel().UnregisterKernelObject(&process);
    };
    auto& cpu = process.GetMemory();
    auto& table = process.GetPageTable().GetImpl();
    table.Resize(32, 12);
    cpu.SetCurrentPageTable(process);
    system.DeviceMemory().buffer.ClearBackingRegion(phys, span, 0);
    cpu.MapMemoryRegion(table, Common::ProcessAddress{guest}, span,
                        Common::PhysicalAddress{Core::DramMemoryMap::Base + phys},
                        Common::MemoryPermission::ReadWrite, false);
    Tegra::MaxwellDeviceMemoryManager device(system.DeviceMemory());
    device.Map(device_base, guest, span, device.RegisterProcess(&cpu), true);
    Tegra::GPU gpu(system, false, false);
    CommandListRasterizer rasterizer(gpu);
    Tegra::MemoryManager memory(system, device, 32, 1ULL << 31, 16);
    memory.BindRasterizer(&rasterizer);
    memory.Map(commands, device_base, span, Tegra::PTEKind::PITCH);

    const auto accuracy = Settings::values.current_gpu_accuracy;
    const auto backend = Settings::values.renderer_backend.GetValue();
    const bool ampere = Tegra::g_nx2_ampere.load();
    auto& split = VideoCommon::GpuSplit::Get();
    SCOPE_EXIT {
        split.Drain();
        split.Stop();
        Tegra::Nx2ClearGpuWrittenPages();
        Settings::values.current_gpu_accuracy = accuracy;
        Settings::values.renderer_backend.SetValue(backend);
        Tegra::g_nx2_ampere = ampere;
    };
    Settings::values.current_gpu_accuracy = Settings::GpuAccuracy::Low;
    Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Vulkan);
    Tegra::g_nx2_ampere = true;

    Tegra::Control::ChannelState channel{1};
    channel.memory_manager = &memory;
    channel.Init(system, 0);
    channel.BindRasterizer(&rasterizer);
    auto macros = std::make_shared<Tegra::NativeMacroContext>();
    macros->engine.native_turing = true;
    std::copy(DrawIndexedInstancedMacro.begin(), DrawIndexedInstancedMacro.end(),
              macros->engine.native_code.begin());
    channel.payload->maxwell_3d.SetNativeMacroContext(macros);

    split.MaybeStart(system);
    if (!split.Active() || !split.FrontMacros()) {
        SKIP("the GPU split does not run macros on its front here");
    }

    const Tegra::CommandHeader call = Tegra::BuildCommandHeader(
        static_cast<Tegra::BufferMethods>(draw_call), 6, mode);
    const std::array<u32, 2> first_entry{call.argument, triangles};
    const std::array<u32, 5> record{3, 1, 0, 0, 0};
    constexpr GPUVAddr record_address = commands + 0x1000;
    memory.WriteBlockUnsafe(commands, first_entry.data(), sizeof(first_entry));
    memory.WriteBlockUnsafe(record_address, record.data(), sizeof(record));
    Tegra::Nx2ClearGpuWrittenPages();
    Tegra::Nx2MarkGpuWritten(device_base + 0x1000, sizeof(record));

    Tegra::CommandList list(2);
    list.command_lists[0].addr.Assign(commands);
    list.command_lists[0].size.Assign(first_entry.size());
    list.command_lists[1].addr.Assign(record_address);
    list.command_lists[1].size.Assign(record.size());
    auto& pusher = channel.payload->dma_pusher;
    pusher.Push(std::move(list));
    Tegra::DmaPusherTestAccess::RunAll(pusher);
    split.Drain();
    return {rasterizer.gpu_written_reads, rasterizer.indirect_draws};
}
}

TEST_CASE("A draw macro's record entry after an increase-once call is drawn indirectly",
          "[video_core][macro_calls]") {
    const auto result = RunDrawMacroSplitAcrossEntries(Tegra::SubmissionMode::IncreaseOnce);
    CHECK(result.indirect_draws == 1);
    CHECK(result.gpu_written_reads == 0);
}

TEST_CASE("A run split after a draw macro's call reads the GPU-written words unless they go to its argument",
          "[video_core][macro_calls]") {
    const auto mode =
        GENERATE(Tegra::SubmissionMode::Increasing, Tegra::SubmissionMode::NonIncreasing);
    CAPTURE(mode);
    const auto result = RunDrawMacroSplitAcrossEntries(mode);
    CHECK(result.indirect_draws == 0);
    CHECK(result.gpu_written_reads == 1);
}
