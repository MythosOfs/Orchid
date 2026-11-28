// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "core/core.h"
#include "core/device_memory.h"
#include "core/hle/kernel/k_page_table.h"
#include "core/hle/kernel/k_process.h"
#include "core/memory.h"
#include "tests/core/system_test_context.h"
#include "video_core/gpu.h"
#include "video_core/engines/maxwell_dma.h"
#include "video_core/engines/maxwell_dma_const_a.h"
#include "video_core/host1x/gpu_device_memory_manager.h"
#include "video_core/memory_manager.h"
#include "video_core/renderer_null/null_rasterizer.h"

TEST_CASE("CONST_A DMA remap repeats exactly one component per element",
          "[video_core][maxwell_dma]") {
    STATIC_REQUIRE(std::endian::native == std::endian::little);
    STATIC_REQUIRE(Tegra::Engines::ExpandConstA(0x12345678U, 1) == 0x78787878U);
    STATIC_REQUIRE(Tegra::Engines::ExpandConstA(0x12345678U, 2) == 0x56785678U);
    STATIC_REQUIRE(Tegra::Engines::ExpandConstA(0x12345678U, 4) == 0x12345678U);

    constexpr std::array<std::uint32_t, 8> values{
        0, 1, 0xff, 0x01020304, 0x12345678, 0xabcd0001, 0xff00ff00, 0xffffffff,
    };
    for (const auto width : {1U, 2U, 4U}) {
        for (const auto count : {0U, 1U, 2U, 3U, 7U, 31U, 1024U}) {
            for (const auto value : values) {
                INFO("width=" << width << " count=" << count << " value=" << value);
                const std::vector<std::uint32_t> words(
                    count, Tegra::Engines::ExpandConstA(value, width));
                std::vector<std::uint8_t> actual(count * width);
                if (!actual.empty()) {
                    std::memcpy(actual.data(), words.data(), actual.size());
                }
                std::vector<std::uint8_t> expected(count * width);
                for (std::size_t byte = 0; byte < expected.size(); ++byte) {
                    expected[byte] =
                        static_cast<std::uint8_t>(value >> (8 * (byte % width)));
                }
                CHECK(actual == expected);
            }
        }
    }
}

namespace {

struct FailingAccelerate final : Tegra::Engines::AccelerateDMAInterface {
    bool BufferCopy(GPUVAddr, GPUVAddr, u64) override {
        ++copies;
        return false;
    }
    bool BufferClear(GPUVAddr, u64, u32) override {
        return false;
    }
    bool ImageToBuffer(const Tegra::DMA::ImageCopy&, const Tegra::DMA::ImageOperand&,
                       const Tegra::DMA::BufferOperand&) override {
        return false;
    }
    bool BufferToImage(const Tegra::DMA::ImageCopy&, const Tegra::DMA::BufferOperand&,
                       const Tegra::DMA::ImageOperand&) override {
        return false;
    }
    int copies = 0;
};

struct FallbackRasterizer final : Null::RasterizerNull {
    using RasterizerNull::RasterizerNull;
    Tegra::Engines::AccelerateDMAInterface& AccessAccelerateDMA() override {
        return accelerate;
    }
    FailingAccelerate accelerate;
};

struct DmaFixture {
    static constexpr u64 phys = 0x80000, guest = 0x200000, dev_base = 0x40000;
    static constexpr u64 guest_span = 0x200000;

    ScopedSystemTestContext context;
    Core::System system;
    std::unique_ptr<Kernel::KProcess> process;
    std::unique_ptr<Tegra::MaxwellDeviceMemoryManager> device;
    std::unique_ptr<Tegra::GPU> gpu;
    std::unique_ptr<FallbackRasterizer> rasterizer;
    std::unique_ptr<Tegra::MemoryManager> memory;
    std::unique_ptr<Tegra::Engines::MaxwellDMA> dma;

    DmaFixture() {
        system.Initialize();
        process = std::make_unique<Kernel::KProcess>(system.Kernel());
        device = std::make_unique<Tegra::MaxwellDeviceMemoryManager>(system.DeviceMemory());
        gpu = std::make_unique<Tegra::GPU>(system, false, false);
        rasterizer = std::make_unique<FallbackRasterizer>(*gpu);
        memory = std::make_unique<Tegra::MemoryManager>(system, *device, 32, 1ULL << 31, 16);
        dma = std::make_unique<Tegra::Engines::MaxwellDMA>(*memory);

        auto& cpu = process->GetMemory();
        auto& table = process->GetPageTable().GetImpl();
        table.Resize(32, 12);
        cpu.SetCurrentPageTable(*process);
        system.DeviceMemory().buffer.ClearBackingRegion(phys, guest_span, 0);
        cpu.MapMemoryRegion(table, Common::ProcessAddress{guest}, guest_span,
                            Common::PhysicalAddress{Core::DramMemoryMap::Base + phys},
                            Common::MemoryPermission::ReadWrite, false);
        const auto asid = device->RegisterProcess(&cpu);
        device->Map(dev_base, guest, guest_span, asid, true);
        memory->BindRasterizer(rasterizer.get());
        dma->BindRasterizer(rasterizer.get());
    }

