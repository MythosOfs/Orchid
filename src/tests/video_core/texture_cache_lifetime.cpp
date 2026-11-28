#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <functional>
#include <future>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <fmt/format.h>

#include "common/page_table.h"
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
#include "video_core/texture_cache/util.h"

namespace {

struct TestStagingMap {
    std::vector<u8> bytes;
    std::span<u8> mapped_span{};
    size_t offset{0};
};

struct PageOrigin {
    bool known{};
    u32 device_page{};
    int gpu_value{-1};
    u32 moves{};
};

struct TestImage;

struct ContentObserver {
    virtual void Uploaded(TestImage& image) = 0;
    virtual void Copied() = 0;
};

ContentObserver* content_observer{};

struct TestImage : VideoCommon::ImageBase {
    explicit TestImage(const VideoCommon::NullImageParams& params) : ImageBase(params) {}
    TestImage(auto&, const VideoCommon::ImageInfo& info, GPUVAddr gpu_addr, VAddr cpu_addr)
        : ImageBase(info, gpu_addr, cpu_addr) {}
    template <class Copies>
    void DownloadMemory(TestStagingMap& map, const Copies&) {
        const auto destination = map.mapped_span.subspan(map.offset);
        if (content.empty()) {
            std::fill(destination.begin(), destination.end(), u8{0x5A});
            return;
        }
        std::copy_n(content.begin(), std::min(content.size(), destination.size()),
                    destination.begin());
    }
    template <class Copies>
    void UploadMemory(TestStagingMap& map, const Copies&) {
        content.assign(map.mapped_span.begin(), map.mapped_span.end());
        if (content_observer) {
            content_observer->Uploaded(*this);
        }
    }
    bool ScaleUp(bool = false) {
        return false;
    }
    bool ScaleDown(bool = false) {
        return false;
    }
    std::vector<u8> content;
    std::vector<PageOrigin> origins;
    u64 allocation_tick{};
};

struct TestRuntime {
    TestStagingMap DownloadStagingBuffer(size_t size, bool deferred = false) {
        TestStagingMap map;
        map.bytes.assign(size, u8{0});
        map.mapped_span = std::span<u8>{map.bytes};
        return map;
    }
    TestStagingMap UploadStagingBuffer(size_t size) {
        return DownloadStagingBuffer(size);
    }
    void Finish() {}
    void FlushDeferredClear() {}
    void InsertUploadMemoryBarrier() {}
    void TransitionImageLayout(TestImage&) {}
    bool CanUploadMSAA() const {
        return false;
    }
    bool HasBrokenTextureViewFormats() const {
        return false;
    }
    bool HasNativeBgr() const {
        return true;
    }
    template <class Copies>
    void CopyImage(TestImage& dst, TestImage& src, const Copies& copies) {
        const size_t layer_bytes = src.unswizzled_size_bytes /
                                   static_cast<size_t>(std::max(src.info.resources.layers, 1));
        const size_t layer_pages = layer_bytes / 0x1000;
        dst.content.resize(dst.unswizzled_size_bytes);
        dst.origins.resize(dst.guest_size_bytes / 0x1000);
        for (const auto& copy : copies) {
            for (s32 layer = 0; layer < copy.src_subresource.num_layers; ++layer) {
                const size_t from = static_cast<size_t>(copy.src_subresource.base_layer + layer);
                const size_t to = static_cast<size_t>(copy.dst_subresource.base_layer + layer);
                if (src.content.size() >= (from + 1) * layer_bytes) {
                    std::copy_n(src.content.begin() + from * layer_bytes, layer_bytes,
                                dst.content.begin() + to * layer_bytes);
                }
                for (size_t page = 0; page < layer_pages; ++page) {
                    const size_t source = from * layer_pages + page;
                    dst.origins[to * layer_pages + page] =
                        source < src.origins.size() ? src.origins[source] : PageOrigin{};
                }
            }
        }
        if (content_observer) {
            content_observer->Copied();
        }
    }
    void AccelerateImageUpload(TestImage&, const TestStagingMap&, auto, u32, u32) {}
    bool ShouldReinterpret(TestImage&, TestImage&) {
        return false;
    }
    void ReinterpretImage(TestImage&, TestImage&, auto) {}
    void ConvertImage(auto*, auto&, auto&) {}
    template <class Copies>
    void CopyImageMSAA(TestImage& dst, TestImage& src, const Copies& copies) {
        CopyImage(dst, src, copies);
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
    struct Framebuffer {
        Framebuffer(auto&&...) {}
    };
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
    static void RecordMapping(Cache& cache, Tegra::MemoryManager& memory, ImageBase& image) {
        cache.gpu_memory = &memory;
        cache.RecordMapping(image);
    }

    static ImageId Register(Cache& cache, const ImageInfo& info, GPUVAddr gpu_addr, DAddr cpu_addr) {
        const ImageId image_id = cache.slot_images.insert(cache.runtime, info, gpu_addr, cpu_addr);
        cache.RecordMapping(cache.slot_images[image_id]);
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
        cache.RecordMapping(cache.slot_images[image_id]);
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

    static void MarkLayersWritten(Cache& cache, ImageId image_id, DAddr address, size_t size) {
        cache.MarkLayersWritten(cache.slot_images[image_id], address, size);
    }

    static void MarkRangeWritten(Cache& cache, ImageId image_id, DAddr address, size_t size) {
        cache.MarkRangeWritten(cache.slot_images[image_id], address, size);
    }

    static bool MarkPartialRemap(Cache& cache, ImageId image_id, Tegra::MemoryManager& memory,
                                 GPUVAddr address, size_t size) {
        return cache.MarkPartialRemap(cache.slot_images[image_id], memory, address, size);
    }

    static auto& GetImage(Cache& cache, ImageId image_id) {
        return cache.slot_images[image_id];
    }

    static ImageId FindOrInsert(Cache& cache, const ImageInfo& info, GPUVAddr gpu_addr) {
        return cache.FindOrInsertImage(info, gpu_addr);
    }

    template <typename F>
    static void ForEachRegistered(Cache& cache, F&& visit) {
        for (auto [image_id, image] : cache.slot_images) {
            if (True(image->flags & ImageFlagBits::Registered)) {
                visit(*image);
            }
        }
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

TEST_CASE("Recorded image mappings skip stale translations and keep later segments",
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

    VideoCommon::TextureCacheTestAccess::RecordMapping(fixture.cache, fixture.memory, image);
    CHECK(image.mapping_runs ==
          std::vector<Tegra::GpuMappingRun>{{base + page_size, valid, page_size}});
}

TEST_CASE("An image is linearly backed only by runs that follow its base on both sides",
          "[video_core][texture_cache]") {
    constexpr GPUVAddr gpu = 0x200000;
    constexpr DAddr device = 0x20000;
    constexpr u64 page = 0x1000;
    VideoCommon::ImageBase image{MakeImageInfo(), gpu, device};
    REQUIRE(image.guest_size_bytes == 2 * page);
    const auto backed_by = [&](std::vector<Tegra::GpuMappingRun> runs) {
        image.mapping_runs = std::move(runs);
        return image.IsLinearlyBacked();
    };
    CHECK(backed_by({{gpu, device, 2 * page}}));
    CHECK(backed_by({{gpu, device, page}, {gpu + page, device + page, page}}));
    CHECK_FALSE(backed_by({{gpu, device, page}, {gpu + page, device + 4 * page, page}}));
    CHECK_FALSE(backed_by({{gpu, device, page}, {gpu + 2 * page, device + page, page}}));
    CHECK_FALSE(backed_by({{gpu, device, page}}));
    CHECK_FALSE(backed_by({}));
}

TEST_CASE("CPU writes mark the layers and ranges of the device run they hit",
          "[video_core][texture_cache]") {
    using Access = VideoCommon::TextureCacheTestAccess;
    using VideoCommon::ImageFlagBits;
    Fixture f;
    f.CreateChannels();
    f.cache.BindToChannel(1);
    auto info = MakeImageInfo();
    info.resources.layers = 3;
    info.layer_stride = VideoCommon::CalculateLayerStride(info);
    info.maybe_unaligned_layer_stride = VideoCommon::CalculateLayerSize(info);
    const u64 stride = info.layer_stride;
    constexpr GPUVAddr gpu = 0x400000;
    constexpr DAddr first = 0x100000, rest = 0x300000;
    f.memory.Map(gpu, first, stride, Tegra::PTEKind::PITCH, false);
    f.memory.Map(gpu + stride, rest, 2 * stride, Tegra::PTEKind::PITCH, false);

    const auto layered = Access::Register(f.cache, info, gpu, first);
    Access::ClearFlag(f.cache, layered, ImageFlagBits::CpuModified);
    Access::MarkLayersWritten(f.cache, layered, rest + stride, 0x10);
    CHECK(Access::GetImage(f.cache, layered).dirty_layers == std::vector<u64>{0b100});

    const auto flat = Access::Register(f.cache, MakeImageInfo(), gpu, first);
    REQUIRE(Access::GetImage(f.cache, flat).info.layer_stride == 0);
    REQUIRE(Access::GetImage(f.cache, flat).guest_size_bytes > 0);
    Access::ClearFlag(f.cache, flat, ImageFlagBits::CpuModified);
    Access::MarkLayersWritten(f.cache, flat, first, 0x10);
    CHECK(Access::HasFlag(f.cache, flat, ImageFlagBits::CpuModified));
    CHECK(Access::GetImage(f.cache, flat).dirty_layers == std::vector<u64>{0});

    const auto ranged = Access::Register(f.cache, info, gpu, first);
    Access::ClearFlag(f.cache, ranged, ImageFlagBits::CpuModified);
    Access::MarkRangeWritten(f.cache, ranged, first + 2 * stride, 0x100);
    CHECK_FALSE(Access::HasFlag(f.cache, ranged, ImageFlagBits::CpuModified));
    Access::MarkRangeWritten(f.cache, ranged, rest + 0x100, 0x200);
    CHECK(Access::HasFlag(f.cache, ranged, ImageFlagBits::CpuModified));
    CHECK(Access::GetImage(f.cache, ranged).dirty_ranges ==
          decltype(Access::GetImage(f.cache, ranged).dirty_ranges){{stride + 0x100, 0x200}});
}

TEST_CASE("A partial remap is tracked only for large linearly backed images",
          "[video_core][texture_cache]") {
    using Access = VideoCommon::TextureCacheTestAccess;
    using VideoCommon::ImageFlagBits;
    Fixture f;
    f.CreateChannels();
    f.cache.BindToChannel(1);
    auto info = MakeImageInfo();
    info.size = {2048, 2304, 1};
    constexpr u64 MiB = 1ULL << 20;
    constexpr GPUVAddr linear_gpu = 0x10000000, split_gpu = 0x20000000;
    constexpr DAddr linear_dev = 0x10000000, split_dev = 0x30000000;
    constexpr u64 size = 18 * MiB;
    f.memory.Map(linear_gpu, linear_dev, size, Tegra::PTEKind::PITCH, false);
    f.memory.Map(split_gpu, split_dev, MiB, Tegra::PTEKind::PITCH, false);
    f.memory.Map(split_gpu + MiB, split_dev + 2 * size, size - MiB, Tegra::PTEKind::PITCH, false);

    const auto linear = Access::Register(f.cache, info, linear_gpu, linear_dev);
    REQUIRE(Access::GetImage(f.cache, linear).guest_size_bytes == size);
    Access::ClearFlag(f.cache, linear, ImageFlagBits::CpuModified);
    CHECK(Access::MarkPartialRemap(f.cache, linear, f.memory, linear_gpu + MiB, MiB));
    CHECK(Access::GetImage(f.cache, linear).partial_remapped ==
          decltype(Access::GetImage(f.cache, linear).partial_remapped){{MiB, 2 * MiB}});

    const auto split = Access::Register(f.cache, info, split_gpu, split_dev);
    Access::ClearFlag(f.cache, split, ImageFlagBits::CpuModified);
    CHECK_FALSE(Access::MarkPartialRemap(f.cache, split, f.memory, split_gpu + MiB, MiB));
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
    const auto pieces = f.memory.GetSubmappedCopyPieces(src_gpu, dst_gpu, extent);
    f.memory.Map(dst_gpu, remapped_dev, extent, Tegra::PTEKind::PITCH, false);
    const auto remap_image = Access::Register(f.cache, MakeImageInfo(), dst_gpu, remapped_dev);
    Access::ClearFlag(f.cache, remap_image, ImageFlagBits::CpuModified);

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
    constexpr DAddr src_dev = 0x100000, dst_dev = 0x300000, straddler_dev = 0x35F000;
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
    f.memory.Map(straddler_gpu, straddler_dev, 2 * page, Tegra::PTEKind::PITCH, false);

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

namespace {

struct DeferringRasterizer : Null::RasterizerNull {
    using RasterizerNull::RasterizerNull;
    void UnmapMemory(DAddr addr, u64 size) override {
        Deliver([this, addr, size] { cache->UnmapMemory(addr, size); });
    }
    void ModifyGPUMemory(size_t as_id, GPUVAddr addr, u64 size) override {
        Deliver([this, as_id, addr, size] { cache->UnmapGPUMemory(as_id, addr, size); });
    }
    void Deliver(std::function<void()> callback) {
        if (defer) {
            pending.push_back(std::move(callback));
        } else {
            callback();
        }
    }
    void DeliverPending() {
        auto callbacks = std::move(pending);
        pending.clear();
        for (auto& callback : callbacks) {
            callback();
        }
    }
    Cache* cache{};
    bool defer{};
    std::vector<std::function<void()>> pending;
};

struct TextureCacheModel : ContentObserver {
    static constexpr GPUVAddr gpu_base = 0x400000;
    static constexpr u32 gpu_pages = 4;
    static constexpr DAddr device_base = 0x100000;
    static constexpr u32 device_pages = 6;
    static constexpr u64 page_size = 0x1000;

    TextureCacheModel(Core::System& system_, Tegra::MaxwellDeviceMemoryManager& device_,
                      Common::PageTable& table_, u64 guest_base_, u32 seed)
        : system{system_}, device{device_}, table{table_}, guest_base{guest_base_}, rng{seed},
          gpu{system, false, false}, rasterizer{gpu}, cache{runtime, device} {
        memory = std::make_shared<Tegra::MemoryManager>(system, device);
        memory->BindRasterizer(&rasterizer);
        rasterizer.cache = &cache;
        channel.memory_manager = memory.get();
        channel.Init(system, 0);
        cache.CreateChannel(channel);
        cache.BindToChannel(1);
        for (u32 page = 0; page < device_pages; ++page) {
            std::vector<u8> bytes(page_size);
            for (auto& byte : bytes) {
                byte = static_cast<u8>(rng() % 0x80);
            }
            device.WriteBlockUnsafe(DevicePage(page), bytes.data(), bytes.size());
            expected[page] = std::move(bytes);
        }
        content_observer = this;
    }

    ~TextureCacheModel() {
        content_observer = nullptr;
    }

    static DAddr DevicePage(u32 page) {
        return device_base + page * page_size;
    }

    static GPUVAddr GpuPage(u32 page) {
        return gpu_base + page * page_size;
    }

    static VideoCommon::ImageInfo Shape(u32 layers, bool sparse) {
        auto info = MakeImageInfo();
        info.resources.layers = static_cast<s32>(layers);
        info.is_sparse = sparse;
        info.layer_stride = VideoCommon::CalculateLayerStride(info);
        info.maybe_unaligned_layer_stride = VideoCommon::CalculateLayerSize(info);
        return info;
    }

    std::vector<PageOrigin> CurrentOrigins(GPUVAddr gpu_addr, size_t size, int gpu_value) const {
        std::vector<PageOrigin> origins(size / page_size);
        for (size_t index = 0; index < origins.size(); ++index) {
            const u64 page = (gpu_addr - gpu_base) / page_size + index;
            if (gpu_addr >= gpu_base && page < gpu_pages && current[page]) {
                origins[index] = {true, *current[page], gpu_value, moves[page]};
            }
        }
        return origins;
    }

    void Uploaded(TestImage& image) override {
        image.origins = CurrentOrigins(image.gpu_addr, image.guest_size_bytes, -1);
        InjectRemap();
    }

    void Copied() override {
        InjectRemap();
    }

    void InjectRemap() {
        if (!inject) {
            return;
        }
        inject = false;
        const bool was_deferred = rasterizer.defer;
        rasterizer.defer = true;
        RandomRemap();
        rasterizer.defer = was_deferred;
    }

    void RandomRemap() {
        const u32 page = rng() % gpu_pages;
        if (rng() % 4 == 0) {
            Log("unmap g{}", page);
            memory->Unmap(GpuPage(page), page_size);
            moves[page] += current[page].has_value();
            current[page].reset();
        } else {
            const u32 target = rng() % device_pages;
            Log("map g{}->d{}", page, target);
            memory->Map(GpuPage(page), DevicePage(target), page_size, Tegra::PTEKind::PITCH, false);
            moves[page] += current[page] != target;
            current[page] = target;
        }
    }

    template <typename... Args>
    void Log(fmt::format_string<Args...> format, Args&&... args) {
        log += fmt::format(format, std::forward<Args>(args)...);
        log += rasterizer.defer ? "(deferred); " : "; ";
    }

    VideoCommon::ImageId Use(bool modification) {
        static constexpr std::array<std::pair<u32, u32>, 4> shapes{
            {{0, 1}, {2, 1}, {1, 1}, {0, 2}}};
        const auto [first_page, layers] = shapes[rng() % shapes.size()];
        const bool sparse = rng() % 2 == 0;
        inject = !modification && rng() % 3 == 0;
        Log("{} g{} layers {}{}{}", modification ? "write" : "use", first_page, layers,
            sparse ? " sparse" : "", inject ? " inject" : "");
        const auto info = Shape(layers, sparse);
        const auto image_id =
            VideoCommon::TextureCacheTestAccess::FindOrInsert(cache, info, GpuPage(first_page));
        if (image_id) {
            cache.PrepareImage(image_id, modification, false);
        }
        inject = false;
        return image_id;
    }

    void GpuWrite() {
        if (!rasterizer.pending.empty()) {
            return;
        }
        const auto image_id = Use(true);
        if (!image_id) {
            return;
        }
        const int value = next_value++;
        TestImage& image = VideoCommon::TextureCacheTestAccess::GetImage(cache, image_id);
        image.content.assign(image.unswizzled_size_bytes, static_cast<u8>(value));
        image.origins = CurrentOrigins(image.gpu_addr, image.guest_size_bytes, value);
        Log("  value {:#x}", value);
    }

    void Flush() {
        const u32 page = rng() % device_pages;
        const bool settled = rasterizer.pending.empty();
        Log("flush d{}", page);
        DAddr begin = DevicePage(page);
        DAddr end = begin + page_size;
        if (const auto area = cache.GetFlushArea(begin, page_size)) {
            begin = std::min<DAddr>(begin, area->start_address);
            end = std::max<DAddr>(end, area->end_address);
        }
        cache.DownloadMemory(begin, end - begin);
        CheckWrites();
        if (!settled) {
            return;
        }
        const PageOrigin* newest{};
        VideoCommon::TextureCacheTestAccess::ForEachRegistered(cache, [&](TestImage& image) {
            if (!IsIntact(image)) {
                return;
            }
            for (size_t index = 0; index < image.origins.size(); ++index) {
                const PageOrigin& origin = image.origins[index];
                if (IsCurrent(image, index) && origin.device_page == page &&
                    origin.gpu_value >= 0 && (!newest || origin.gpu_value > newest->gpu_value)) {
                    newest = &origin;
                }
            }
        });
        if (newest) {
            const bool flushed =
                Bytes(page) == std::vector<u8>(page_size, static_cast<u8>(newest->gpu_value));
            INFO(log);
            INFO("flush left device page " << page << " without GPU value " << newest->gpu_value);
            REQUIRE(flushed);
        }
    }

    void Dirty() {
        const u32 page = rng() % device_pages;
        Log("dirty d{}", page);
        if (!cache.IsRegionGpuModified(DevicePage(page), page_size)) {
            return;
        }
        bool involved = false;
        VideoCommon::TextureCacheTestAccess::ForEachRegistered(cache, [&](TestImage& image) {
            const bool written = std::ranges::any_of(
                image.origins, [](const PageOrigin& origin) { return origin.gpu_value >= 0; });
            involved |= written && std::ranges::any_of(image.origins, [&](const PageOrigin& origin) {
                            return origin.known && origin.device_page == page;
                        });
        });
        INFO(log);
        INFO("device page " << page << " reported GPU-modified by no image that holds it");
        REQUIRE(involved);
    }

    void DeviceUnmap() {
        const u32 page = rng() % device_pages;
        Log("device unmap d{}", page);
        cache.UnmapMemory(DevicePage(page), page_size);
        INFO(log);
        INFO("device page " << page << " stays tracked after its unmap");
        REQUIRE_FALSE(Tracked(page));
    }

    bool IsIntact(const TestImage& image) const {
        for (size_t index = 0; index < image.origins.size(); ++index) {
            const u64 page = (image.gpu_addr - gpu_base) / page_size + index;
            const std::optional<u32> mapped =
                image.gpu_addr >= gpu_base && page < gpu_pages ? current[page] : std::nullopt;
            const PageOrigin& origin = image.origins[index];
            if (origin.known != mapped.has_value() ||
                (origin.known && (origin.device_page != *mapped || origin.moves != moves[page]))) {
                return false;
            }
        }
        return true;
    }

    bool IsCurrent(const TestImage& image, size_t index) const {
        const PageOrigin& origin = image.origins[index];
        const u64 page = (image.gpu_addr - gpu_base) / page_size + index;
        return origin.known && image.gpu_addr >= gpu_base && page < gpu_pages &&
               current[page] == origin.device_page;
    }

    std::vector<u8> Bytes(u32 page) const {
        std::vector<u8> bytes(page_size);
        device.ReadBlockUnsafe(DevicePage(page), bytes.data(), bytes.size());
        return bytes;
    }

    bool Tracked(u32 page) const {
        const auto& entry = table.entries.GetOrDefault((guest_base + page * page_size) >> 12);
        return entry.Type() == Common::PageType::RasterizerCachedMemory;
    }

    void CheckWrites() {
        for (u32 page = 0; page < device_pages; ++page) {
            const auto bytes = Bytes(page);
            if (bytes == expected[page]) {
                continue;
            }
            bool explained = false;
            VideoCommon::TextureCacheTestAccess::ForEachRegistered(cache, [&](TestImage& image) {
                for (size_t index = 0; index < image.origins.size(); ++index) {
                    const PageOrigin& origin = image.origins[index];
                    explained |= IsCurrent(image, index) && origin.device_page == page &&
                                 origin.gpu_value >= 0 &&
                                 bytes == std::vector<u8>(page_size, static_cast<u8>(origin.gpu_value));
                }
            });
            INFO(log);
            INFO("device page " << page << " changed without a current owner");
            REQUIRE(explained);
            expected[page] = bytes;
        }
    }

    void CheckTracking() {
        for (u32 page = 0; page < device_pages; ++page) {
            if (!Tracked(page)) {
                continue;
            }
            bool owned = false;
            VideoCommon::TextureCacheTestAccess::ForEachRegistered(cache, [&](TestImage& image) {
                owned |= std::ranges::any_of(image.origins, [&](const PageOrigin& origin) {
                    return origin.known && origin.device_page == page;
                });
            });
            INFO(log);
            INFO("device page " << page << " is tracked by no image that read it");
            REQUIRE(owned);
        }
    }

    void Step() {
        switch (rng() % 9) {
        case 0:
        case 1:
            rasterizer.defer = rng() % 2 == 0;
            RandomRemap();
            rasterizer.defer = false;
            break;
        case 2:
            Log("deliver");
            rasterizer.DeliverPending();
            break;
        case 3:
            Use(false);
            break;
        case 4:
            GpuWrite();
            break;
        case 5:
        case 6:
            Flush();
            break;
        case 7:
            Dirty();
            break;
        default:
            DeviceUnmap();
            break;
        }
        CheckWrites();
    }

    void Finish() {
        Log("finish");
        CheckTracking();
        rasterizer.DeliverPending();
        for (u32 page = 0; page < device_pages; ++page) {
            cache.UnmapMemory(DevicePage(page), page_size);
        }
        INFO(log);
        for (u32 page = 0; page < device_pages; ++page) {
            REQUIRE_FALSE(Tracked(page));
        }
    }

    Core::System& system;
    Tegra::MaxwellDeviceMemoryManager& device;
    Common::PageTable& table;
    u64 guest_base;
    std::mt19937 rng;
    Tegra::GPU gpu;
    DeferringRasterizer rasterizer;
    TestRuntime runtime;
    std::shared_ptr<Tegra::MemoryManager> memory;
    Tegra::Control::ChannelState channel{1};
    Cache cache;
    std::array<std::optional<u32>, gpu_pages> current{};
    std::array<u32, gpu_pages> moves{};
    std::array<std::vector<u8>, device_pages> expected;
    bool inject{};
    int next_value{0x80};
    std::string log;
};

}

TEST_CASE("TextureCache: random remaps never let an image write memory it does not own",
          "[video_core][texture_cache][model]") {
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
    constexpr u64 phys = 0x80000, guest = 0x200000;
    constexpr u64 extent = TextureCacheModel::device_pages * TextureCacheModel::page_size;
    system.DeviceMemory().buffer.ClearBackingRegion(phys, extent, 0);
    cpu.MapMemoryRegion(table, Common::ProcessAddress{guest}, extent,
                        Common::PhysicalAddress{Core::DramMemoryMap::Base + phys},
                        Common::MemoryPermission::ReadWrite, false);
    Tegra::MaxwellDeviceMemoryManager device(system.DeviceMemory());
    const auto asid = device.RegisterProcess(&cpu);
    device.Map(TextureCacheModel::device_base, guest, extent, asid);

    u32 first_seed = 1;
    u32 sequences = 3000;
    if (const char* seed = std::getenv("ORCHID_TEXTURE_MODEL_SEED")) {
        first_seed = static_cast<u32>(std::strtoul(seed, nullptr, 0));
        sequences = 1;
    }
    for (u32 seed = first_seed; seed < first_seed + sequences; ++seed) {
        TextureCacheModel model{system, device, table, guest, seed};
        model.log = fmt::format("seed {}: ", seed);
        for (int step = 0; step < 24; ++step) {
            model.Step();
        }
        model.Finish();
    }
}
