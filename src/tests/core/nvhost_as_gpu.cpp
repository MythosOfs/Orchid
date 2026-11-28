#include <algorithm>
#include <array>
#include <chrono>
#include <future>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <fmt/format.h>

#include "common/alignment.h"
#include "common/scope_exit.h"
#include "core/core.h"
#include "core/device_memory.h"
#include "core/hle/kernel/k_page_table.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/k_thread.h"
#include "core/hle/service/nvdrv/devices/nvhost_as_gpu.h"
#include "core/hle/service/nvdrv/devices/nx2_stub_device.h"
#include "core/hle/service/nvdrv/nvdrv.h"
#include "core/memory.h"
#include "tests/core/system_test_context.h"
#include "video_core/gpu.h"
#include "video_core/host1x/host1x.h"
#include "video_core/host1x/vic.h"
#include "video_core/memory_manager.h"
#include "video_core/renderer_null/null_rasterizer.h"

namespace Service::Nvidia::Devices {

struct NvhostAsGpuTestAccess {
    using Map = nvhost_as_gpu::IoctlMapBufferEx;
    using AllocSpace = nvhost_as_gpu::IoctlAllocSpace;
    using SparseRemap = nvhost_as_gpu::IoctlRemapEntry;
    using FreeSpace = nvhost_as_gpu::IoctlFreeSpace;
    using UnmapBuffer = nvhost_as_gpu::IoctlUnmapBuffer;
    using AllocAsEx = nvhost_as_gpu::IoctlAllocAsEx;

    static void Initialize(nvhost_as_gpu& device, std::shared_ptr<Tegra::MemoryManager> memory) {
        device.vm.initialised = true;
        device.vm.small_page_allocator.emplace(0x100, 0x104);
        device.gmmu = std::move(memory);
    }

    static void Reserve(nvhost_as_gpu& device, GPUVAddr address, u64 size, bool sparse = false,
                        bool big_pages = false) {
        const u32 page_size = big_pages ? device.vm.big_page_size : 0x1000;
        device.allocation_map.emplace(
            address, nvhost_as_gpu::Allocation{{}, size, page_size, sparse, big_pages});
    }

    static void AddBigPageAllocator(nvhost_as_gpu& device) {
        device.vm.big_page_allocator.emplace(0x10, 0x10000);
    }

    static void ResetAllocators(nvhost_as_gpu& device, u32 small_begin, u32 small_end,
                                u32 big_begin, u32 big_end) {
        device.vm.small_page_allocator.emplace(small_begin, small_end);
        device.vm.big_page_allocator.emplace(big_begin, big_end);
    }

    static bool IsFree(nvhost_as_gpu& device, bool big_pages, u32 page) {
        auto& allocator = big_pages ? *device.vm.big_page_allocator : *device.vm.small_page_allocator;
        return allocator.IsFree(page, 1);
    }

    static bool HasAllocation(const nvhost_as_gpu& device, GPUVAddr address) {
        return device.allocation_map.contains(address);
    }

    static void RegisterSparse(nvhost_as_gpu& device, GPUVAddr gpu, DAddr backing) {
        device.nx2_sparse_ranges[gpu] = {0x1000, backing};
    }

    static void BackSparse(nvhost_as_gpu& device, GPUVAddr address, VAddr cpu) {
        device.Nx2BackSparse(address, cpu, 0x1000);
    }
};

}

namespace {

struct ParkedRasterizer : Null::RasterizerNull {
    using RasterizerNull::RasterizerNull;
    unsigned flushes{};
    void FlushRegion(DAddr, u64, VideoCommon::CacheType) override {
        ++flushes;
    }
    bool park{};
    std::promise<void> entered;
    std::promise<void> release;
    void ModifyGPUMemory(size_t, GPUVAddr, u64) override {
        if (park) {
            entered.set_value();
            release.get_future().wait();
        }
    }
};

}