    ~DmaFixture() {
        system.Kernel().UnregisterKernelObject(process.get());
    }

    void Copy(GPUVAddr src, GPUVAddr dst, u32 len) {
        dma->CallMethod(system, 0x100, static_cast<u32>(src >> 32), false);
        dma->CallMethod(system, 0x101, static_cast<u32>(src), false);
        dma->CallMethod(system, 0x102, static_cast<u32>(dst >> 32), false);
        dma->CallMethod(system, 0x103, static_cast<u32>(dst), false);
        dma->CallMethod(system, 0x106, len, false);
        dma->CallMethod(system, 0xC0, 1, true);
    }

    void Clear(GPUVAddr dst, u32 len, u32 consta) {
        dma->CallMethod(system, 0x102, static_cast<u32>(dst >> 32), false);
        dma->CallMethod(system, 0x103, static_cast<u32>(dst), false);
        dma->CallMethod(system, 0x106, len, false);
        dma->CallMethod(system, 0x1C0, consta, false);
        dma->CallMethod(system, 0x1C2, (3 << 16) | 4, false);
        dma->CallMethod(system, 0xC0, 1 << 10, true);
    }
};

}

TEST_CASE("MaxwellDMA fallback copies all source bytes when the cache declined",
          "[video_core][maxwell_dma]") {
    DmaFixture f;
    constexpr GPUVAddr src_gpu = 0x100000, dst_gpu = 0x200000;
    constexpr DAddr src_dev = 0x40000, dst_dev = 0x80000;
    constexpr u64 extent = 0x3000;
    f.memory->Map(src_gpu, src_dev, extent, Tegra::PTEKind::PITCH, false);
    f.memory->Map(dst_gpu, dst_dev, extent, Tegra::PTEKind::PITCH, false);

    std::vector<u8> payload(extent);
    for (u64 i = 0; i < extent; ++i) {
        payload[i] = static_cast<u8>(i * 7 + 3);
    }
    f.device->WriteBlockUnsafe(src_dev, payload.data(), payload.size());

    f.Copy(src_gpu, dst_gpu, extent);
    CHECK(f.rasterizer->accelerate.copies == 1);

    std::vector<u8> out(extent);
    f.device->ReadBlockUnsafe(dst_dev, out.data(), out.size());
    CHECK(out == payload);
}

TEST_CASE("MaxwellDMA fallback snapshots source bytes before overlapping writes",
          "[video_core][maxwell_dma]") {
    DmaFixture f;
    constexpr GPUVAddr src_gpu = 0x100000, dst_gpu = 0x200000;
    constexpr DAddr src_dev = 0x40000;
    constexpr u64 page = 0x1000, extent = 0x3000;
    f.memory->Map(src_gpu, src_dev, extent, Tegra::PTEKind::PITCH, false);
    f.memory->Map(dst_gpu, src_dev + page, extent, Tegra::PTEKind::PITCH, false);

    const std::vector<u8> page0(page, 0xA0), page1(page, 0xB0), page2(page, 0xC0);
    f.device->WriteBlockUnsafe(src_dev, page0.data(), page);
    f.device->WriteBlockUnsafe(src_dev + page, page1.data(), page);
    f.device->WriteBlockUnsafe(src_dev + 2 * page, page2.data(), page);

    f.Copy(src_gpu, dst_gpu, extent);

    std::vector<u8> out(extent);
    f.device->ReadBlockUnsafe(src_dev + page, out.data(), out.size());
    std::vector<u8> expected(extent);
    std::copy(page0.begin(), page0.end(), expected.begin());
    std::copy(page1.begin(), page1.end(), expected.begin() + page);
    std::copy(page2.begin(), page2.end(), expected.begin() + 2 * page);
    CHECK(out == expected);
}

