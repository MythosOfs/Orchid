#include <algorithm>
#include <atomic>
#include <future>
#include <memory>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/scope_exit.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/device_memory.h"
#include "core/hle/kernel/k_page_table.h"
#include "core/hle/kernel/k_process.h"
#include "core/memory.h"
#include "video_core/control/channel_state.h"
#include "video_core/gpu.h"
#include "video_core/renderer_null/null_rasterizer.h"
#include "video_core/texture_cache/texture_cache.h"

namespace {

struct TestStagingMap {
    std::vector<u8> bytes;
    std::span<u8> mapped_span{};
    size_t offset{0};
};

struct TestRuntime {
    TestStagingMap DownloadStagingBuffer(size_t size, bool deferred = false) {
        TestStagingMap map;
        map.bytes.assign(size, u8{0});
        map.mapped_span = std::span<u8>{map.bytes};
        return map;
    }
    void Finish() {}
    void FlushDeferredClear() {}
};

struct TestImage : VideoCommon::ImageBase {
    explicit TestImage(const VideoCommon::NullImageParams& params) : ImageBase(params) {}
    TestImage(TestRuntime&, const VideoCommon::ImageInfo& info, GPUVAddr gpu_addr, VAddr cpu_addr)
        : ImageBase(info, gpu_addr, cpu_addr) {}
    template <class Copies>
    void DownloadMemory(TestStagingMap& map, const Copies&) {
        std::fill(map.mapped_span.begin(), map.mapped_span.end(), u8{0x5A});
    }
};

struct TestImageView : VideoCommon::ImageViewBase {
    TestImageView(TestRuntime&, const VideoCommon::NullImageViewParams& params)
        : ImageViewBase(params) {}
    template <class Images>
    TestImageView(TestRuntime&, const VideoCommon::ImageViewInfo& info, VideoCommon::ImageId id,
                  VideoCommon::ImageBase& image, Images&)
        : ImageViewBase(info, image.info, id, image.gpu_addr) {}
};

struct TestSampler {
    TestSampler(TestRuntime&, const Tegra::Texture::TSCEntry&) {}
};

struct Policy {
    using Runtime = TestRuntime;
    using Image = TestImage;
    using ImageAlloc = VideoCommon::ImageAllocBase;
    using ImageView = TestImageView;
    using Sampler = TestSampler;
    struct Framebuffer {};
    struct AsyncBuffer {};
    struct BufferType {};
    static constexpr bool ENABLE_VALIDATION = false;
    static constexpr bool FRAMEBUFFER_BLITS = false;
    static constexpr bool HAS_EMULATED_COPIES = false;
    static constexpr bool HAS_DEVICE_MEMORY_INFO = false;
    static constexpr bool IMPLEMENTS_ASYNC_DOWNLOADS = false;
    static constexpr bool HAS_MSAA_DOWNLOADS = false;
};

using Cache = VideoCommon::TextureCache<Policy>;

VideoCommon::ImageInfo MakeImageInfo() {
    VideoCommon::ImageInfo info{};
    info.type = VideoCommon::ImageType::e2D;
    info.format = VideoCore::Surface::PixelFormat::A8B8G8R8_UNORM;
    info.size = {64, 32, 1};
    info.resources = {1, 1};
    info.num_samples = 1;
    return info;
}

struct Fixture {
    Core::System system;
    Core::DeviceMemory physical;
    Tegra::MaxwellDeviceMemoryManager device{physical};
    Tegra::GPU gpu{system, false, false};
    Null::RasterizerNull rasterizer{gpu};
    TestRuntime runtime;
    Tegra::MemoryManager memory{system, device, 32, 1ULL << 31, 16};
    Tegra::MemoryManager other_memory{system, device, 32, 1ULL << 31, 16};
    Cache cache{runtime, device};
    Tegra::Control::ChannelState channel{1};
    Tegra::Control::ChannelState other_channel{2};

    Fixture() {
        memory.BindRasterizer(&rasterizer);
        other_memory.BindRasterizer(&rasterizer);
    }

    void CreateChannels() {
        channel.memory_manager = &memory;
        other_channel.memory_manager = &other_memory;
        channel.Init(system, 0);
        other_channel.Init(system, 0);
        cache.CreateChannel(channel);
        cache.CreateChannel(other_channel);
    }
};

struct LatchingRasterizer : Null::RasterizerNull {
    using RasterizerNull::RasterizerNull;
    void UnmapMemory(DAddr addr, u64 size) override {
        if (hold_first_unmap.exchange(false, std::memory_order_acq_rel)) {
            first_unmap_entered.store(true, std::memory_order_release);
            while (!release_first_unmap.load(std::memory_order_acquire)) {
            }
        }
        cache->UnmapMemory(addr, size);
        ++unmaps;
    }
    void ModifyGPUMemory(size_t as_id, GPUVAddr addr, u64 size) override {
        cache->UnmapGPUMemory(as_id, addr, size);
    }
    Cache* cache{};
    std::atomic<bool> hold_first_unmap{false};
    std::atomic<bool> first_unmap_entered{false};
    std::atomic<bool> release_first_unmap{false};
    std::atomic<int> unmaps{0};
};

}

namespace VideoCommon {

struct TextureCacheTestAccess {
    template <typename F>
    static void ForEachSparseSegment(Cache& cache, Tegra::MemoryManager& memory, ImageBase& image,
                                     F&& visit) {
        cache.gpu_memory = &memory;
        cache.ForEachSparseSegment(image, std::forward<F>(visit));
    }

    static ImageId Register(Cache& cache, const ImageInfo& info, GPUVAddr gpu_addr, DAddr cpu_addr) {
        const ImageId image_id = cache.slot_images.insert(cache.runtime, info, gpu_addr, cpu_addr);
        cache.RegisterImage(image_id);
        return image_id;
    }

