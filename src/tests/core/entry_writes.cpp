// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "common/page_table.h"
#include "common/scope_exit.h"
#include "core/core.h"
#include "core/device_memory.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/kernel.h"
#include "core/memory.h"
#include "tests/core/system_test_context.h"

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
