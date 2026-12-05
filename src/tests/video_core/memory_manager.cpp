// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project

#include <algorithm>
#include <atomic>
#include <future>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/common_types.h"
#include "common/scope_exit.h"
#include "core/core.h"
#include "core/device_memory.h"
#include "video_core/gpu.h"
#include "video_core/host1x/gpu_device_memory_manager.h"
#include "video_core/memory_manager.h"
#include "video_core/renderer_null/null_rasterizer.h"

namespace {

struct CountingRasterizer : Null::RasterizerNull {
    using Null::RasterizerNull::RasterizerNull;
    void ModifyGPUMemory(size_t, GPUVAddr addr, u64 size) override {
        if (hold_first_modify.exchange(false, std::memory_order_acq_rel)) {
            first_modify_entered.set_value(true);
            release_first_modify.wait(false);
        }
        std::scoped_lock lock(calls_mutex);
        calls.emplace_back(addr, size);
    }
    void UnmapMemory(DAddr addr, u64 size) override {
        std::scoped_lock lock(calls_mutex);
        unmaps.emplace_back(addr, size);
    }
    void InnerInvalidation(std::span<const std::pair<DAddr, std::size_t>> sequences) override {
        std::scoped_lock lock(calls_mutex);
        inners.assign(sequences.begin(), sequences.end());
    }
    std::mutex calls_mutex;
    std::vector<std::pair<GPUVAddr, u64>> calls;
    std::vector<std::pair<DAddr, u64>> unmaps;
    std::vector<std::pair<DAddr, std::size_t>> inners;
    std::atomic<bool> hold_first_modify{false};
    std::promise<bool> first_modify_entered;
    template <class F>
    std::jthread ParkModify(F operation) {
        hold_first_modify.store(true);
        return std::jthread([this, operation = std::move(operation)] {
            operation();
            if (hold_first_modify.exchange(false)) {
                first_modify_entered.set_value(false);
            }
        });
    }
    void ReleaseModify() {
        release_first_modify.store(true);
        release_first_modify.notify_all();
    }
    std::atomic<bool> release_first_modify{false};
};

struct Fixture {
    Core::System system;
    Tegra::GPU gpu{system, false, false};
    CountingRasterizer rasterizer{gpu};
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device{physical};
    Tegra::MemoryManager memory{system, device};

    Fixture() {
        memory.BindRasterizer(&rasterizer);
    }
};

constexpr GPUVAddr ADDRESS_SPACE = 1ULL << 40;

}

TEST_CASE("MemoryManager: in-range maps resolve to their device address",
          "[video_core][memory_manager]") {
    Fixture f;
    f.memory.Map(0x100000, 0x40000, 0x10000);
    f.memory.Map(0x300000, 0x80000, 0x2000, Tegra::PTEKind::INVALID, false);
    CHECK(f.memory.GpuToCpuAddress(0x100000) == 0x40000U);
    CHECK(f.memory.GpuToCpuAddress(0x301000) == 0x81000U);
    f.memory.Unmap(0x300000, 0x2000);
    CHECK_FALSE(f.memory.GpuToCpuAddress(0x300000).has_value());
}

TEST_CASE("MemoryManager: maps reaching the address-space end are accepted",
          "[video_core][memory_manager]") {
    Fixture f;
    f.memory.Map(ADDRESS_SPACE - 0x2000, 0x80000, 0x2000, Tegra::PTEKind::INVALID, false);
    CHECK(f.memory.GpuToCpuAddress(ADDRESS_SPACE - 0x2000) == 0x80000U);
    f.memory.Unmap(ADDRESS_SPACE - 0x2000, 0x2000);
    CHECK(f.memory.Map(ADDRESS_SPACE - 0x10000, 0x40000, 0x10000));
    CHECK(f.memory.GpuToCpuAddress(ADDRESS_SPACE - 0x10000) == 0x40000U);
}