    static void Unregister(Cache& cache, ImageId image_id) {
        cache.UnregisterImage(image_id);
    }

    static ImageId RegisterSparse(Cache& cache, const ImageInfo& info, GPUVAddr gpu_addr,
                                  DAddr cpu_addr) {
        const ImageId image_id = cache.slot_images.insert(cache.runtime, info, gpu_addr, cpu_addr);
        cache.slot_images[image_id].flags |= ImageFlagBits::Sparse;
        cache.RegisterImage(image_id);
        return image_id;
    }

    static bool IsFullClear(Cache& cache, ImageId image_id) {
        ImageBase& image = cache.slot_images[image_id];
        const ImageViewInfo info{ImageViewType::e2D, image.info.format};
        return cache.IsFullClear(cache.slot_image_views.insert(cache.runtime, info, image_id, image,
                                                               cache.slot_images));
    }

    static bool HasFlag(Cache& cache, ImageId image_id, ImageFlagBits flag) {
        return True(cache.slot_images[image_id].flags & flag);
    }

    static u64 ModificationTick(Cache& cache, ImageId image_id) {
        return cache.slot_images[image_id].modification_tick;
    }

    static u64 AliasModificationTick(Cache& cache, ImageId image_id) {
        return cache.slot_images[image_id].alias_modification_tick;
    }

    static void SetFlag(Cache& cache, ImageId image_id, ImageFlagBits flag) {
        cache.slot_images[image_id].flags |= flag;
    }

    static void ClearFlag(Cache& cache, ImageId image_id, ImageFlagBits flag) {
        cache.slot_images[image_id].flags &= ~flag;
    }

    static bool WriteBack(Cache& cache, ImageId image_id, const std::vector<u8>& data) {
        const ImageBase& image = cache.slot_images[image_id];
        return cache.WriteBackImage(image, FullDownloadCopies(image.info), data);
    }

    static size_t PagedImages(Cache& cache, size_t address_space_index) {
        size_t count{};
        for (const auto& [page, images] : cache.gpu_page_table_storage[address_space_index * 2]) {
            count += images.size();
        }
        return count;
    }
};

}

TEST_CASE("Sparse texture iteration skips stale translations and visits later segments",
          "[video_core][texture_cache][sparse_segments]") {
    Fixture fixture;
    constexpr GPUVAddr base = 0x200000;
    constexpr size_t page_size = 0x1000;
    constexpr DAddr invalid = DAddr{1} << Tegra::MaxwellDeviceMemoryManager::AS_BITS;
    constexpr DAddr valid = 0x20000;
    fixture.memory.Map(base, invalid, page_size, Tegra::PTEKind::PITCH, false);
    fixture.memory.Map(base + page_size, valid, page_size, Tegra::PTEKind::PITCH, false);

    VideoCommon::ImageBase image{MakeImageInfo(), base, valid};
    REQUIRE(fixture.memory.GetSubmappedRange(base, image.guest_size_bytes).size() == 1);
    REQUIRE_FALSE(fixture.memory.GpuToCpuAddress(base));

    std::vector<GPUVAddr> visited;
    VideoCommon::TextureCacheTestAccess::ForEachSparseSegment(
        fixture.cache, fixture.memory, image,
        [&](GPUVAddr address, DAddr device, size_t size) {
            visited.push_back(address);
            CHECK(device == valid);
            CHECK(size == page_size);
        });
    CHECK(visited == std::vector<GPUVAddr>{base + page_size});
}

TEST_CASE("UnregisterImage clears the page table of the address space the image was registered in",
          "[video_core][texture_cache][address_space]") {
    Fixture fixture;
    fixture.CreateChannels();
    constexpr GPUVAddr gpu_addr = 0x200000;
    constexpr DAddr cpu_addr = 0x20000;

    fixture.cache.BindToChannel(2);
    const auto image_id =
        VideoCommon::TextureCacheTestAccess::Register(fixture.cache, MakeImageInfo(), gpu_addr, cpu_addr);
    REQUIRE(VideoCommon::TextureCacheTestAccess::PagedImages(fixture.cache, 1) == 1);

    fixture.cache.BindToChannel(1);
    VideoCommon::TextureCacheTestAccess::Unregister(fixture.cache, image_id);
    CHECK(VideoCommon::TextureCacheTestAccess::PagedImages(fixture.cache, 0) == 0);
    CHECK(VideoCommon::TextureCacheTestAccess::PagedImages(fixture.cache, 1) == 0);
}

