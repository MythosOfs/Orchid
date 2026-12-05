// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <cstring>
#include <optional>
#include <thread>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "common/page_table.h"
#include "common/scope_exit.h"
#include "core/core.h"
#include "core/device_memory.h"
#include "core/frontend/emu_window.h"
#include "core/frontend/graphics_context.h"
#include "core/gpu_dirty_memory_manager.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/kernel.h"
#include "core/memory.h"
#include "tests/core/system_test_context.h"
#include "video_core/gpu.h"
#include "video_core/host1x/host1x.h"
#include "video_core/renderer_base.h"
#include "video_core/renderer_null/null_rasterizer.h"

namespace {

constexpr u64 RegionBase = 0x40000000;
constexpr u64 RegionSize = 0x2000000;
constexpr int Iterations = 48;

bool RegionIsUnmapped(const Common::PageTable& table, u64 base, u64 size) {
    const u64 first = base >> Core::Memory::YUZU_PAGEBITS;
    const u64 last = (base + size) >> Core::Memory::YUZU_PAGEBITS;
    for (u64 page = first; page < last; ++page) {
        if (table.entries[page].Type() != Common::PageType::Unmapped) {
            return false;
        }
    }
    return true;
}

}

TEST_CASE("A cache mark racing an unmap cannot resurrect decommitted page entries",
          "[core][entry_writes]") {
    ScopedSystemTestContext context;
    Core::System system;
    system.Initialize();
    Kernel::KProcess process{system.Kernel()};
    SCOPE_EXIT { system.Kernel().UnregisterKernelObject(&process); };

    auto& table = process.GetPageTable().GetImpl();
    table.Resize(39, Core::Memory::YUZU_PAGEBITS);
    auto& memory = process.GetMemory();
    memory.SetCurrentPageTable(process);
    const auto target = Common::PhysicalAddress{Core::DramMemoryMap::Base + 0x4000000};

    memory.MapMemoryRegion(table, Common::ProcessAddress{RegionBase}, RegionSize, target,
                           Common::MemoryPermission::ReadWrite, false);

    std::atomic<u64> gate{0};
    std::atomic<u64> done{0};
    auto worker = [&](auto&& op) {
        for (u64 i = 0; i < Iterations; ++i) {
            while (gate.load(std::memory_order_acquire) <= i) {
            }
            op();
            done.fetch_add(1, std::memory_order_release);
        }
    };
    std::thread marker(worker, [&] {
        memory.RasterizerMarkRegionCached(Common::ProcessAddress{RegionBase}, RegionSize, true);
    });
    std::thread unmapper(worker, [&] {
        memory.UnmapRegion(table, Common::ProcessAddress{RegionBase}, RegionSize, false);
    });

    for (u64 i = 0; i < Iterations; ++i) {
        gate.store(i + 1, std::memory_order_release);
        while (done.load(std::memory_order_acquire) < 2 * (i + 1)) {
        }
        CHECK(RegionIsUnmapped(table, RegionBase, RegionSize));
        memory.MapMemoryRegion(table, Common::ProcessAddress{RegionBase}, RegionSize, target,
                               Common::MemoryPermission::ReadWrite, false);
    }
    marker.join();
    unmapper.join();
}

TEST_CASE("Entry-write sequences keep their documented type transitions",
          "[core][entry_writes]") {
    ScopedSystemTestContext context;
    Core::System system;
    system.Initialize();
    Kernel::KProcess process{system.Kernel()};
    SCOPE_EXIT { system.Kernel().UnregisterKernelObject(&process); };

    auto& table = process.GetPageTable().GetImpl();
    table.Resize(39, Core::Memory::YUZU_PAGEBITS);
    auto& memory = process.GetMemory();
    memory.SetCurrentPageTable(process);
    const auto vaddr = Common::ProcessAddress{RegionBase};
    const auto target = Common::PhysicalAddress{Core::DramMemoryMap::Base + 0x4000000};
    const u64 first_page = RegionBase >> Core::Memory::YUZU_PAGEBITS;

    memory.MapMemoryRegion(table, vaddr, RegionSize, target,
                           Common::MemoryPermission::ReadWrite, false);
    CHECK(table.entries[first_page].Type() == Common::PageType::Memory);

    memory.RasterizerMarkRegionCached(vaddr, RegionSize, true);
    CHECK(table.entries[first_page].Type() == Common::PageType::RasterizerCachedMemory);

    memory.RasterizerMarkRegionCached(vaddr, RegionSize, false);
    CHECK(table.entries[first_page].Type() == Common::PageType::Memory);

    memory.MarkRegionDebug(vaddr, RegionSize, true);
    CHECK(table.entries[first_page].Type() == Common::PageType::DebugMemory);

    memory.MarkRegionDebug(vaddr, RegionSize, false);
    CHECK(table.entries[first_page].Type() == Common::PageType::Memory);

    memory.UnmapRegion(table, vaddr, RegionSize, false);
    CHECK(RegionIsUnmapped(table, RegionBase, RegionSize));

    memory.RasterizerMarkRegionCached(vaddr, RegionSize, true);
    CHECK(RegionIsUnmapped(table, RegionBase, RegionSize));
}

namespace {

class HeadlessWindow final : public Core::Frontend::EmuWindow {
public:
    std::unique_ptr<Core::Frontend::GraphicsContext> CreateSharedContext() const override {
        return nullptr;
    }
    bool IsShown() const override {
        return true;
    }
};

class ResyncingRasterizer final : public Null::RasterizerNull {
public:
    ResyncingRasterizer(Tegra::GPU& gpu, Tegra::MaxwellDeviceMemoryManager& device_memory_,
                        DAddr page_, std::optional<DAddr> dropped_page_)
        : RasterizerNull(gpu), device_memory{device_memory_}, page{page_},
          dropped_page{dropped_page_} {}