TEST_CASE("nvhost-as-gpu publishes only accepted mappings", "[nvhost_as_gpu]") {
    using namespace Service::Nvidia;
    using Access = Devices::NvhostAsGpuTestAccess;
    ScopedSystemTestContext environment;
    Core::System system;
    system.Initialize();
    system.InitializeHost1x();
    auto& kernel = system.Kernel();
    Kernel::KThread bootstrap{kernel};
    REQUIRE(Kernel::KThread::InitializeDummyThread(system, &bootstrap, nullptr).IsSuccess());
    kernel.SetCurrentEmuThread(&bootstrap);
    SCOPE_EXIT {
        kernel.SetCurrentEmuThread(nullptr);
        kernel.UnregisterKernelObject(&bootstrap);
    };
    Kernel::KProcess process{kernel};
    Kernel::KAutoObject::Create(&process);
    SCOPE_EXIT {
        kernel.UnregisterKernelObject(&process);
    };
    Kernel::KThread client{kernel};
    Kernel::KAutoObject::Create(&client);
    REQUIRE(Kernel::KThread::InitializeDummyThread(system, &client, &process).IsSuccess());
    kernel.SetCurrentEmuThread(&client);
    SCOPE_EXIT {
        process.UnregisterThread(kernel, &client);
        process.Close(kernel);
        kernel.SetCurrentEmuThread(&bootstrap);
        kernel.UnregisterKernelObject(&client);
    };
    Module module{system};
    auto& core = module.GetContainer();
    const auto session = core.OpenSession(&process);
    const auto fd = module.Open("/dev/nvhost-as-gpu", session);
    const auto device = module.GetDevice<Devices::nvhost_as_gpu>(fd);
    Tegra::GPU gpu{system, false, false};
    ParkedRasterizer recorder{gpu};
    auto memory = std::make_shared<Tegra::MemoryManager>(system, 32, 1ULL << 31, 17);
    memory->BindRasterizer(&recorder);
    Access::Initialize(*device, memory);
    std::shared_ptr<NvCore::NvMap::Handle> handle;
    REQUIRE(core.GetNvMapFile().CreateHandle(0x4000, handle) == NvResult::Success);
    handle->align = 0x1000;
    handle->pins = 1;
    handle->d_address = 0x20000;

    const auto map = [&](Access::Map& params) {
        std::span<u8> bytes{reinterpret_cast<u8*>(&params), sizeof(params)};
        Ioctl command{};
        command.raw = 0xc0284106;
        return module.Ioctl1(fd, command, bytes, bytes);
    };
    Access::Map params{};
    params.handle = handle->id;
    params.mapping_size = 0x1000;
    constexpr u64 device_limit = u64{1} << Tegra::MaxwellDeviceMemoryManager::AS_BITS;

    SECTION("device rejection returns the allocated VA and pin") {
        params.buffer_offset = device_limit;
        for (int attempt = 0; attempt < 6; ++attempt) {
            REQUIRE(map(params) == NvResult::BadValue);
            CHECK(params.offset == 0);
            CHECK(handle->pins == 1);
        }
        params.buffer_offset = 0;
        REQUIRE(map(params) == NvResult::Success);
        CHECK(handle->pins == 2);
        CHECK(params.offset == 0x100000);
        CHECK(memory->GpuToCpuAddress(params.offset) == handle->d_address);
    }
    SECTION("negative buffer offsets are invalid even when the VA space is full") {
        params.buffer_offset = -0x1000;
        CHECK(map(params) == NvResult::BadValue);
        CHECK(handle->pins == 1);

        params.buffer_offset = 0;
        params.mapping_size = 0x4000;
        REQUIRE(map(params) == NvResult::Success);
        params.mapping_size = 0x1000;
        CHECK(map(params) == NvResult::InsufficientMemory);
        params.buffer_offset = -0x40000;
        CHECK(map(params) == NvResult::BadValue);
        CHECK(handle->pins == 2);
    }
    SECTION("a dynamic mapping size must fit the allocator's page count") {
        params.mapping_size = sizeof(u32) + 1;
        REQUIRE(map(params) == NvResult::Success);
        CHECK(memory->GpuToCpuAddress(params.offset + 0xfff) == handle->d_address + 0xfff);
        CHECK_FALSE(memory->GpuToCpuAddress(params.offset + 0x1000));
        constexpr u64 largest_size = u64{std::numeric_limits<u32>::max()} << 12;
        params.mapping_size = largest_size;
        CHECK(map(params) == NvResult::InsufficientMemory);
        params.mapping_size = largest_size + 1;
        CHECK(map(params) == NvResult::BadValue);
        CHECK(handle->pins == 2);
    }
    SECTION("a rejected range crossing a fixed reservation preserves the earlier free page") {
        Access::AllocSpace fixed{};
        fixed.pages = 1;
        fixed.page_size = 0x1000;
        fixed.flags = Devices::MappingFlags::Fixed;
        fixed.offset = 0x101000;
        std::span<u8> bytes{reinterpret_cast<u8*>(&fixed), sizeof(fixed)};
        Ioctl command{};
        command.raw = 0xc0184102;
        REQUIRE(module.Ioctl1(fd, command, bytes, bytes) == NvResult::Success);

        params.mapping_size = 0x2000;
        params.buffer_offset = device_limit;
        REQUIRE(map(params) == NvResult::BadValue);
        CHECK(handle->pins == 1);
        params.mapping_size = 0x1000;
        params.buffer_offset = 0;
        REQUIRE(map(params) == NvResult::Success);
        CHECK(params.offset == 0x100000);
    }
    SECTION("a rejected map next to a fixed reservation at the cursor keeps that reservation") {
        Access::AllocSpace fixed{};
        fixed.pages = 2;
        fixed.page_size = 0x1000;
        fixed.flags = Devices::MappingFlags::Fixed;
        fixed.offset = 0x100000;
        std::span<u8> bytes{reinterpret_cast<u8*>(&fixed), sizeof(fixed)};
        Ioctl command{};
        command.raw = 0xc0184102;
        REQUIRE(module.Ioctl1(fd, command, bytes, bytes) == NvResult::Success);

        params.buffer_offset = device_limit;
        REQUIRE(map(params) == NvResult::BadValue);
        params.buffer_offset = 0;
        REQUIRE(map(params) == NvResult::Success);
        CHECK(params.offset == 0x102000);
    }
    SECTION("a sparse reservation the GMMU rejects is neither published nor kept") {
        Access::AddBigPageAllocator(*device);
        Access::AllocSpace sparse{};
        sparse.pages = 1;
        sparse.page_size = 0x20000;
        sparse.flags = Devices::MappingFlags::Fixed | Devices::MappingFlags::Sparse;
        sparse.offset = u64{1} << 32;
        std::span<u8> bytes{reinterpret_cast<u8*>(&sparse), sizeof(sparse)};
        Ioctl command{};
        command.raw = 0xc0184102;
        CHECK(module.Ioctl1(fd, command, bytes, bytes) == NvResult::BadValue);
        CHECK_FALSE(Access::HasAllocation(*device, u64{1} << 32));

        sparse.flags = Devices::MappingFlags::Sparse;
        sparse.offset = 0;
        sparse.pages = 0x8000;
        CHECK(module.Ioctl1(fd, command, bytes, bytes) == NvResult::BadValue);

        sparse.flags = Devices::MappingFlags::None;
        sparse.pages = 1;
        REQUIRE(module.Ioctl1(fd, command, bytes, bytes) == NvResult::Success);
        CHECK(sparse.offset == 0x200000);
        CHECK(Access::HasAllocation(*device, 0x200000));
        sparse.pages = 0x10000 - 0x11;
        CHECK(module.Ioctl1(fd, command, bytes, bytes) == NvResult::Success);
    }
    SECTION("a fixed reservation past the allocator leaves existing reservations alone") {
        Access::AddBigPageAllocator(*device);
        Access::AllocSpace space{};
        space.pages = 1;
        space.page_size = 0x20000;
        std::span<u8> bytes{reinterpret_cast<u8*>(&space), sizeof(space)};
        Ioctl command{};
        command.raw = 0xc0184102;
        REQUIRE(module.Ioctl1(fd, command, bytes, bytes) == NvResult::Success);
        REQUIRE(space.offset == 0x200000);

        space.flags = Devices::MappingFlags::Fixed | Devices::MappingFlags::Sparse;
        space.offset = ((u64{1} << 32) + 0x10) << 17;
        CHECK(module.Ioctl1(fd, command, bytes, bytes) == NvResult::BadValue);
        CHECK_FALSE(Access::IsFree(*device, true, 0x10));

        space.flags = Devices::MappingFlags::None;
        REQUIRE(module.Ioctl1(fd, command, bytes, bytes) == NvResult::Success);
        CHECK(space.offset == 0x220000);
    }
    SECTION("an address space past the 32-bit page allocators is rejected") {
        const auto fresh_fd = module.Open("/dev/nvhost-as-gpu", session);
        Access::AllocAsEx space{};
        space.big_page_size = 0x20000;
        space.va_range_start = 0x100000;
        space.va_range_split = 0x200000;
        space.va_range_end = (u64{1} << 44) + 0x1000;
        std::span<u8> bytes{reinterpret_cast<u8*>(&space), sizeof(space)};
        Ioctl command{};
        command.raw = 0xc0284109;
        CHECK(module.Ioctl1(fresh_fd, command, bytes, bytes) == NvResult::BadValue);
        module.Close(fresh_fd);
    }
    SECTION("random reservations and mappings match a reference allocator") {
        constexpr u32 small_begin = 0x100, small_end = 0x140, big_begin = 0x10, big_end = 0x30;
        constexpr u32 big_size = 0x20000;
        const auto ioctl = [&](u32 raw, auto& params) {
            std::span<u8> bytes{reinterpret_cast<u8*>(&params), sizeof(params)};
            Ioctl command{};
            command.raw = raw;
            return module.Ioctl1(fd, command, bytes, bytes);
        };
        struct Reservation {
            u32 pages;
            bool big;
            std::vector<u64> fixed_maps;
        };
        for (u32 seed = 1; seed <= 400; ++seed) {
            std::mt19937 rng{seed};
            Access::ResetAllocators(*device, small_begin, small_end, big_begin, big_end);
            std::array<std::vector<bool>, 2> used{std::vector<bool>(small_end - small_begin),
                                                  std::vector<bool>(big_end - big_begin)};
            std::map<u64, Reservation> reservations;
            std::map<u64, u32> dynamic_maps;
            std::string log = fmt::format("seed {}: ", seed);
            const auto bits = [](bool big) { return big ? 17U : 12U; };
            const auto begin_of = [&](bool big) { return big ? big_begin : small_begin; };
            const auto range_free = [&](bool big, u64 page, u64 pages) {
                const u64 begin = begin_of(big);
                if (page < begin || page + pages > begin + used[big].size()) {
                    return false;
                }
                return std::none_of(used[big].begin() + static_cast<s64>(page - begin),
                                    used[big].begin() + static_cast<s64>(page - begin + pages),
                                    [](bool taken) { return taken; });
            };
            const auto has_hole = [&](bool big, u32 pages) {
                for (u64 page = begin_of(big); page + pages <= begin_of(big) + used[big].size();
                     ++page) {
                    if (range_free(big, page, pages)) {
                        return true;
                    }
                }
                return false;
            };
            const auto mark = [&](bool big, u64 page, u64 pages, bool taken) {
                for (u64 index = 0; index < pages; ++index) {
                    used[big][page - begin_of(big) + index] = taken;
                }
            };
            const auto check = [&] {
                INFO(log);
                for (const bool big : {false, true}) {
                    for (u32 index = 0; index < used[big].size(); ++index) {
                        INFO((big ? "big" : "small") << " page " << begin_of(big) + index);
                        REQUIRE(Access::IsFree(*device, big, begin_of(big) + index) ==
                                !used[big][index]);
                    }
                }
            };
            const auto free_space = [&](u64 offset, u32 pages, bool big) {
                Access::FreeSpace params{};
                params.offset = offset;
                params.pages = pages;
                params.page_size = big ? big_size : 0x1000;
                return ioctl(0xc0104103, params);
            };
            const auto unmap = [&](u64 offset) {
                Access::UnmapBuffer params{};
                params.offset = static_cast<s64>(offset);
                return ioctl(0xc0084105, params);
            };
            for (int step = 0; step < 40; ++step) {
                switch (rng() % 5) {
                case 0: {
                    const bool big = rng() % 2 == 0;
                    Access::AllocSpace params{};
                    params.pages = 1 + rng() % 4;
                    params.page_size = big ? big_size : 0x1000;
                    const bool sparse = big && rng() % 2 == 0;
                    const bool fixed = rng() % 2 == 0;
                    params.flags = (sparse ? Devices::MappingFlags::Sparse
                                           : Devices::MappingFlags::None) |
                                   (fixed ? Devices::MappingFlags::Fixed
                                          : Devices::MappingFlags::None);
                    const u64 span = used[big].size() + 2;
                    u64 page = begin_of(big) - 1 + rng() % span;
                    const u32 kind = rng() % 4;
                    if (kind == 0) {
                        page += u64{1} << 32;
                    }
                    params.offset = (page << bits(big)) + (kind == 1 ? 0x800 : 0);
                    log += fmt::format("alloc {} {} {:#x}+{}{}; ", big ? "big" : "small",
                                       fixed ? "fixed" : "dynamic", params.offset, params.pages,
                                       sparse ? " sparse" : "");
                    const NvResult result = ioctl(0xc0184102, params);
                    log += fmt::format("-> {:#x}; ", params.offset);
                    INFO(log);
                    if (fixed) {
                        const bool valid = kind != 1 && range_free(big, page, params.pages);
                        REQUIRE((result == NvResult::Success) == valid);
                    } else if (result != NvResult::Success) {
                        REQUIRE_FALSE(has_hole(big, params.pages));
                    } else {
                        page = params.offset >> bits(big);
                        REQUIRE(page << bits(big) == params.offset);
                        REQUIRE(range_free(big, page, params.pages));
                    }
                    if (result == NvResult::Success) {
                        mark(big, page, params.pages, true);
                        reservations[params.offset] = {params.pages, big, {}};
                    }
                    break;
                }
                case 1: {
                    if (reservations.empty() || rng() % 6 == 0) {
                        log += "free bogus; ";
                        INFO(log);
                        REQUIRE(free_space(0x1000, 1, false) != NvResult::Success);
                        break;
                    }
                    auto it = std::next(reservations.begin(),
                                        static_cast<s64>(rng() % reservations.size()));
                    const auto [offset, reservation] = *it;
                    log += fmt::format("free {:#x}; ", offset);
                    INFO(log);
                    REQUIRE(free_space(offset, reservation.pages, reservation.big) ==
                            NvResult::Success);
                    mark(reservation.big, offset >> bits(reservation.big), reservation.pages,
                         false);
                    reservations.erase(it);
                    break;
                }
                case 2: {
                    Access::Map params{};
                    params.handle = handle->id;
                    params.mapping_size = 0x1000 * (1 + rng() % 4) - (rng() % 2 ? 0x800 : 0);
                    const u32 pages = static_cast<u32>(Common::AlignUp(params.mapping_size, 0x1000) >> 12);
                    log += fmt::format("map {:#x}; ", params.mapping_size);
                    const NvResult result = map(params);
                    log += fmt::format("-> {:#x}; ", params.offset);
                    INFO(log);
                    if (result != NvResult::Success) {
                        REQUIRE_FALSE(has_hole(false, pages));
                        break;
                    }
                    const u64 page = static_cast<u64>(params.offset) >> 12;
                    REQUIRE(range_free(false, page, pages));
                    mark(false, page, pages, true);
                    dynamic_maps[static_cast<u64>(params.offset)] = pages;
                    break;
                }
                case 3: {
                    std::vector<u64> small;
                    for (const auto& [offset, reservation] : reservations) {
                        if (!reservation.big && reservation.fixed_maps.empty()) {
                            small.push_back(offset);
                        }
                    }
                    if (small.empty()) {
                        break;
                    }
                    const u64 target = small[rng() % small.size()];
                    Access::Map params{};
                    params.handle = handle->id;
                    params.flags = Devices::MappingFlags::Fixed;
                    params.mapping_size = 0x1000;
                    params.offset = static_cast<s64>(target);
                    auto& reservation = reservations[target];
                    log += fmt::format("map fixed {:#x}; ", params.offset);
                    INFO(log);
                    REQUIRE(map(params) == NvResult::Success);
                    reservation.fixed_maps.push_back(static_cast<u64>(params.offset));
                    break;
                }
                default: {
                    if (!dynamic_maps.empty() && rng() % 2 == 0) {
                        auto it = std::next(dynamic_maps.begin(),
                                            static_cast<s64>(rng() % dynamic_maps.size()));
                        log += fmt::format("unmap {:#x}; ", it->first);
                        INFO(log);
                        REQUIRE(unmap(it->first) == NvResult::Success);
                        mark(false, it->first >> 12, it->second, false);
                        dynamic_maps.erase(it);
                        break;
                    }
                    for (auto& [offset, reservation] : reservations) {
                        if (!reservation.fixed_maps.empty()) {
                            log += fmt::format("unmap fixed {:#x}; ", reservation.fixed_maps.back());
                            INFO(log);
                            REQUIRE(unmap(reservation.fixed_maps.back()) == NvResult::Success);
                            reservation.fixed_maps.pop_back();
                            break;
                        }
                    }
                    break;
                }
                }
                check();
            }
            for (const auto& [offset, pages] : dynamic_maps) {
                REQUIRE(unmap(offset) == NvResult::Success);
                mark(false, offset >> 12, pages, false);
            }
            for (const auto& [offset, reservation] : reservations) {
                INFO(log);
                REQUIRE(free_space(offset, reservation.pages, reservation.big) == NvResult::Success);
                mark(reservation.big, offset >> bits(reservation.big), reservation.pages, false);
            }
            check();
            CHECK(handle->pins == 1);
        }
    }
    SECTION("a remap inside a big page is rejected and keeps the page translation") {
        constexpr u64 page = 0x20000;
        constexpr GPUVAddr address = 0x600000;
        Access::Reserve(*device, address, page, false, true);
        handle->align = page;
        params.flags = Devices::MappingFlags::Fixed;
        params.offset = address;
        params.mapping_size = page;
        REQUIRE(map(params) == NvResult::Success);
        params.flags = Devices::MappingFlags::Remap;
        params.buffer_offset = 0x1000;
        params.mapping_size = 0x1000;
        CHECK(map(params) == NvResult::BadValue);
        CHECK(memory->GpuToCpuAddress(address) == handle->d_address);
        CHECK(memory->GpuToCpuAddress(address + 0x1000) == handle->d_address + 0x1000);
        params.buffer_offset = 0;
        params.mapping_size = page;
        CHECK(map(params) == NvResult::Success);
        CHECK(memory->GpuToCpuAddress(address + 0x1000) == handle->d_address + 0x1000);
        CHECK(handle->pins == 2);
    }
    SECTION("a rejected fixed map and remap preserve bookkeeping and the old backing") {
        constexpr GPUVAddr address = 0x600000;
        Access::Reserve(*device, address, 0x4000);
        params.flags = Devices::MappingFlags::Fixed;
        params.offset = address;
        params.buffer_offset = device_limit;
        CHECK(map(params) == NvResult::BadValue);
        CHECK(handle->pins == 1);
        params.flags = Devices::MappingFlags::Remap;
        params.buffer_offset = 0;
        CHECK(map(params) == NvResult::BadValue);
        handle->d_address = device_limit - 0x1000;
        params.flags = Devices::MappingFlags::Fixed;
        REQUIRE(map(params) == NvResult::Success);
        params.flags = Devices::MappingFlags::Remap;
        params.buffer_offset = 0x1000;
        CHECK(map(params) == NvResult::BadValue);
        CHECK(memory->GpuToCpuAddress(address) == device_limit - 0x1000);
        CHECK_FALSE(memory->GpuToCpuAddress(address + 0x1000));
        CHECK(handle->pins == 2);
    }
    SECTION("a remap starting on the final page must fit in the remaining mapping") {
        constexpr GPUVAddr address = 0x600000;
        Access::Reserve(*device, address, 0x4000);
        params.flags = Devices::MappingFlags::Fixed;
        params.offset = address;
        params.buffer_offset = 0x1000;
        params.mapping_size = 0x3000;
        REQUIRE(map(params) == NvResult::Success);
        CHECK(memory->GpuToCpuAddress(address) == handle->d_address + 0x1000);
        params.flags = Devices::MappingFlags::Remap;
        params.buffer_offset = 0x2000;
        params.mapping_size = 0x1000;
        REQUIRE(map(params) == NvResult::Success);
        CHECK(memory->GpuToCpuAddress(address + 0x2000) == handle->d_address + 0x3000);
        params.mapping_size = 0x2000;
        CHECK(map(params) == NvResult::BadValue);
        CHECK_FALSE(memory->GpuToCpuAddress(address + 0x3000));
        CHECK(handle->pins == 2);
    }
    SECTION("a fixed map can use exactly the remainder of its reservation") {
        constexpr GPUVAddr address = 0x600000;
        Access::Reserve(*device, address, 0x3000);
        params.flags = Devices::MappingFlags::Fixed;
        params.offset = address + 0x2000;
        params.mapping_size = 0x2000;
        CHECK(map(params) == NvResult::BadValue);
        CHECK_FALSE(memory->GpuToCpuAddress(params.offset));
        CHECK(handle->pins == 1);
        params.mapping_size = 0x1000;
        REQUIRE(map(params) == NvResult::Success);
        CHECK(memory->GpuToCpuAddress(params.offset) == handle->d_address);
        CHECK_FALSE(memory->GpuToCpuAddress(params.offset + 0x1000));
    }
    SECTION("remapping a valid subrange checks the whole published big page") {
        constexpr u64 page = 0x20000;
        constexpr GPUVAddr address = 0x600000;
        Access::Reserve(*device, address, page, false, true);
        handle->align = page;
        handle->d_address = device_limit - page;
        params.flags = Devices::MappingFlags::Fixed;
        params.offset = address;
        params.mapping_size = page;
        REQUIRE(map(params) == NvResult::Success);
        params.flags = Devices::MappingFlags::Remap;
        REQUIRE(map(params) == NvResult::Success);
        params.buffer_offset = 0x1000;
        params.mapping_size = 0x1000;
        CHECK(map(params) == NvResult::BadValue);
        CHECK(memory->GpuToCpuAddress(address) == device_limit - page);
        CHECK(memory->GpuToCpuAddress(address + 0x1000) == device_limit - page + 0x1000);
        CHECK(handle->pins == 2);
    }
    SECTION("a rejected sparse remap returns its pin and preserves prior PTEs") {
        constexpr GPUVAddr address = 0x600000;
        constexpr u32 page_shift = 17;
        Access::Reserve(*device, address, 1U << page_shift, true);
        REQUIRE(memory->Map(address, 0x20000, 1U << page_shift, Tegra::PTEKind::PITCH, false));
        Access::SparseRemap entry{};
        entry.handle = handle->id;
        entry.as_offset_big_pages = address >> page_shift;
        entry.handle_offset_big_pages = device_limit >> page_shift;
        entry.big_pages = 1;
        std::span<u8> bytes{reinterpret_cast<u8*>(&entry), sizeof(entry)};
        Ioctl command{};
        command.raw = 0xc0144114;
        CHECK(module.Ioctl1(fd, command, bytes, bytes) == NvResult::BadValue);
        CHECK(handle->pins == 1);
        CHECK(memory->GpuToCpuAddress(address) == 0x20000);
        entry.handle = 0;
        CHECK(module.Ioctl1(fd, command, bytes, bytes) == NvResult::Success);
        CHECK_FALSE(memory->GpuToCpuAddress(address));
    }
    SECTION("sparse backing can finish while a mapped ioctl waits for a cache callback") {
        constexpr GPUVAddr sparse = 0x400000;
        constexpr DAddr backing = 0x80000;
        constexpr VAddr guest = 0x200000;
        auto& cpu = process.GetMemory();
        auto& table = process.GetPageTable().GetImpl();
        table.Resize(32, 12);
        cpu.SetCurrentPageTable(process);
        cpu.MapMemoryRegion(table, Common::ProcessAddress{guest}, 0x1000,
                            Common::PhysicalAddress{Core::DramMemoryMap::Base + 0x100000},
                            Common::MemoryPermission::ReadWrite, false);
        Access::RegisterSparse(*device, sparse, backing);
        memory->Map(sparse, backing, 0x1000, Tegra::PTEKind::PITCH, false);
        auto& registry = Devices::Nx2GpuMemoryRegistry::Get();
        registry.AddListener(device.get(), {}, {}, {}, {}, [&](u64 address, u64 cpu_addr, u64) {
            Access::BackSparse(*device, address, cpu_addr);
        });
        REQUIRE(registry.CreateSparse(sparse, 0x1000));
        Tegra::Nx2SetSparseBacking([&](u64, u64, const u8*) {
            registry.BackSparse(sparse, guest, 0x1000);
        });
        SCOPE_EXIT {
            Tegra::Nx2SetSparseBacking({});
            registry.RemoveListener(device.get());
            registry.DestroySparse(sparse, 0x1000);
        };
        Tegra::Nx2AddSparseSpan(sparse, 0x1000);
        recorder.park = true;
        auto entered = recorder.entered.get_future();
        auto ioctl = std::async(std::launch::async, [&] { return map(params); });
        auto release = SCOPE_GUARD {
            recorder.release.set_value();
        };
        REQUIRE(entered.wait_for(std::chrono::seconds{2}) == std::future_status::ready);
        auto writeback = std::async(std::launch::async, [&] {
            const auto mapping = memory->LockMapping(sparse, 0x1000);
            const u32 value = 0x87654321;
            memory->WriteBlockUnsafe(sparse, &value, sizeof(value));
        });
        const auto status = writeback.wait_for(std::chrono::seconds{2});
        recorder.release.set_value();
        release.Cancel();
        writeback.get();
        CHECK(status == std::future_status::ready);
        CHECK(ioctl.get() == NvResult::Success);
        CHECK(cpu.Read32(Common::ProcessAddress{guest}) == 0x87654321);
    }
}