TEST_CASE("WriteBackImage writes through the memory manager of the image's own address space",
          "[video_core][texture_cache][address_space]") {
    const bool old_multi_core = Settings::values.use_multi_core.GetValue();
    SCOPE_EXIT { Settings::values.use_multi_core.SetValue(old_multi_core); };
    Settings::values.use_multi_core.SetValue(false);
    Core::System system;
    system.Initialize();
    Kernel::KProcess process(system.Kernel());
    SCOPE_EXIT { system.Kernel().UnregisterKernelObject(&process); };
    auto& cpu = process.GetMemory();
    auto& table = process.GetPageTable().GetImpl();
    table.Resize(32, 12);
    cpu.SetCurrentPageTable(process);
    constexpr u64 phys = 0x80000, guest = 0x200000, extent = 0x20000;
    constexpr DAddr first_device = 0x100000, second_device = 0x110000;
    system.DeviceMemory().buffer.ClearBackingRegion(phys, extent, 0);
    cpu.MapMemoryRegion(table, Common::ProcessAddress{guest}, extent,
                        Common::PhysicalAddress{Core::DramMemoryMap::Base + phys},
                        Common::MemoryPermission::ReadWrite, false);
    Tegra::MaxwellDeviceMemoryManager device(system.DeviceMemory());
    const auto asid = device.RegisterProcess(&cpu);
    device.Map(first_device, guest, 0x10000, asid);
    device.Map(second_device, guest + 0x10000, 0x10000, asid);
    Tegra::GPU gpu{system, false, false};
    Null::RasterizerNull rasterizer{gpu};
    TestRuntime runtime;
    Cache cache{runtime, device};

    const auto first = std::make_shared<Tegra::MemoryManager>(system, device);
    auto second = std::make_shared<Tegra::MemoryManager>(system, device);
    first->BindRasterizer(&rasterizer);
    second->BindRasterizer(&rasterizer);
    constexpr GPUVAddr gpu_addr = 0x400000;
    first->Map(gpu_addr, first_device, 0x10000, Tegra::PTEKind::PITCH, false);
    second->Map(gpu_addr, second_device, 0x10000, Tegra::PTEKind::PITCH, false);
    Tegra::Control::ChannelState first_channel{1};
    Tegra::Control::ChannelState second_channel{2};
    first_channel.memory_manager = first.get();
    second_channel.memory_manager = second.get();
    first_channel.Init(system, 0);
    second_channel.Init(system, 0);
    cache.CreateChannel(first_channel);
    cache.CreateChannel(second_channel);

    cache.BindToChannel(2);
    const auto image_id = VideoCommon::TextureCacheTestAccess::Register(
        cache, MakeImageInfo(), gpu_addr, second_device);
    cache.BindToChannel(1);

    const auto data_of = [](u8 value) { return std::vector<u8>(64 * 32 * 4, value); };
    const auto contains = [&](DAddr address, u8 value) {
        std::vector<u8> bytes(64 * 32 * 4);
        device.ReadBlockUnsafe(address, bytes.data(), bytes.size());
        return std::ranges::find(bytes, value) != bytes.end();
    };
    CHECK(VideoCommon::TextureCacheTestAccess::WriteBack(cache, image_id, data_of(0xAB)));
    CHECK(contains(second_device, 0xAB));
    CHECK_FALSE(contains(first_device, 0xAB));

    SECTION("a direct remap can publish PTEs while the cache callback waits") {
        struct ParkedModify : Null::RasterizerNull {
            using RasterizerNull::RasterizerNull;
            void ModifyGPUMemory(size_t, GPUVAddr, u64) override {
                entered.set_value();
                release.get_future().wait();
            }
            std::promise<void> entered;
            std::promise<void> release;
        } parked{gpu};
        second->BindRasterizer(&parked);
        auto entered = parked.entered.get_future();
        std::jthread writer([&] {
            second->Map(gpu_addr + 0x1000, first_device, 0x1000, Tegra::PTEKind::PITCH, false);
        });
        SCOPE_EXIT { parked.release.set_value(); };
        REQUIRE(entered.wait_for(std::chrono::seconds{2}) == std::future_status::ready);
        const auto sentinel = data_of(0x7E);
        device.WriteBlockUnsafe(first_device, sentinel.data(), sentinel.size());
        CHECK_FALSE(VideoCommon::TextureCacheTestAccess::WriteBack(cache, image_id, data_of(0xDC)));
        std::vector<u8> actual(sentinel.size());
        device.ReadBlockUnsafe(first_device, actual.data(), actual.size());
        CHECK(actual == sentinel);
    }

    SECTION("sparse writeback checks the registered position of each device run") {
        second->Unmap(gpu_addr, 0x10000);
        second->Map(gpu_addr + 0x1000, second_device, 0x1000, Tegra::PTEKind::PITCH, false);
        cache.BindToChannel(2);
        const auto sparse = VideoCommon::TextureCacheTestAccess::RegisterSparse(
            cache, MakeImageInfo(), gpu_addr, second_device);
        REQUIRE(VideoCommon::TextureCacheTestAccess::WriteBack(cache, sparse, data_of(0x7A)));
        CHECK(contains(second_device, 0x7A));
        second->Unmap(gpu_addr + 0x1000, 0x1000);
        second->Map(gpu_addr, second_device, 0x1000, Tegra::PTEKind::PITCH, false);
        CHECK_FALSE(VideoCommon::TextureCacheTestAccess::WriteBack(cache, sparse, data_of(0xEF)));
        CHECK_FALSE(contains(second_device, 0xEF));
    }

    SECTION("an image on two separate device pages writes back both pages") {
        second->Unmap(gpu_addr, 0x10000);
        second->Map(gpu_addr, second_device, 0x1000, Tegra::PTEKind::PITCH, false);
        second->Map(gpu_addr + 0x1000, first_device + 0x4000, 0x1000, Tegra::PTEKind::PITCH,
                    false);
        cache.BindToChannel(2);
        const auto split = VideoCommon::TextureCacheTestAccess::Register(
            cache, MakeImageInfo(), gpu_addr, second_device);
        REQUIRE(VideoCommon::TextureCacheTestAccess::WriteBack(cache, split, data_of(0x5D)));
        CHECK(contains(second_device, 0x5D));
        CHECK(contains(first_device + 0x4000, 0x5D));
    }

    SECTION("another address space can write back the same complete backing") {
        second.reset();
        CHECK_FALSE(VideoCommon::TextureCacheTestAccess::WriteBack(cache, image_id, data_of(0xEF)));
        CHECK_FALSE(contains(second_device, 0xEF));
        CHECK_FALSE(contains(first_device, 0xEF));

        first->Unmap(gpu_addr, 0x10000);
        first->Map(gpu_addr, second_device, 0x10000, Tegra::PTEKind::PITCH, false);
        CHECK(VideoCommon::TextureCacheTestAccess::WriteBack(cache, image_id, data_of(0xCD)));
        CHECK(contains(second_device, 0xCD));
        CHECK_FALSE(contains(first_device, 0xCD));
    }
}

