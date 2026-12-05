// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <memory>
#include <thread>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include "common/alignment.h"
#include "common/page_table.h"
#include "common/scope_exit.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/device_memory.h"
#include "core/frontend/emu_window.h"
#include "core/frontend/graphics_context.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/kernel.h"
#include "core/memory.h"
#include "tests/core/system_test_context.h"
#include "video_core/gpu.h"
#include "video_core/host1x/host1x.h"
#include "video_core/renderer_base.h"
#include "video_core/renderer_null/null_rasterizer.h"

namespace {

using Core::Memory::YUZU_PAGESIZE;

constexpr u64 GuestBase = 0x40000000;

class HeadlessWindow final : public Core::Frontend::EmuWindow {
public:
    std::unique_ptr<Core::Frontend::GraphicsContext> CreateSharedContext() const override {
        return nullptr;
    }
    bool IsShown() const override {
        return true;
    }
};

class DownloadCountingRasterizer final : public Null::RasterizerNull {
public:
    using RasterizerNull::RasterizerNull;

    VideoCore::RasterizerDownloadArea GetFlushArea(DAddr addr, u64 size) override {
        return {Common::AlignDown(addr, YUZU_PAGESIZE), Common::AlignUp(addr + size, YUZU_PAGESIZE),
                false, 0};
    }
    void FlushRegion(DAddr, u64, VideoCommon::CacheType) override {
        downloads.fetch_add(1, std::memory_order_relaxed);
    }

    std::atomic<int> downloads{0};
};

class DownloadCountingRenderer final : public VideoCore::RendererBase {
public:
    DownloadCountingRenderer(Core::Frontend::EmuWindow& window, Tegra::GPU& gpu)
        : RendererBase(window, std::make_unique<Core::Frontend::GraphicsContext>()),
          rasterizer{gpu} {}
    void Composite(std::span<const Tegra::FramebufferConfig>) override {}
    std::vector<u8> GetAppletCaptureBuffer() override {
        return {};
    }
    VideoCore::RasterizerInterface* ReadRasterizer() override {
        return &rasterizer;
    }
    std::string GetDeviceVendor() const override {
        return "Null";
    }

    DownloadCountingRasterizer rasterizer;
};

}

TEST_CASE("Core readback cache: a page read again after another page skips the GPU download",
          "[core][nx2][readback_cache][core_readback_reuse]") {
    const int invalidations = GENERATE(range(0, 8));
    const bool async_gpu = GENERATE(false, true);
    ScopedSystemTestContext context;
    const bool old_ampere = Tegra::g_nx2_ampere.load();
    const bool old_reactive = Settings::values.use_reactive_flushing.GetValue();
    const auto old_backend = Settings::values.renderer_backend.GetValue();
    SCOPE_EXIT {
        Tegra::g_nx2_ampere.store(old_ampere);
        Settings::values.use_reactive_flushing.SetValue(old_reactive);
        Settings::values.renderer_backend.SetValue(old_backend);
    };
    Tegra::g_nx2_ampere.store(true);
    Settings::values.use_reactive_flushing.SetValue(true);
    Settings::values.renderer_backend.SetValue(Settings::RendererBackend::Null);

    Core::System system;
    system.Initialize();
    system.InitializeHost1x();
    Kernel::KProcess process{system.Kernel()};
    SCOPE_EXIT {
        system.Kernel().UnregisterKernelObject(&process);
    };
    auto& table = process.GetPageTable().GetImpl();
    table.Resize(39, Core::Memory::YUZU_PAGEBITS);
    auto& memory = process.GetMemory();
    memory.SetCurrentPageTable(process);
    table.fastmem_arena = system.DeviceMemory().buffer.VirtualBasePointer();
    REQUIRE(table.fastmem_arena != nullptr);

    const u64 page_a = GuestBase;
    const u64 page_b = GuestBase + YUZU_PAGESIZE;
    system.DeviceMemory().buffer.ClearBackingRegion(0x4000000, 2 * YUZU_PAGESIZE, 0);
    memory.MapMemoryRegion(table, Common::ProcessAddress{GuestBase}, 2 * YUZU_PAGESIZE,
                           Common::PhysicalAddress{Core::DramMemoryMap::Base + 0x4000000},
                           Common::MemoryPermission::ReadWrite, false);

    auto& device_memory = system.Host1x().MemoryManager();
    const auto asid = device_memory.RegisterProcess(&memory);
    const DAddr base = device_memory.Allocate(2 * YUZU_PAGESIZE);
    device_memory.Map(base, GuestBase, 2 * YUZU_PAGESIZE, asid);
    SCOPE_EXIT {
        device_memory.Unmap(base, 2 * YUZU_PAGESIZE);
        device_memory.Free(base, 2 * YUZU_PAGESIZE);
        device_memory.UnregisterProcess(asid);
    };

    HeadlessWindow window;
    auto& gpu = system.EmplaceGPUForTest(async_gpu);
    auto renderer = std::make_unique<DownloadCountingRenderer>(window, gpu);
    auto& downloads = renderer->rasterizer.downloads;
    gpu.BindRenderer(std::move(renderer));
    gpu.Start();
    SCOPE_EXIT {
        gpu.NotifyShutdown();
    };
    for (int i = 0; i < invalidations; ++i) {
        gpu.InvalidateReadbackCache();
    }

    device_memory.UpdatePagesCachedCount(base, 2 * YUZU_PAGESIZE, 1);
    REQUIRE(table.entries[page_a >> Core::Memory::YUZU_PAGEBITS].Type() ==
            Common::PageType::RasterizerCachedMemory);

    int after_both_pages = -1;
    std::thread core_thread([&] {
        system.RegisterCoreThread(0);
        static_cast<void>(memory.Read32(Common::ProcessAddress{page_a}));
        static_cast<void>(memory.Read32(Common::ProcessAddress{page_b}));
        after_both_pages = downloads.load();
        static_cast<void>(memory.Read32(Common::ProcessAddress{page_a}));
    });
    core_thread.join();
    gpu.WaitForIdle();

    INFO("readback generation " << gpu.ReadbackGeneration() << ", async GPU " << async_gpu);
    REQUIRE(after_both_pages == 2);
    CHECK(downloads.load() == 2);
}