TEST_CASE("MemoryManager: out-of-range page table ops leave the table and listeners alone",
          "[video_core][memory_manager]") {
    Fixture f;
    f.memory.Map(0x100000, 0x40000, 0x10000);
    REQUIRE_FALSE(f.rasterizer.calls.empty());
    f.rasterizer.calls.clear();

    f.memory.Unmap(ADDRESS_SPACE + 0x100000, 0x1000);
    f.memory.Unmap(ADDRESS_SPACE, 0x1000);
    f.memory.Unmap(ADDRESS_SPACE - 0x1000, 0x4000);
    CHECK_FALSE(f.memory.Map(ADDRESS_SPACE + 0x100000, 0x90000, 0x10000));
    CHECK_FALSE(f.memory.CanMap(ADDRESS_SPACE - 0x10000, 0x90000, 0x20000, false));
    CHECK(f.memory.CanMap(ADDRESS_SPACE - 0x10000, 0x90000, 0x10000, false));
    f.memory.Map(ADDRESS_SPACE - 0x10000, 0x90000, 0x20000, Tegra::PTEKind::Z16);
    f.memory.Map(ADDRESS_SPACE + 0x2000, 0xA0000, 0x1000, Tegra::PTEKind::INVALID, false);
    f.memory.Map(ADDRESS_SPACE - 0x1000, 0xB0000, 0x2000, Tegra::PTEKind::Z16, false);
    f.memory.MapSparse(ADDRESS_SPACE - 0x8000, 0x10000);
    CHECK_FALSE(f.memory.MapSparse(ADDRESS_SPACE + 0x4000, 0x1000, false));
    f.memory.Map(ADDRESS_SPACE + 0x6000, 0xD0000, 5);
    f.memory.Map(ADDRESS_SPACE + 0x8000, 0xE0000, 5, Tegra::PTEKind::INVALID, false);

    CHECK(f.rasterizer.calls.empty());
    CHECK(f.memory.GetPageKind(ADDRESS_SPACE + 0x800) == Tegra::PTEKind::INVALID);
    CHECK(f.memory.GetPageKind(ADDRESS_SPACE + 0x4000) == Tegra::PTEKind::INVALID);
    CHECK(f.memory.GpuToCpuAddress(0x100000) == 0x40000U);
    CHECK_FALSE(f.memory.GpuToCpuAddress(ADDRESS_SPACE + 0x100000).has_value());
}

TEST_CASE("MemoryManager: an empty sparse reservation leaves kinds and listeners alone",
          "[video_core][memory_manager]") {
    Fixture f;
    f.memory.Map(0x100000, 0x40000, 0x10000, Tegra::PTEKind::Z16, false);
    f.rasterizer.calls.clear();
    CHECK(f.memory.MapSparse(0x104000, 0));
    CHECK(f.memory.MapSparse(0x104000, 0, false));
    CHECK(f.memory.GetPageKind(0x104000) == Tegra::PTEKind::Z16);
    CHECK(f.memory.GetPageKind(0x105000) == Tegra::PTEKind::Z16);
    CHECK(f.rasterizer.calls.empty());
}

TEST_CASE("MemoryManager: GetSubmappedDeviceRange skips unmapped runs",
          "[video_core][memory_manager]") {
    Fixture f;
    f.memory.Map(0x100000, 0x40000, 0x10000);
    f.memory.Map(0x120000, 0x80000, 0x20000);
    const auto runs = f.memory.GetSubmappedDeviceRange(0x100000, 0x40000);
    REQUIRE(runs.size() == 2);
    CHECK(runs[0] == std::pair<DAddr, std::size_t>{0x40000, 0x10000});
    CHECK(runs[1] == std::pair<DAddr, std::size_t>{0x80000, 0x20000});
    CHECK(f.memory.GetSubmappedDeviceRange(0x110000, 0x10000).empty());
    CHECK(f.memory.GetSubmappedDeviceRange(ADDRESS_SPACE + 0x100000, 0x1000).empty());
    f.memory.Map(ADDRESS_SPACE - 0x1000, 0xC0000, 0x1000);
    CHECK(f.memory.GetSubmappedDeviceRange(ADDRESS_SPACE - 0x1000, 0x4000).empty());
}