TEST_CASE("IsFullClear needs the render area to reach the whole image",
          "[video_core][texture_cache][clear]") {
    Fixture fixture;
    fixture.CreateChannels();
    fixture.cache.BindToChannel(1);
    const auto image_id = VideoCommon::TextureCacheTestAccess::Register(
        fixture.cache, MakeImageInfo(), 0x200000, 0x20000);
    auto& regs = fixture.channel.payload->maxwell_3d.regs;
    regs.clear_control.use_scissor.Assign(0);
    regs.surface_clip.width.Assign(64);
    regs.surface_clip.height.Assign(32);
    CHECK(VideoCommon::TextureCacheTestAccess::IsFullClear(fixture.cache, image_id));

    regs.surface_clip.width.Assign(32);
    regs.surface_clip.height.Assign(16);
    CHECK_FALSE(VideoCommon::TextureCacheTestAccess::IsFullClear(fixture.cache, image_id));
    regs.surface_clip.width.Assign(32);
    regs.surface_clip.height.Assign(32);
    CHECK_FALSE(VideoCommon::TextureCacheTestAccess::IsFullClear(fixture.cache, image_id));
    regs.surface_clip.width.Assign(64);
    regs.surface_clip.height.Assign(16);
    CHECK_FALSE(VideoCommon::TextureCacheTestAccess::IsFullClear(fixture.cache, image_id));
}

TEST_CASE("TextureCache: WriteDmaCopy marks destination images the copy actually covers",
          "[video_core][texture_cache][dma_copy]") {
    using Access = VideoCommon::TextureCacheTestAccess;
    using VideoCommon::ImageFlagBits;
    Fixture f;
    f.CreateChannels();
    f.cache.BindToChannel(1);
    constexpr GPUVAddr src_gpu = 0x400000, dst_gpu = 0x500000;
    constexpr DAddr src_dev = 0x100000, dst_dev = 0x200000;
    constexpr u64 extent = 0x10000;
    f.memory.Map(src_gpu, src_dev, extent, Tegra::PTEKind::PITCH, false);
    f.memory.Map(dst_gpu, dst_dev, extent, Tegra::PTEKind::PITCH, false);

    const auto make_dest_image = [&] {
        const auto id = Access::Register(f.cache, MakeImageInfo(), dst_gpu, dst_dev);
        Access::ClearFlag(f.cache, id, ImageFlagBits::CpuModified);
        return id;
    };
    const auto written = std::vector<std::pair<DAddr, size_t>>{{dst_dev, 0x8000}};

    SECTION("a plain copy marks the destination image CPU-modified") {
        const auto dest_image = make_dest_image();
        f.cache.WriteDmaCopy(src_gpu, dst_gpu, 0x8000, f.memory.GetSubmappedCopyPieces(src_gpu, dst_gpu, 0x8000), {});
        CHECK(Access::HasFlag(f.cache, dest_image, ImageFlagBits::CpuModified));
    }
    SECTION("an unmapped destination leaves images alone") {
        const auto dest_image = make_dest_image();
        f.cache.WriteDmaCopy(src_gpu, 0x600000, 0x8000, f.memory.GetSubmappedCopyPieces(src_gpu, 0x600000, 0x8000), {});
        CHECK_FALSE(Access::HasFlag(f.cache, dest_image, ImageFlagBits::CpuModified));
        f.cache.WriteDmaCopy(0x600000, dst_gpu, 0x8000, f.memory.GetSubmappedCopyPieces(0x600000, dst_gpu, 0x8000), {});
        CHECK(Access::HasFlag(f.cache, dest_image, ImageFlagBits::CpuModified));
    }
    SECTION("buffer-cache GPU writes over the destination stay unheld") {
        const auto dest_image = make_dest_image();
        f.cache.WriteDmaCopy(src_gpu, dst_gpu, 0x8000, f.memory.GetSubmappedCopyPieces(src_gpu, dst_gpu, 0x8000), written);
        CHECK_FALSE(Access::HasFlag(f.cache, dest_image, ImageFlagBits::CpuModified));
    }
    SECTION("GPU-written source bytes mapped into the copy stay unheld") {
        const auto dest_image = make_dest_image();
        const auto src_image = Access::Register(f.cache, MakeImageInfo(), src_gpu, src_dev);
        Access::SetFlag(f.cache, src_image, ImageFlagBits::GpuModified);
        f.cache.WriteDmaCopy(src_gpu, dst_gpu, 0x8000, f.memory.GetSubmappedCopyPieces(src_gpu, dst_gpu, 0x8000), {});
        CHECK_FALSE(Access::HasFlag(f.cache, dest_image, ImageFlagBits::CpuModified));
    }
    SECTION("GPU contents outside the copy keep the image unmarked") {
        const auto big_image = make_dest_image();
        Access::SetFlag(f.cache, big_image, ImageFlagBits::GpuModified);
        f.cache.WriteDmaCopy(src_gpu, dst_gpu, 0x1000, f.memory.GetSubmappedCopyPieces(src_gpu, dst_gpu, 0x1000), {});
        CHECK_FALSE(Access::HasFlag(f.cache, big_image, ImageFlagBits::CpuModified));
        f.cache.WriteDmaCopy(src_gpu, dst_gpu, 0x8000, f.memory.GetSubmappedCopyPieces(src_gpu, dst_gpu, 0x8000), {});
        CHECK(Access::HasFlag(f.cache, big_image, ImageFlagBits::CpuModified));
    }
}