TEST_CASE("MaxwellDMA fallback keeps page-aware holes in the snapshot",
          "[video_core][maxwell_dma]") {
    DmaFixture f;
    constexpr GPUVAddr src_gpu = 0x100000, dst_gpu = 0x200000;
    constexpr DAddr src_dev = 0x40000, dst_dev = 0x80000;
    constexpr u64 page = 0x1000, extent = 0x3000;
    f.memory->Map(src_gpu, src_dev, page, Tegra::PTEKind::PITCH, false);
    f.memory->Map(src_gpu + 2 * page, src_dev + 2 * page, page, Tegra::PTEKind::PITCH, false);
    f.memory->Map(dst_gpu, dst_dev, page, Tegra::PTEKind::PITCH, false);
    f.memory->Map(dst_gpu + 2 * page, dst_dev + 2 * page, page, Tegra::PTEKind::PITCH, false);

    const std::vector<u8> page0(page, 0x55), page2(page, 0x66), untouched(page, 0xEE);
    f.device->WriteBlockUnsafe(src_dev, page0.data(), page);
    f.device->WriteBlockUnsafe(src_dev + 2 * page, page2.data(), page);
    f.device->WriteBlockUnsafe(dst_dev + page, untouched.data(), page);

    f.Copy(src_gpu, dst_gpu, extent);

    std::vector<u8> out0(page), out1(page), out2(page);
    f.device->ReadBlockUnsafe(dst_dev, out0.data(), page);
    f.device->ReadBlockUnsafe(dst_dev + page, out1.data(), page);
    f.device->ReadBlockUnsafe(dst_dev + 2 * page, out2.data(), page);
    CHECK(out0 == page0);
    CHECK(out1 == untouched);
    CHECK(out2 == page2);
}

TEST_CASE("MaxwellDMA: a device map outside the device space is refused and stays a hole",
          "[video_core][maxwell_dma]") {
    DmaFixture f;
    constexpr GPUVAddr src_gpu = 0x100000, dst_gpu = 0x200000;
    constexpr DAddr src_dev = 0x40000, dst_dev = 0x80000;
    constexpr DAddr device_limit = DAddr{1} << Tegra::MaxwellDeviceMemoryManager::AS_BITS;
    constexpr u64 extent = 0x2000;
    f.memory->Map(src_gpu, src_dev, extent, Tegra::PTEKind::PITCH, false);
    f.memory->Map(dst_gpu, device_limit - 0x1000, extent, Tegra::PTEKind::PITCH, false);
    CHECK_FALSE(f.memory->GpuToCpuAddress(dst_gpu).has_value());
    CHECK(f.memory->GetPageKind(dst_gpu) == Tegra::PTEKind::INVALID);

    std::vector<u8> payload(extent);
    for (u64 i = 0; i < extent; ++i) {
        payload[i] = static_cast<u8>(i * 7 + 3);
    }
    f.device->WriteBlockUnsafe(src_dev, payload.data(), payload.size());
    const std::vector<u8> sentinel(extent, 0xEE);
    f.device->WriteBlockUnsafe(dst_dev, sentinel.data(), sentinel.size());

    f.Copy(src_gpu, dst_gpu, extent);
    CHECK(f.rasterizer->accelerate.copies == 0);

    std::vector<u8> out(extent);
    f.device->ReadBlockUnsafe(dst_dev, out.data(), out.size());
    CHECK(out == sentinel);
    CHECK_FALSE(f.memory->GpuToCpuAddress(dst_gpu).has_value());

    f.Clear(dst_gpu, extent / 4, 0x42424242);
    f.device->ReadBlockUnsafe(dst_dev, out.data(), out.size());
    CHECK(out == sentinel);
    CHECK_FALSE(f.memory->GpuToCpuAddress(dst_gpu).has_value());
}

TEST_CASE("MaxwellDMA: a refused second page still routes through the pitch fallback",
          "[video_core][maxwell_dma]") {
    DmaFixture f;
    constexpr GPUVAddr src_gpu = 0x100000, dst_gpu = 0x200000;
    constexpr DAddr src_dev = 0x40000, dst_dev = 0x80000;
    constexpr DAddr device_limit = DAddr{1} << Tegra::MaxwellDeviceMemoryManager::AS_BITS;
    constexpr u64 extent = 0x2000, page = 0x1000;
    f.memory->Map(src_gpu, src_dev, extent, Tegra::PTEKind::PITCH, false);
    f.memory->Map(dst_gpu, dst_dev, page, Tegra::PTEKind::PITCH, false);
    f.memory->Map(dst_gpu + page, device_limit, page, Tegra::PTEKind::PITCH, false);
    CHECK_FALSE(f.memory->GpuToCpuAddress(dst_gpu + page).has_value());
    CHECK(f.memory->GetPageKind(dst_gpu) == Tegra::PTEKind::PITCH);

    std::vector<u8> payload(extent);
    for (u64 i = 0; i < extent; ++i) {
        payload[i] = static_cast<u8>(i * 5 + 1);
    }
    f.device->WriteBlockUnsafe(src_dev, payload.data(), payload.size());
    const std::vector<u8> sentinel(page, 0x77);
    f.device->WriteBlockUnsafe(dst_dev + page, sentinel.data(), sentinel.size());

    f.Copy(src_gpu, dst_gpu, extent);
    CHECK(f.rasterizer->accelerate.copies == 1);

    std::vector<u8> out0(page), out1(page);
    f.device->ReadBlockUnsafe(dst_dev, out0.data(), page);
    f.device->ReadBlockUnsafe(dst_dev + page, out1.data(), page);
    CHECK(out0 == std::vector<u8>(payload.begin(), payload.begin() + page));
    CHECK(out1 == sentinel);
}