TEST_CASE("MemoryManager: GetSubmappedRange skips unmapped runs",
          "[video_core][memory_manager]") {
    Fixture f;
    f.memory.Map(0x100000, 0x40000, 0x10000);
    f.memory.Map(0x120000, 0x80000, 0x20000);
    const auto runs = f.memory.GetSubmappedRange(0x100000, 0x40000);
    REQUIRE(runs.size() == 2);
    CHECK(runs[0] == std::pair<GPUVAddr, std::size_t>{0x100000, 0x10000});
    CHECK(runs[1] == std::pair<GPUVAddr, std::size_t>{0x120000, 0x20000});
    CHECK(f.memory.GetSubmappedRange(ADDRESS_SPACE + 0x100000, 0x1000).empty());
    f.memory.Map(ADDRESS_SPACE - 0x1000, 0xD0000, 0x1000);
    CHECK(f.memory.GetSubmappedRange(ADDRESS_SPACE - 0x1000, 0x4000).empty());
}

TEST_CASE("MemoryManager: GetSubmappedDeviceRange splits non-contiguous device runs",
          "[video_core][memory_manager]") {
    Fixture f;
    f.memory.Map(0x200000, 0xA0000, 0x10000);
    f.memory.Map(0x210000, 0x50000, 0x10000);
    const auto runs = f.memory.GetSubmappedDeviceRange(0x200000, 0x20000);
    REQUIRE(runs.size() == 2);
    CHECK(runs[0] == std::pair<DAddr, std::size_t>{0xA0000, 0x10000});
    CHECK(runs[1] == std::pair<DAddr, std::size_t>{0x50000, 0x10000});

    f.memory.Map(0x400000, 0x60000, 0x10000);
    f.memory.Map(0x410000, 0x70000, 0x10000);
    const auto merged = f.memory.GetSubmappedDeviceRange(0x400000, 0x20000);
    REQUIRE(merged.size() == 1);
    CHECK(merged[0] == std::pair<DAddr, std::size_t>{0x60000, 0x20000});

    f.memory.Map(0x500000, 0xE0000, 0x2000, Tegra::PTEKind::INVALID, false);
    f.memory.Map(0x503000, 0xF0000, 0x1000, Tegra::PTEKind::INVALID, false);
    const auto small = f.memory.GetSubmappedDeviceRange(0x500000, 0x4000);
    REQUIRE(small.size() == 2);
    CHECK(small[0] == std::pair<DAddr, std::size_t>{0xE0000, 0x2000});
    CHECK(small[1] == std::pair<DAddr, std::size_t>{0xF0000, 0x1000});
}

TEST_CASE("MemoryManager: GetSubmappedCopyPieces zips offset-aligned device runs",
          "[video_core][memory_manager]") {
    Fixture f;
    f.memory.Map(0x100000, 0x40000, 0x2000, Tegra::PTEKind::INVALID, false);
    f.memory.Map(0x103000, 0x80000, 0x1000, Tegra::PTEKind::INVALID, false);
    f.memory.Map(0x200000, 0x60000, 0x1000, Tegra::PTEKind::INVALID, false);
    f.memory.Map(0x202000, 0x90000, 0x2000, Tegra::PTEKind::INVALID, false);
    const auto pieces = f.memory.GetSubmappedCopyPieces(0x100000, 0x200000, 0x4000);
    REQUIRE(pieces.size() == 3);
    CHECK(pieces[0].src_dev == 0x40000);
    CHECK(pieces[0].dst_dev == 0x60000);
    CHECK(pieces[0].offset == 0);
    CHECK(pieces[0].size == 0x1000);
    CHECK(pieces[0].src_mapped);
    CHECK_FALSE(pieces[1].src_mapped);
    CHECK(pieces[1].dst_dev == 0x90000);
    CHECK(pieces[1].offset == 0x2000);
    CHECK(pieces[1].size == 0x1000);
    CHECK(pieces[2].src_dev == 0x80000);
    CHECK(pieces[2].dst_dev == 0x91000);
    CHECK(pieces[2].offset == 0x3000);
    CHECK(pieces[2].size == 0x1000);
    CHECK(pieces[2].src_mapped);

    CHECK(f.memory.GetSubmappedCopyPieces(0x100000, 0x500000, 0x1000).empty());
    const auto swapped = f.memory.GetSubmappedCopyPieces(0x500000, 0x200000, 0x1000);
    REQUIRE(swapped.size() == 1);
    CHECK_FALSE(swapped[0].src_mapped);
    CHECK(swapped[0].dst_dev == 0x60000);

    f.memory.Map(0x301000, 0xC0000, 0x1000, Tegra::PTEKind::INVALID, false);
    const auto mid_run = f.memory.GetSubmappedCopyPieces(0x100000, 0x300000, 0x2000);
    REQUIRE(mid_run.size() == 1);
    CHECK(mid_run[0].src_dev == 0x41000);
    CHECK(mid_run[0].dst_dev == 0xC0000);
    CHECK(mid_run[0].offset == 0x1000);
    CHECK(mid_run[0].size == 0x1000);
    CHECK(mid_run[0].src_mapped);
}