TEST_CASE("TextureCache: WriteDmaCopy uses the pieces the copy resolved, not a later remap",
          "[video_core][texture_cache][dma_copy]") {
    using Access = VideoCommon::TextureCacheTestAccess;
    using VideoCommon::ImageFlagBits;
    Fixture f;
    f.CreateChannels();
    f.cache.BindToChannel(1);
    constexpr GPUVAddr src_gpu = 0x400000, dst_gpu = 0x500000;
    constexpr DAddr src_dev = 0x100000, dst_dev = 0x200000, remapped_dev = 0x300000;
    constexpr u64 extent = 0x8000;
    f.memory.Map(src_gpu, src_dev, extent, Tegra::PTEKind::PITCH, false);
    f.memory.Map(dst_gpu, dst_dev, extent, Tegra::PTEKind::PITCH, false);

    const auto dest_image = Access::Register(f.cache, MakeImageInfo(), dst_gpu, dst_dev);
    Access::ClearFlag(f.cache, dest_image, ImageFlagBits::CpuModified);
    const auto remap_image = Access::Register(f.cache, MakeImageInfo(), dst_gpu, remapped_dev);
    Access::ClearFlag(f.cache, remap_image, ImageFlagBits::CpuModified);

    const auto pieces = f.memory.GetSubmappedCopyPieces(src_gpu, dst_gpu, extent);
    f.memory.Map(dst_gpu, remapped_dev, extent, Tegra::PTEKind::PITCH, false);

    f.cache.WriteDmaCopy(src_gpu, dst_gpu, extent, pieces, {});
    CHECK(Access::HasFlag(f.cache, dest_image, ImageFlagBits::CpuModified));
    CHECK_FALSE(Access::HasFlag(f.cache, remap_image, ImageFlagBits::CpuModified));
}

TEST_CASE("TextureCache: WriteDmaCopy clips to real mapped segments on both sides",
          "[video_core][texture_cache][dma_copy]") {
    using Access = VideoCommon::TextureCacheTestAccess;
    using VideoCommon::ImageFlagBits;
    Fixture f;
    f.CreateChannels();
    f.cache.BindToChannel(1);
    constexpr GPUVAddr src_gpu = 0x400000, dst_gpu = 0x600000, straddler_gpu = 0x700000;
    constexpr DAddr src_dev = 0x100000, dst_dev = 0x300000, straddler_dev = 0x35F800;
    constexpr u64 page = 0x1000, extent = 0x5000;
    f.memory.Map(src_gpu, src_dev, page, Tegra::PTEKind::PITCH, false);
    f.memory.Map(src_gpu + page, src_dev + 0x40000, page, Tegra::PTEKind::PITCH, false);
    f.memory.Map(src_gpu + 2 * page, src_dev + 0x60000, 2 * page, Tegra::PTEKind::PITCH,
                 false);
    f.memory.Map(dst_gpu, dst_dev, 2 * page, Tegra::PTEKind::PITCH, false);
    f.memory.Map(dst_gpu + 2 * page, dst_dev + 0x50000, 2 * page, Tegra::PTEKind::PITCH,
                 false);
    f.memory.Map(dst_gpu + 4 * page, dst_dev + 0x60000, page, Tegra::PTEKind::PITCH,
                 false);
    f.memory.Map(straddler_gpu, straddler_dev, page, Tegra::PTEKind::PITCH, false);

    const auto src_image = Access::Register(f.cache, MakeImageInfo(), src_gpu, src_dev);
    Access::SetFlag(f.cache, src_image, ImageFlagBits::GpuModified);
    Access::ClearFlag(f.cache, src_image, ImageFlagBits::CpuModified);
    const auto src_second = Access::Register(f.cache, MakeImageInfo(), src_gpu + 2 * page,
                                             src_dev + 0x60000);
    Access::SetFlag(f.cache, src_second, ImageFlagBits::GpuModified);
    Access::ClearFlag(f.cache, src_second, ImageFlagBits::CpuModified);
    const auto dst_written = Access::Register(f.cache, MakeImageInfo(), dst_gpu, dst_dev);
    Access::SetFlag(f.cache, dst_written, ImageFlagBits::GpuModified);
    Access::ClearFlag(f.cache, dst_written, ImageFlagBits::CpuModified);
    const auto dst_plain = Access::Register(f.cache, MakeImageInfo(), dst_gpu + 2 * page,
                                            dst_dev + 0x50000);
    Access::ClearFlag(f.cache, dst_plain, ImageFlagBits::CpuModified);
    const auto dst_straddler = Access::Register(f.cache, MakeImageInfo(), straddler_gpu,
                                              straddler_dev);
    Access::ClearFlag(f.cache, dst_straddler, ImageFlagBits::CpuModified);

    f.cache.WriteDmaCopy(src_gpu, dst_gpu, extent, f.memory.GetSubmappedCopyPieces(src_gpu, dst_gpu, extent), {});

    CHECK(Access::HasFlag(f.cache, src_image, ImageFlagBits::GpuModified));
    CHECK(Access::HasFlag(f.cache, dst_written, ImageFlagBits::GpuModified));
    CHECK_FALSE(Access::HasFlag(f.cache, dst_written, ImageFlagBits::CpuModified));
    CHECK_FALSE(Access::HasFlag(f.cache, dst_plain, ImageFlagBits::GpuModified));
    CHECK_FALSE(Access::HasFlag(f.cache, dst_plain, ImageFlagBits::CpuModified));
    CHECK_FALSE(Access::HasFlag(f.cache, dst_straddler, ImageFlagBits::GpuModified));
    CHECK(Access::HasFlag(f.cache, dst_straddler, ImageFlagBits::CpuModified));
}