TEST_CASE("VIC accepts the execute register only within the register file", "[vic_methods]") {
    using Tegra::Host1x::Vic;
    ScopedSystemTestContext environment;
    Core::System system;
    system.Initialize();
    auto& kernel = system.Kernel();
    Kernel::KProcess process{kernel};
    Kernel::KAutoObject::Create(&process);
    process.GetPageTable().GetImpl().Resize(32, 12);
    process.GetMemory().SetCurrentPageTable(process);
    kernel.SetApplicationProcess(&process);
    SCOPE_EXIT {
        kernel.SetApplicationProcess(nullptr);
        kernel.UnregisterKernelObject(&process);
    };
    system.InitializeHost1x();
    auto& host = system.Host1x();
    Tegra::GPU gpu{system, false, false};
    ParkedRasterizer recorder{gpu};
    host.gmmu_manager.BindRasterizer(&recorder);
    host.gmmu_manager.Map(0, 0x10000, 0x10000);
    Vic vic{host, 1, 1};
    constexpr u32 execute = static_cast<u32>(Vic::Method::Execute) / sizeof(u32);
    vic.ProcessMethod(execute | (1U << 30), 0);
    CHECK(recorder.flushes == 0);
    vic.ProcessMethod(execute, 0);
    CHECK(recorder.flushes != 0);
}