TEST_CASE("MemoryManager: concurrent page-table ops keep neighbour entries and consistent walks",
          "[video_core][memory_manager]") {
    Fixture f;
    constexpr GPUVAddr base_a = 0x100000, base_b = 0x108000;
    constexpr DAddr dev_a = 0x40000, dev_b = 0x80000;
    constexpr std::size_t extent = 0x8000;
    constexpr int rounds = 200;

    std::atomic<bool> stop{false};
    std::atomic<bool> walk_fault{false};
    std::thread reader([&] {
        while (!stop.load(std::memory_order_relaxed)) {
            for (const auto& [dev, run_size] :
                 f.memory.GetSubmappedDeviceRange(base_a, 2 * extent)) {
                const bool in_a = dev >= dev_a && dev + run_size <= dev_a + extent;
                const bool in_b = dev >= dev_b && dev + run_size <= dev_b + extent;
                if (run_size == 0 || (dev & 0xFFF) != 0 || (!in_a && !in_b)) {
                    walk_fault.store(true, std::memory_order_relaxed);
                    return;
                }
            }
        }
    });
    const auto churn = [&](GPUVAddr base, DAddr dev, bool map_last) {
        for (int i = 0; i < rounds; ++i) {
            f.memory.Map(base, dev, extent, Tegra::PTEKind::INVALID, false);
            f.memory.Unmap(base, extent);
        }
        if (map_last) {
            f.memory.Map(base, dev, extent, Tegra::PTEKind::INVALID, false);
        } else {
            f.memory.Unmap(base, extent);
        }
    };
    std::thread writer_a([&] { churn(base_a, dev_a, true); });
    std::thread writer_b([&] { churn(base_b, dev_b, false); });
    writer_a.join();
    writer_b.join();
    stop.store(true, std::memory_order_relaxed);
    reader.join();

    CHECK_FALSE(walk_fault.load());
    const auto runs = f.memory.GetSubmappedDeviceRange(base_a, 2 * extent);
    REQUIRE(runs.size() == 1);
    CHECK(runs[0] == std::pair<DAddr, std::size_t>{dev_a, extent});
}

TEST_CASE("MemoryManager: concurrent big-page ops keep neighbour entries",
          "[video_core][memory_manager]") {
    Fixture f;
    constexpr GPUVAddr base_a = 0x400000, base_b = 0x410000;
    constexpr DAddr dev_a = 0x40000, dev_b = 0x80000;
    constexpr std::size_t extent = 0x10000;
    constexpr int rounds = 200;

    const auto churn = [&](GPUVAddr base, DAddr dev, bool map_last) {
        for (int i = 0; i < rounds; ++i) {
            f.memory.Map(base, dev, extent);
            f.memory.Unmap(base, extent);
        }
        if (map_last) {
            f.memory.Map(base, dev, extent);
        } else {
            f.memory.Unmap(base, extent);
        }
    };
    std::thread writer_a([&] { churn(base_a, dev_a, true); });
    std::thread writer_b([&] { churn(base_b, dev_b, false); });
    writer_a.join();
    writer_b.join();

    const auto runs = f.memory.GetSubmappedDeviceRange(base_a, 2 * extent);
    REQUIRE(runs.size() == 1);
    CHECK(runs[0] == std::pair<DAddr, std::size_t>{dev_a, extent});
}