TEST_CASE("TextureCache: WriteDmaCopy ignores disjoint pieces when remapping unheld ranges",
          "[video_core][texture_cache][dma_copy]") {
    using Access = VideoCommon::TextureCacheTestAccess;
    using VideoCommon::ImageFlagBits;
    Fixture f;
    f.CreateChannels();
    f.cache.BindToChannel(1);
    constexpr GPUVAddr src_gpu = 0x400000, dst_gpu = 0x600000, wide_gpu = 0x700000;
    constexpr u64 page = 0x1000, extent = 0x3000;
    f.memory.Map(src_gpu + 2 * page, 0x100000, page, Tegra::PTEKind::PITCH, false);
    f.memory.Map(dst_gpu, 0x300000, page, Tegra::PTEKind::PITCH, false);
    f.memory.Map(dst_gpu + page, 0x400000, page, Tegra::PTEKind::PITCH, false);
    f.memory.Map(dst_gpu + 2 * page, 0x460000, page, Tegra::PTEKind::PITCH, false);
    f.memory.Map(wide_gpu, 0x300000, 4 * page, Tegra::PTEKind::PITCH, false);

    const auto src_image = Access::Register(f.cache, MakeImageInfo(), src_gpu + 2 * page,
                                            0x100000);
    Access::SetFlag(f.cache, src_image, ImageFlagBits::GpuModified);
    Access::ClearFlag(f.cache, src_image, ImageFlagBits::CpuModified);
    auto wide_info = MakeImageInfo();
    wide_info.size = {128, 32, 1};
    const auto wide = Access::Register(f.cache, wide_info, wide_gpu, 0x300000);
    Access::ClearFlag(f.cache, wide, ImageFlagBits::CpuModified);

    f.cache.WriteDmaCopy(src_gpu, dst_gpu, extent, f.memory.GetSubmappedCopyPieces(src_gpu, dst_gpu, extent), {});

    CHECK(Access::HasFlag(f.cache, wide, ImageFlagBits::CpuModified));
    CHECK_FALSE(Access::HasFlag(f.cache, wide, ImageFlagBits::GpuModified));
}

TEST_CASE("TextureCache: WriteDmaCopy remaps unheld ranges by piece offset",
          "[video_core][texture_cache][dma_copy]") {
    using Access = VideoCommon::TextureCacheTestAccess;
    using VideoCommon::ImageFlagBits;
    Fixture f;
    f.CreateChannels();
    f.cache.BindToChannel(1);
    constexpr GPUVAddr src_gpu = 0x400000, dst_gpu = 0x600000;
    constexpr u64 page = 0x1000, extent = 0x4000;
    f.memory.Map(src_gpu, 0x100000, extent, Tegra::PTEKind::PITCH, false);
    f.memory.Map(dst_gpu, 0x300000, extent, Tegra::PTEKind::PITCH, false);

    const auto src_image = Access::Register(f.cache, MakeImageInfo(), src_gpu + page,
                                            0x101000);
    Access::SetFlag(f.cache, src_image, ImageFlagBits::GpuModified);
    Access::ClearFlag(f.cache, src_image, ImageFlagBits::CpuModified);
    const auto dst_image = Access::Register(f.cache, MakeImageInfo(), dst_gpu + page,
                                            0x301000);
    Access::ClearFlag(f.cache, dst_image, ImageFlagBits::CpuModified);
    const auto dst_tail = Access::Register(f.cache, MakeImageInfo(), dst_gpu + 3 * page,
                                           0x303000);
    Access::ClearFlag(f.cache, dst_tail, ImageFlagBits::CpuModified);

    f.cache.WriteDmaCopy(src_gpu, dst_gpu, extent, f.memory.GetSubmappedCopyPieces(src_gpu, dst_gpu, extent), {});

    CHECK_FALSE(Access::HasFlag(f.cache, dst_image, ImageFlagBits::GpuModified));
    CHECK_FALSE(Access::HasFlag(f.cache, dst_image, ImageFlagBits::CpuModified));
    CHECK_FALSE(Access::HasFlag(f.cache, dst_tail, ImageFlagBits::GpuModified));
    CHECK(Access::HasFlag(f.cache, dst_tail, ImageFlagBits::CpuModified));
}

TEST_CASE("TextureCache: WriteDmaCopy keeps GPU-current bytes outside a partial copy",
          "[video_core][texture_cache][dma_copy]") {
    using Access = VideoCommon::TextureCacheTestAccess;
    using VideoCommon::ImageFlagBits;
    Fixture f;
    f.CreateChannels();
    f.cache.BindToChannel(1);
    constexpr GPUVAddr src_gpu = 0x400000, dst_gpu = 0x600000;
    constexpr DAddr src_dev = 0x100000, dst_dev = 0x300000;
    constexpr u64 extent = 0x8000;
    f.memory.Map(src_gpu, src_dev, extent, Tegra::PTEKind::PITCH, false);
    f.memory.Map(dst_gpu, dst_dev, extent, Tegra::PTEKind::PITCH, false);

    const auto dst_image = Access::Register(f.cache, MakeImageInfo(), dst_gpu, dst_dev);
    Access::SetFlag(f.cache, dst_image, ImageFlagBits::GpuModified);
    Access::ClearFlag(f.cache, dst_image, ImageFlagBits::CpuModified);

    SECTION("a partial copy keeps the GPU-current image unmarked") {
        f.cache.WriteDmaCopy(src_gpu, dst_gpu, 0x1000, f.memory.GetSubmappedCopyPieces(src_gpu, dst_gpu, 0x1000), {});
        CHECK(Access::HasFlag(f.cache, dst_image, ImageFlagBits::GpuModified));
        CHECK_FALSE(Access::HasFlag(f.cache, dst_image, ImageFlagBits::CpuModified));
    }
    SECTION("a fully covering copy marks the image CPU-modified") {
        f.cache.WriteDmaCopy(src_gpu, dst_gpu, extent, f.memory.GetSubmappedCopyPieces(src_gpu, dst_gpu, extent), {});
        CHECK(Access::HasFlag(f.cache, dst_image, ImageFlagBits::CpuModified));
    }
    SECTION("an unmapped destination rejects without touching images") {
        f.cache.WriteDmaCopy(src_gpu, 0x800000, extent, f.memory.GetSubmappedCopyPieces(src_gpu, 0x800000, extent), {});
        CHECK(Access::HasFlag(f.cache, dst_image, ImageFlagBits::GpuModified));
        CHECK_FALSE(Access::HasFlag(f.cache, dst_image, ImageFlagBits::CpuModified));
    }
}