    bool OnCPUWrite(DAddr, u64) override {
        if (++reports == 1) {
            if (dropped_page) {
                device_memory.UpdatePagesCachedCount(*dropped_page, Core::Memory::YUZU_PAGESIZE, -1);
            }
            device_memory.UpdatePagesCachedCount(page, Core::Memory::YUZU_PAGESIZE, -1);
            std::memcpy(&cached, device_memory.GetPointer<u8>(page), sizeof(cached));
            device_memory.UpdatePagesCachedCount(page, Core::Memory::YUZU_PAGESIZE, 1);
            return false;
        }
        cpu_modified = true;
        return false;
    }

    Tegra::MaxwellDeviceMemoryManager& device_memory;
    DAddr page;
    std::optional<DAddr> dropped_page;
    int reports = 0;
    u32 cached = 0;
    bool cpu_modified = false;
};

class ResyncingRenderer final : public VideoCore::RendererBase {
public:
    ResyncingRenderer(Core::Frontend::EmuWindow& window, Tegra::GPU& gpu,
                      Tegra::MaxwellDeviceMemoryManager& device_memory, DAddr page,
                      std::optional<DAddr> dropped_page)
        : RendererBase(window, nullptr), rasterizer{gpu, device_memory, page, dropped_page} {}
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

    ResyncingRasterizer rasterizer;
};

}

TEST_CASE("A CPU store a cache resynced under re-marks its page",
          "[core][entry_writes][tracked_generation]") {
    ScopedSystemTestContext context;
    Core::System system;
    system.Initialize();
    system.InitializeHost1x();
    Kernel::KProcess process{system.Kernel()};
    SCOPE_EXIT { system.Kernel().UnregisterKernelObject(&process); };

    auto& table = process.GetPageTable().GetImpl();
    table.Resize(39, Core::Memory::YUZU_PAGEBITS);
    auto& memory = process.GetMemory();
    memory.SetCurrentPageTable(process);
    memory.SetGPUDirtyManagers(system.GetGPUDirtyMemoryManager());
    const auto store = GENERATE(as<std::string>{}, "Write32", "WriteBlock", "WriteExclusive32",
                                "Write32 to a page the cache dropped");
    INFO(store);
    const bool to_dropped_page = store == "Write32 to a page the cache dropped";
    const auto vaddr = Common::ProcessAddress{RegionBase};
    const u64 second_page = RegionBase + Core::Memory::YUZU_PAGESIZE;
    system.DeviceMemory().buffer.ClearBackingRegion(0x4000000, 2 * Core::Memory::YUZU_PAGESIZE, 0);
    memory.MapMemoryRegion(table, vaddr, 2 * Core::Memory::YUZU_PAGESIZE,
                           Common::PhysicalAddress{Core::DramMemoryMap::Base + 0x4000000},
                           Common::MemoryPermission::ReadWrite, false);
    memory.Write32(vaddr, 0x11111111);
    memory.Write32(second_page, 0x11111111);

    auto& device_memory = system.Host1x().MemoryManager();
    const auto asid = device_memory.RegisterProcess(&memory);
    const DAddr base = device_memory.Allocate(2 * Core::Memory::YUZU_PAGESIZE);
    device_memory.Map(base, RegionBase, 2 * Core::Memory::YUZU_PAGESIZE, asid);
    const DAddr page = base;
    const auto dropped_page = to_dropped_page
                                  ? std::optional<DAddr>{base + Core::Memory::YUZU_PAGESIZE}
                                  : std::nullopt;
    SCOPE_EXIT {
        device_memory.Unmap(base, 2 * Core::Memory::YUZU_PAGESIZE);
        device_memory.Free(base, 2 * Core::Memory::YUZU_PAGESIZE);
        device_memory.UnregisterProcess(asid);
    };

    HeadlessWindow window;
    auto& gpu = system.EmplaceGPUForTest();
    auto renderer = std::make_unique<ResyncingRenderer>(window, gpu, device_memory, page,
                                                        dropped_page);
    auto& rasterizer = renderer->rasterizer;
    gpu.BindRenderer(std::move(renderer));

    device_memory.UpdatePagesCachedCount(base, 2 * Core::Memory::YUZU_PAGESIZE, 1);
    REQUIRE(table.entries[RegionBase >> Core::Memory::YUZU_PAGEBITS].Type() ==
            Common::PageType::RasterizerCachedMemory);
    REQUIRE(table.entries[second_page >> Core::Memory::YUZU_PAGEBITS].Type() ==
            Common::PageType::RasterizerCachedMemory);

    constexpr u32 stored = 0x22222222;
    if (store == "Write32") {
        memory.Write32(vaddr, stored);
    } else if (store == "WriteBlock") {
        REQUIRE(memory.WriteBlock(vaddr, &stored, sizeof(stored)));
    } else if (to_dropped_page) {
        memory.Write32(second_page, stored);
        REQUIRE(table.entries[second_page >> Core::Memory::YUZU_PAGEBITS].Type() ==
                Common::PageType::Memory);
    } else {
        REQUIRE(memory.WriteExclusive32(vaddr, stored, 0x11111111));
    }

    u32 in_memory = 0;
    std::memcpy(&in_memory, device_memory.GetPointer<u8>(dropped_page.value_or(page)),
                sizeof(in_memory));
    REQUIRE(in_memory == stored);
    REQUIRE(rasterizer.reports >= 1);
    CHECK(rasterizer.cached == 0x11111111);
    CHECK(rasterizer.cpu_modified != to_dropped_page);
    CHECK(rasterizer.reports == (to_dropped_page ? 1 : 2));
}