TEST_CASE("MemoryManager: page-table ops report changed runs with their first address",
          "[video_core][memory_manager]") {
    Fixture f;
    f.memory.Map(0x100000, 0x40000, 0x8000, Tegra::PTEKind::INVALID, false);
    {
        std::scoped_lock lock(f.rasterizer.calls_mutex);
        f.rasterizer.calls.clear();
    }
    f.memory.Map(0x102000, 0x80000, 0x3000, Tegra::PTEKind::INVALID, false);
    f.memory.Map(0x106000, 0x90000, 0x2000, Tegra::PTEKind::INVALID, false);
    REQUIRE(f.rasterizer.calls.size() == 2);
    CHECK(f.rasterizer.calls[0] == std::pair<GPUVAddr, u64>{0x102000, 0x3000});
    CHECK(f.rasterizer.calls[1] == std::pair<GPUVAddr, u64>{0x106000, 0x2000});

    f.memory.Map(0x200000, 0xA0000, 0x8000, Tegra::PTEKind::INVALID, false);
    f.memory.Unmap(0x104000, 0x1000);
    REQUIRE(f.rasterizer.calls.size() == 4);
    CHECK(f.rasterizer.calls[2] == std::pair<GPUVAddr, u64>{0x200000, 0x8000});
    CHECK(f.rasterizer.calls[3] == std::pair<GPUVAddr, u64>{0x104000, 0x1000});

    f.memory.Map(0x400000, 0x40000, 0x20000);
    f.rasterizer.calls.clear();
    f.memory.Map(0x400000, 0x80000, 0x20000);
    f.memory.Map(0x600000, 0xC0000, 0x10000);
    f.memory.Unmap(0x410000, 0x10000);
    REQUIRE(f.rasterizer.calls.size() == 3);
    CHECK(f.rasterizer.calls[0] == std::pair<GPUVAddr, u64>{0x400000, 0x20000});
    CHECK(f.rasterizer.calls[1] == std::pair<GPUVAddr, u64>{0x600000, 0x10000});
    CHECK(f.rasterizer.calls[2] == std::pair<GPUVAddr, u64>{0x410000, 0x10000});
}

TEST_CASE("MemoryManager: Unmap reports the submapped device ranges",
          "[video_core][memory_manager]") {
    Fixture f;
    f.memory.Map(0x100000, 0x40000, 0x10000);
    f.memory.Map(0x120000, 0x80000, 0x10000);
    f.memory.Unmap(0x100000, 0x30000);
    const auto& unmaps = f.rasterizer.unmaps;
    REQUIRE(unmaps.size() == 2);
    CHECK(unmaps[0] == std::pair<DAddr, u64>{0x40000, 0x10000});
    CHECK(unmaps[1] == std::pair<DAddr, u64>{0x80000, 0x10000});
}

TEST_CASE("MemoryManager: FlushCaching invalidates the submapped device ranges",
          "[video_core][memory_manager]") {
    Fixture f;
    f.memory.Map(0x100000, 0x40000, 0x10000);
    f.memory.AccumulateInvalidation(0x100040, 0x8000);
    f.memory.FlushCaching();
    REQUIRE(f.rasterizer.inners.size() == 1);
    CHECK(f.rasterizer.inners[0] == std::pair<DAddr, std::size_t>{0x40040, 0x8000});
}

TEST_CASE("MemoryManager: a blocked modify notification cannot publish a stale kind",
          "[video_core][memory_manager]") {
    Fixture f;
    constexpr GPUVAddr base = 0x600000;
    constexpr DAddr dev_a = 0x40000, dev_b = 0x80000;
    auto first = f.rasterizer.ParkModify([&] {
        f.memory.Map(base, dev_a, 0x1000, Tegra::PTEKind::Z16, false);
    });
    SCOPE_EXIT { f.rasterizer.ReleaseModify(); };
    REQUIRE(f.rasterizer.first_modify_entered.get_future().get());
    CHECK(f.memory.GetPageKind(base) == Tegra::PTEKind::Z16);
    const u64 generation = f.memory.GpuMappingGeneration();

    std::atomic<bool> remap_done{false};
    std::thread second([&] {
        f.memory.Map(base, dev_b, 0x1000, Tegra::PTEKind::PITCH, false);
        remap_done.store(true, std::memory_order_release);
    });
    for (int spin = 0; spin < 200; ++spin) {
        std::this_thread::yield();
    }
    CHECK_FALSE(remap_done.load(std::memory_order_acquire));
    CHECK(f.memory.GetPageKind(base) == Tegra::PTEKind::Z16);

    f.rasterizer.ReleaseModify();
    first.join();
    second.join();
    CHECK(remap_done.load(std::memory_order_acquire));
    CHECK(f.memory.GpuToCpuAddress(base) == dev_b);
    CHECK(f.memory.GetPageKind(base) == Tegra::PTEKind::PITCH);
    CHECK(f.memory.GpuMappingGeneration() == generation + 1);
}