TEST_CASE("TextureCache: WriteDmaCopy tracks GPU-current sources across aliased GPU views",
          "[video_core][texture_cache][dma_copy]") {
    using Access = VideoCommon::TextureCacheTestAccess;
    using VideoCommon::ImageFlagBits;
    Fixture f;
    f.CreateChannels();
    f.cache.BindToChannel(1);
    constexpr GPUVAddr src_gpu_alias = 0x800000, dst_gpu = 0x500000, img_gpu = 0x400000;
    constexpr DAddr src_dev = 0x100000, dst_dev = 0x200000;
    constexpr u64 extent = 0x2000;
    f.memory.Map(img_gpu, src_dev, extent, Tegra::PTEKind::PITCH, false);
    f.memory.Map(src_gpu_alias, src_dev, extent, Tegra::PTEKind::PITCH, false);
    f.memory.Map(dst_gpu, dst_dev, extent, Tegra::PTEKind::PITCH, false);

    const auto src_image = Access::Register(f.cache, MakeImageInfo(), img_gpu, src_dev);
    Access::SetFlag(f.cache, src_image, ImageFlagBits::GpuModified);
    Access::ClearFlag(f.cache, src_image, ImageFlagBits::CpuModified);
    const auto dst_image = Access::Register(f.cache, MakeImageInfo(), dst_gpu, dst_dev);
    Access::ClearFlag(f.cache, dst_image, ImageFlagBits::CpuModified);

    f.cache.WriteDmaCopy(src_gpu_alias, dst_gpu, extent,
                         f.memory.GetSubmappedCopyPieces(src_gpu_alias, dst_gpu, extent), {});

    CHECK_FALSE(Access::HasFlag(f.cache, dst_image, ImageFlagBits::GpuModified));
    CHECK_FALSE(Access::HasFlag(f.cache, dst_image, ImageFlagBits::CpuModified));
}

TEST_CASE("TextureCache: WriteDmaCopy checks physical coverage, not the GPU window",
          "[video_core][texture_cache][dma_copy]") {
    using Access = VideoCommon::TextureCacheTestAccess;
    using VideoCommon::ImageFlagBits;
    Fixture f;
    f.CreateChannels();
    f.cache.BindToChannel(1);
    constexpr GPUVAddr src_gpu = 0x400000, dst_gpu = 0x500000;
    constexpr DAddr src_dev = 0x100000, dst_dev = 0x300000, remapped_dev = 0x400000;
    constexpr u64 page = 0x1000, extent = 0x2000;
    f.memory.Map(src_gpu, src_dev, extent, Tegra::PTEKind::PITCH, false);
    f.memory.Map(dst_gpu, dst_dev, page, Tegra::PTEKind::PITCH, false);
    f.memory.Map(dst_gpu + page, dst_dev + page, page, Tegra::PTEKind::PITCH, false);

    const auto dst_image = Access::Register(f.cache, MakeImageInfo(), dst_gpu, dst_dev);
    Access::SetFlag(f.cache, dst_image, ImageFlagBits::GpuModified);
    Access::ClearFlag(f.cache, dst_image, ImageFlagBits::CpuModified);

    f.memory.Map(dst_gpu + page, remapped_dev, page, Tegra::PTEKind::PITCH, false);
    f.cache.WriteDmaCopy(src_gpu, dst_gpu, extent,
                         f.memory.GetSubmappedCopyPieces(src_gpu, dst_gpu, extent), {});

    CHECK(Access::HasFlag(f.cache, dst_image, ImageFlagBits::GpuModified));
    CHECK_FALSE(Access::HasFlag(f.cache, dst_image, ImageFlagBits::CpuModified));
}

TEST_CASE("TextureCache: WriteDmaCopy needs every registered sparse view covered",
          "[video_core][texture_cache][dma_copy]") {
    using Access = VideoCommon::TextureCacheTestAccess;
    using VideoCommon::ImageFlagBits;
    Fixture f;
    f.CreateChannels();
    f.cache.BindToChannel(1);
    constexpr GPUVAddr src_gpu = 0x400000, dst_gpu = 0x600000;
    constexpr DAddr src_dev = 0x100000, dev_a = 0x310000, dev_b = 0x320000, dev_c = 0x400000;
    constexpr u64 page = 0x1000, extent = 0x2000;
    f.memory.Map(src_gpu, src_dev, extent, Tegra::PTEKind::PITCH, false);
    f.memory.Map(dst_gpu, dev_a, page, Tegra::PTEKind::PITCH, false);
    f.memory.Map(dst_gpu + page, dev_b, page, Tegra::PTEKind::PITCH, false);

    const auto dst_image = Access::RegisterSparse(f.cache, MakeImageInfo(), dst_gpu, dev_a);
    Access::SetFlag(f.cache, dst_image, ImageFlagBits::GpuModified);
    Access::ClearFlag(f.cache, dst_image, ImageFlagBits::CpuModified);

    f.memory.Map(dst_gpu + page, dev_c, page, Tegra::PTEKind::PITCH, false);
    f.cache.WriteDmaCopy(src_gpu, dst_gpu, extent,
                         f.memory.GetSubmappedCopyPieces(src_gpu, dst_gpu, extent), {});
    CHECK(Access::HasFlag(f.cache, dst_image, ImageFlagBits::GpuModified));
    CHECK_FALSE(Access::HasFlag(f.cache, dst_image, ImageFlagBits::CpuModified));

    f.memory.Map(dst_gpu + page, dev_b, page, Tegra::PTEKind::PITCH, false);
    f.cache.WriteDmaCopy(src_gpu, dst_gpu, extent,
                         f.memory.GetSubmappedCopyPieces(src_gpu, dst_gpu, extent), {});
    CHECK(Access::HasFlag(f.cache, dst_image, ImageFlagBits::CpuModified));
}

