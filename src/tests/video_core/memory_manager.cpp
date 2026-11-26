// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project

#include <algorithm>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/common_types.h"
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
        calls.emplace_back(addr, size);
    }
    std::vector<std::pair<GPUVAddr, u64>> calls;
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
    CHECK(f.memory.GpuToCpuAddress(0x100000) == 0x40000);
    CHECK(f.memory.GpuToCpuAddress(0x301000) == 0x81000);
    f.memory.Unmap(0x300000, 0x2000);
    CHECK_FALSE(f.memory.GpuToCpuAddress(0x300000).has_value());
}

TEST_CASE("MemoryManager: maps reaching the address-space end are accepted",
          "[video_core][memory_manager]") {
    Fixture f;
    f.memory.Map(ADDRESS_SPACE - 0x2000, 0x80000, 0x2000, Tegra::PTEKind::INVALID, false);
    CHECK(f.memory.GpuToCpuAddress(ADDRESS_SPACE - 0x2000) == 0x80000);
    f.memory.Unmap(ADDRESS_SPACE - 0x2000, 0x2000);
    f.memory.Map(ADDRESS_SPACE - 0x10000, 0x40000, 0x10000);
    CHECK(f.memory.GpuToCpuAddress(ADDRESS_SPACE - 0x10000) == 0x40000);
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
    f.memory.Map(ADDRESS_SPACE + 0x100000, 0x90000, 0x10000);
    f.memory.Map(ADDRESS_SPACE - 0x10000, 0x90000, 0x20000, Tegra::PTEKind::Z16);
    f.memory.Map(ADDRESS_SPACE + 0x2000, 0xA0000, 0x1000, Tegra::PTEKind::INVALID, false);
    f.memory.Map(ADDRESS_SPACE - 0x1000, 0xB0000, 0x2000, Tegra::PTEKind::Z16, false);
    f.memory.MapSparse(ADDRESS_SPACE - 0x8000, 0x10000);
    f.memory.MapSparse(ADDRESS_SPACE + 0x4000, 0x1000, false);
    f.memory.Map(ADDRESS_SPACE + 0x6000, 0xD0000, 5);
    f.memory.Map(ADDRESS_SPACE + 0x8000, 0xE0000, 5, Tegra::PTEKind::INVALID, false);

    CHECK(f.rasterizer.calls.empty());
    CHECK(f.memory.GetPageKind(ADDRESS_SPACE + 0x800) == Tegra::PTEKind::INVALID);
    CHECK(f.memory.GetPageKind(ADDRESS_SPACE + 0x4000) == Tegra::PTEKind::INVALID);
    CHECK(f.memory.GpuToCpuAddress(0x100000) == 0x40000);
    CHECK_FALSE(f.memory.GpuToCpuAddress(ADDRESS_SPACE + 0x100000).has_value());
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