TEST_CASE("MemoryManager: a blocked big-page modify notification cannot publish a stale kind",
          "[video_core][memory_manager]") {
    Fixture f;
    constexpr GPUVAddr base = 0x600000;
    constexpr DAddr dev_a = 0x40000, dev_b = 0x80000;
    auto first = f.rasterizer.ParkModify([&] {
        f.memory.Map(base, dev_a, 0x10000, Tegra::PTEKind::Z16, true);
    });
    SCOPE_EXIT { f.rasterizer.ReleaseModify(); };
    REQUIRE(f.rasterizer.first_modify_entered.get_future().get());
    CHECK(f.memory.GetPageKind(base) == Tegra::PTEKind::Z16);
    const u64 generation = f.memory.GpuMappingGeneration();

    std::atomic<bool> remap_done{false};
    std::thread second([&] {
        f.memory.Map(base, dev_b, 0x10000, Tegra::PTEKind::PITCH, true);
        remap_done.store(true, std::memory_order_release);
    });
    for (int spin = 0; spin < 200; ++spin) {
        std::this_thread::yield();
    }
    CHECK_FALSE(remap_done.load(std::memory_order_acquire));
    CHECK(f.memory.GetPageKind(base) == Tegra::PTEKind::Z16);

    f.rasterizer.ReleaseModify();
    first.join();
    second.join();
    CHECK(remap_done.load(std::memory_order_acquire));
    CHECK(f.memory.GpuToCpuAddress(base) == dev_b);
    CHECK(f.memory.GetPageKind(base) == Tegra::PTEKind::PITCH);
    CHECK(f.memory.GpuMappingGeneration() == generation + 1);
}

TEST_CASE("MemoryManager: Unmap commits both levels before notifying and reports the old backing",
          "[video_core][memory_manager]") {
    Fixture f;
    constexpr GPUVAddr base = 0x600000;
    constexpr DAddr dev_a = 0x40000, dev_b = 0x80000;
    f.memory.Map(base, dev_a, 0x2000, Tegra::PTEKind::Z16, false);
    {
        std::scoped_lock lock(f.rasterizer.calls_mutex);
        f.rasterizer.calls.clear();
        f.rasterizer.unmaps.clear();
    }

    auto unmapper = f.rasterizer.ParkModify([&] {
        f.memory.Unmap(base, 0x2000);
    });
    SCOPE_EXIT { f.rasterizer.ReleaseModify(); };
    REQUIRE(f.rasterizer.first_modify_entered.get_future().get());
    {
        std::scoped_lock lock(f.rasterizer.calls_mutex);
        REQUIRE(f.rasterizer.unmaps.size() == 1);
        CHECK(f.rasterizer.unmaps[0] == std::pair<DAddr, u64>{dev_a, 0x2000});
    }
    CHECK_FALSE(f.memory.GpuToCpuAddress(base).has_value());
    CHECK_FALSE(f.memory.GpuToCpuAddress(base + 0x1000).has_value());
    CHECK(f.memory.GetPageKind(base) == Tegra::PTEKind::INVALID);
    CHECK(f.memory.GetSubmappedDeviceRange(base, 0x2000).empty());

    std::atomic<bool> remap_done{false};
    std::thread remapper([&] {
        f.memory.Map(base, dev_b, 0x2000, Tegra::PTEKind::PITCH, false);
        remap_done.store(true, std::memory_order_release);
    });
    for (int spin = 0; spin < 200; ++spin) {
        std::this_thread::yield();
    }
    CHECK_FALSE(remap_done.load(std::memory_order_acquire));
    CHECK(f.memory.GetPageKind(base) == Tegra::PTEKind::INVALID);

    f.rasterizer.ReleaseModify();
    unmapper.join();
    remapper.join();

    CHECK(remap_done.load(std::memory_order_acquire));
    CHECK(f.memory.GpuToCpuAddress(base) == dev_b);
    CHECK(f.memory.GetPageKind(base) == Tegra::PTEKind::PITCH);
    std::scoped_lock lock(f.rasterizer.calls_mutex);
    REQUIRE(f.rasterizer.calls.size() == 2);
    CHECK(f.rasterizer.calls[0] == std::pair<GPUVAddr, u64>{base, 0x2000});
    CHECK(f.rasterizer.calls[1] == std::pair<GPUVAddr, u64>{base, 0x2000});
}