TEST_CASE("TextureCache: WriteDmaCopy leaves unheld images' authority and tick untouched",
          "[video_core][texture_cache][dma_copy]") {
    using Access = VideoCommon::TextureCacheTestAccess;
    using VideoCommon::ImageFlagBits;
    Fixture f;
    f.CreateChannels();
    f.cache.BindToChannel(1);
    constexpr GPUVAddr src_gpu = 0x400000, dst_gpu = 0x600000;
    constexpr DAddr src_dev = 0x100000, dst_dev = 0x300000;
    constexpr u64 page = 0x1000, extent = 0x4000;
    f.memory.Map(src_gpu, src_dev, extent, Tegra::PTEKind::PITCH, false);
    f.memory.Map(dst_gpu, dst_dev, extent, Tegra::PTEKind::PITCH, false);

    const auto dirty = Access::Register(f.cache, MakeImageInfo(), dst_gpu + page, dst_dev + page);
    Access::SetFlag(f.cache, dirty, ImageFlagBits::GpuModified);
    Access::ClearFlag(f.cache, dirty, ImageFlagBits::CpuModified);
    const auto clean = Access::Register(f.cache, MakeImageInfo(), dst_gpu + 3 * page,
                                        dst_dev + 3 * page);
    Access::ClearFlag(f.cache, clean, ImageFlagBits::CpuModified);
    const u64 dirty_tick = Access::ModificationTick(f.cache, dirty);
    const u64 dirty_alias_tick = Access::AliasModificationTick(f.cache, dirty);
    const u64 clean_tick = Access::ModificationTick(f.cache, clean);
    const u64 clean_alias_tick = Access::AliasModificationTick(f.cache, clean);

    const std::array<std::pair<DAddr, size_t>, 2> written{
        {{dst_dev + page, page}, {dst_dev + 3 * page, page}}};
    f.cache.WriteDmaCopy(src_gpu, dst_gpu, extent,
                         f.memory.GetSubmappedCopyPieces(src_gpu, dst_gpu, extent), written);

    CHECK(Access::HasFlag(f.cache, dirty, ImageFlagBits::GpuModified));
    CHECK_FALSE(Access::HasFlag(f.cache, dirty, ImageFlagBits::CpuModified));
    CHECK(Access::ModificationTick(f.cache, dirty) == dirty_tick);
    CHECK(Access::AliasModificationTick(f.cache, dirty) == dirty_alias_tick);
    CHECK_FALSE(Access::HasFlag(f.cache, clean, ImageFlagBits::GpuModified));
    CHECK_FALSE(Access::HasFlag(f.cache, clean, ImageFlagBits::CpuModified));
    CHECK(Access::ModificationTick(f.cache, clean) == clean_tick);
    CHECK(Access::AliasModificationTick(f.cache, clean) == clean_alias_tick);
}

TEST_CASE("TextureCache: a blocked unmap notification cannot reach images of a later mapping",
          "[video_core][texture_cache][address_space]") {
    using Access = VideoCommon::TextureCacheTestAccess;
    using VideoCommon::ImageFlagBits;
    Fixture fixture;
    LatchingRasterizer latching{fixture.gpu};
    latching.cache = &fixture.cache;
    fixture.memory.BindRasterizer(&latching);
    fixture.CreateChannels();
    fixture.cache.BindToChannel(1);
    constexpr GPUVAddr va_a = 0x400000, va_b = 0x600000;
    constexpr DAddr dev_a = 0x20000;
    constexpr u64 extent = 0x10000;

    for (const DAddr dev_b : {dev_a, DAddr{0x40000}}) {
        fixture.memory.Map(va_a, dev_a, extent, Tegra::PTEKind::PITCH, false);
        const auto image_a = Access::Register(fixture.cache, MakeImageInfo(), va_a, dev_a);
        Access::SetFlag(fixture.cache, image_a, ImageFlagBits::GpuModified);
        REQUIRE(Access::PagedImages(fixture.cache, 0) == 1);

        latching.first_unmap_entered.store(false, std::memory_order_release);
        latching.release_first_unmap.store(false, std::memory_order_release);
        latching.hold_first_unmap.store(true, std::memory_order_release);
        std::thread unmapper([&] {
            fixture.memory.Unmap(va_a, extent);
        });
        while (!latching.first_unmap_entered.load(std::memory_order_acquire)) {
        }
        CHECK_FALSE(fixture.memory.GpuToCpuAddress(va_a).has_value());
        CHECK(Access::PagedImages(fixture.cache, 0) == 1);

        std::atomic<bool> map_done{false};
        std::thread remapper([&] {
            fixture.memory.Map(va_b, dev_b, extent, Tegra::PTEKind::PITCH, false);
            map_done.store(true, std::memory_order_release);
        });
        for (int spin = 0; spin < 200; ++spin) {
            std::this_thread::yield();
        }
        CHECK_FALSE(map_done.load(std::memory_order_acquire));

        latching.release_first_unmap.store(true, std::memory_order_release);
        unmapper.join();
        remapper.join();
        CHECK(map_done.load(std::memory_order_acquire));
        CHECK(latching.unmaps.load() == 1);
        CHECK(Access::PagedImages(fixture.cache, 0) == 0);

        const auto image_b = Access::Register(fixture.cache, MakeImageInfo(), va_b, dev_b);
        Access::SetFlag(fixture.cache, image_b, ImageFlagBits::GpuModified);
        CHECK(Access::PagedImages(fixture.cache, 0) == 1);
        CHECK(Access::HasFlag(fixture.cache, image_b, ImageFlagBits::GpuModified));
        CHECK(fixture.memory.GpuToCpuAddress(va_b) == dev_b);

        fixture.memory.Unmap(va_b, extent);
        latching.unmaps.store(0);
    }
}