TEST_CASE("MemoryManager: device-span maps reject backing outside the device space",
          "[video_core][memory_manager]") {
    Fixture f;
    constexpr DAddr device_limit = DAddr{1} << 36;
    constexpr GPUVAddr gpu_base = 0x600000;
    SECTION("an empty request publishes no pages, including at the device limit") {
        CHECK(f.memory.Map(gpu_base, device_limit, 0, Tegra::PTEKind::PITCH, false));
        CHECK_FALSE(f.memory.GpuToCpuAddress(gpu_base));
        CHECK(f.memory.GetPageKind(gpu_base) == Tegra::PTEKind::INVALID);
    }
    const auto no_callbacks = [&] {
        std::scoped_lock lock(f.rasterizer.calls_mutex);
        return f.rasterizer.calls.empty() && f.rasterizer.unmaps.empty() &&
               f.rasterizer.inners.empty();
    };

    SECTION("a span ending exactly at the device limit stays valid") {
        f.memory.Map(gpu_base, device_limit - 0x1000, 0x1000, Tegra::PTEKind::INVALID, false);
        const auto runs = f.memory.GetSubmappedDeviceRange(gpu_base, 0x1000);
        REQUIRE(runs.size() == 1);
        CHECK(runs[0] == std::pair<DAddr, std::size_t>{device_limit - 0x1000, 0x1000});
    }
    SECTION("a span ending on the last legal byte is accepted") {
        f.memory.Map(gpu_base, device_limit - 1, 1, Tegra::PTEKind::INVALID, false);
        const auto runs = f.memory.GetSubmappedDeviceRange(gpu_base, 0x1000);
        REQUIRE(runs.size() == 1);
        CHECK(runs[0] == std::pair<DAddr, std::size_t>{device_limit - 0x1000, 0x1000});
    }
    SECTION("the first byte of an extra page requires its whole backing") {
        CHECK_FALSE(f.memory.Map(gpu_base, device_limit - 0x1000, 0x1001,
                                 Tegra::PTEKind::PITCH, false));
        CHECK_FALSE(f.memory.Map(gpu_base, device_limit + 0x1000, 1,
                                 Tegra::PTEKind::PITCH, false));
        CHECK(no_callbacks());
    }
    SECTION("a span starting at the device limit is refused without side effects") {
        f.memory.Map(gpu_base, device_limit, 0x1000, Tegra::PTEKind::INVALID, false);
        CHECK_FALSE(f.memory.GpuToCpuAddress(gpu_base).has_value());
        CHECK(f.memory.GetSubmappedDeviceRange(gpu_base, 0x1000).empty());
        CHECK(f.memory.GetSubmappedRange(gpu_base, 0x1000).empty());
        CHECK(f.memory.GetPageKind(gpu_base) == Tegra::PTEKind::INVALID);
        CHECK(no_callbacks());
    }
    SECTION("a span straddling the device limit is refused without side effects") {
        f.memory.Map(gpu_base, device_limit - 0x1000, 0x2000, Tegra::PTEKind::INVALID, false);
        CHECK_FALSE(f.memory.GpuToCpuAddress(gpu_base).has_value());
        CHECK(f.memory.GetSubmappedDeviceRange(gpu_base, 0x2000).empty());
        CHECK(f.memory.GetPageKind(gpu_base) == Tegra::PTEKind::INVALID);
        CHECK(no_callbacks());
    }
    SECTION("an unaligned span inside the last page maps its floored backing") {
        f.memory.Map(gpu_base, device_limit - 0x800, 0x800, Tegra::PTEKind::INVALID, false);
        CHECK(f.memory.GpuToCpuAddress(gpu_base) == device_limit - 0x1000);
    }
    SECTION("a multi-page span overflowing the device limit is refused") {
        f.memory.Map(gpu_base, device_limit - 0x800, 0x2000, Tegra::PTEKind::INVALID, false);
        CHECK_FALSE(f.memory.GpuToCpuAddress(gpu_base).has_value());
        CHECK(f.memory.GetPageKind(gpu_base) == Tegra::PTEKind::INVALID);
        CHECK(no_callbacks());
    }
    SECTION("a refused map keeps the existing mapping") {
        f.memory.Map(gpu_base, 0x40000, 0x2000, Tegra::PTEKind::PITCH, false);
        f.memory.Map(gpu_base, device_limit, 0x2000, Tegra::PTEKind::Z16, false);
        CHECK(f.memory.GpuToCpuAddress(gpu_base) == 0x40000U);
        CHECK(f.memory.GetPageKind(gpu_base) == Tegra::PTEKind::PITCH);
        std::scoped_lock lock(f.rasterizer.calls_mutex);
        REQUIRE(f.rasterizer.calls.size() == 1);
    }
    SECTION("big-page spans obey the same device limit") {
        f.memory.Map(gpu_base, device_limit - 0x10000, 0x10000, Tegra::PTEKind::INVALID, true);
        CHECK(f.memory.GetSubmappedDeviceRange(gpu_base, 0x10000).size() == 1);
        f.memory.Map(gpu_base + 0x10000, device_limit - 0x10000, 0x20000,
                     Tegra::PTEKind::INVALID, true);
        CHECK_FALSE(f.memory.GpuToCpuAddress(gpu_base + 0x10000).has_value());
    }
    SECTION("the published big-page backing, not the request size, decides") {
        f.memory.Map(gpu_base, device_limit - 0x1000, 5, Tegra::PTEKind::PITCH, false);
        CHECK(f.memory.GpuToCpuAddress(gpu_base).has_value());
        CHECK(f.memory.GetPageKind(gpu_base) == Tegra::PTEKind::PITCH);

        f.memory.Map(gpu_base + 0x10000, device_limit - 0x1000, 5,
                     Tegra::PTEKind::PITCH, true);
        CHECK_FALSE(f.memory.GpuToCpuAddress(gpu_base + 0x10000).has_value());
        CHECK(f.memory.GetPageKind(gpu_base + 0x10000) == Tegra::PTEKind::INVALID);

        f.memory.Map(gpu_base + 0x20000, device_limit - 0x8000, 0x8000,
                     Tegra::PTEKind::PITCH, true);
        CHECK_FALSE(f.memory.GpuToCpuAddress(gpu_base + 0x20000).has_value());

        f.memory.Map(gpu_base + 0x30000, device_limit - 0x10000, 0x10000,
                     Tegra::PTEKind::PITCH, true);
        CHECK(f.memory.GpuToCpuAddress(gpu_base + 0x30000).has_value());
        CHECK(f.memory.GetPageKind(gpu_base + 0x30000) == Tegra::PTEKind::PITCH);
    }
    SECTION("copy pieces treat a refused map as a normal hole") {
        constexpr GPUVAddr dst_gpu = 0x800000;
        f.memory.Map(dst_gpu, 0x80000, 0x2000, Tegra::PTEKind::INVALID, false);
        f.memory.Map(gpu_base, device_limit, 0x2000, Tegra::PTEKind::INVALID, false);
        const auto pieces = f.memory.GetSubmappedCopyPieces(gpu_base, dst_gpu, 0x2000);
        REQUIRE(pieces.size() == 1);
        CHECK_FALSE(pieces[0].src_mapped);
        f.memory.Map(gpu_base, device_limit - 0x2000, 0x2000, Tegra::PTEKind::INVALID, false);
        const auto mapped = f.memory.GetSubmappedCopyPieces(gpu_base, dst_gpu, 0x2000);
        REQUIRE(mapped.size() == 1);
        CHECK(mapped[0].src_mapped);
        CHECK(mapped[0].src_dev == device_limit - 0x2000);
    }
}
