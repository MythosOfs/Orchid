// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "video_core/renderer_vulkan/vk_state_tracker.h"

#include "common/dynamic_library.h"
#include "common/settings.h"
#include "video_core/renderer_vulkan/blit_image.h"
#include "video_core/renderer_vulkan/vk_descriptor_pool.h"
#include "video_core/renderer_vulkan/vk_render_pass_cache.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/renderer_vulkan/vk_texture_cache.h"
#include "video_core/renderer_vulkan/vk_update_descriptor.h"
#include "video_core/texture_cache/astc_decode_scratch.h"
#include "video_core/texture_cache/util.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_instance.h"
#include "video_core/vulkan_common/vulkan_library.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace {

using namespace Vulkan;
using VideoCommon::ImageInfo;

struct TranscodeSettings {
    Settings::AstcDecodeMode decode = Settings::values.accelerate_astc.GetValue();
    Settings::AstcRecompression recompression = Settings::values.astc_recompression.GetValue();
    TranscodeSettings() {
        Settings::values.accelerate_astc.SetValue(Settings::AstcDecodeMode::Gpu);
        Settings::values.astc_recompression.SetValue(Settings::AstcRecompression::Bc3);
        Settings::SetAstcRecompressionOverride(std::nullopt);
    }
    ~TranscodeSettings() {
        Settings::values.accelerate_astc.SetValue(decode);
        Settings::values.astc_recompression.SetValue(recompression);
    }
};

bool HasValidationLayer(const vk::InstanceDispatch& dld) {
    const auto layers = vk::EnumerateInstanceLayerProperties(dld);
    return layers && std::ranges::any_of(*layers, [](const VkLayerProperties& layer) {
               return std::strcmp(layer.layerName, "VK_LAYER_KHRONOS_validation") == 0;
           });
}

VkBool32 CollectValidationError(VkDebugUtilsMessageSeverityFlagBitsEXT,
                                VkDebugUtilsMessageTypeFlagsEXT,
                                const VkDebugUtilsMessengerCallbackDataEXT* data, void* errors) {
    static_cast<std::vector<std::string>*>(errors)->emplace_back(data->pMessage);
    return VK_FALSE;
}

struct LavapipeTextures {
    TranscodeSettings settings;
    std::shared_ptr<Common::DynamicLibrary> library = OpenLibrary();
    vk::InstanceDispatch dld{};
    vk::Instance instance;
    std::vector<std::string> validation_errors;
    vk::DebugUtilsMessenger messenger;
    std::optional<Device> device;
    std::optional<MemoryAllocator> allocator;
    StateTracker state_tracker;
    std::optional<Scheduler> scheduler;
    std::optional<StagingBufferPool> staging;
    std::optional<DescriptorPool> descriptor_pool;
    std::optional<ComputePassDescriptorQueue> compute_queue;
    std::optional<BlitImageHelper> blit;
    std::optional<RenderPassCache> render_passes;
    std::optional<TextureCacheRuntime> runtime;

    explicit LavapipeTextures(bool validation = false) {
        if (!library->IsOpen()) {
            return;
        }
        if (validation) {
            setenv("VK_KHRONOS_VALIDATION_VALIDATE_SYNC", "true", 1);
        }
        instance = CreateInstance(*library, dld, VK_API_VERSION_1_1,
                                  Core::Frontend::WindowSystemType::Headless, validation);
        unsetenv("VK_KHRONOS_VALIDATION_VALIDATE_SYNC");
        if (validation) {
            if (!HasValidationLayer(dld) || !dld.vkCreateDebugUtilsMessengerEXT) {
                return;
            }
            messenger = instance.CreateDebugUtilsMessenger(VkDebugUtilsMessengerCreateInfoEXT{
                .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
                .pNext = nullptr,
                .flags = 0,
                .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
                .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT,
                .pfnUserCallback = CollectValidationError,
                .pUserData = &validation_errors,
            });
        }
        for (const VkPhysicalDevice handle : instance.EnumeratePhysicalDevices()) {
            const vk::PhysicalDevice physical(handle, dld);
            if (physical.GetProperties().deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) {
                continue;
            }
            setenv("EDEN_NX2_NO_NATIVE_ASTC", "1", 1);
            device.emplace(*instance, physical, VK_NULL_HANDLE, dld);
            unsetenv("EDEN_NX2_NO_NATIVE_ASTC");
            allocator.emplace(*device);
            scheduler.emplace(*device, state_tracker);
            staging.emplace(*device, *allocator, *scheduler);
            descriptor_pool.emplace(*device, *scheduler);
            compute_queue.emplace(*device, UpdateDescriptorQueue::COMPUTE_FRAME_PAYLOAD_SIZE);
            blit.emplace(*device, *scheduler, state_tracker, *descriptor_pool);
            render_passes.emplace(*device);
            runtime.emplace(*device, *scheduler, *allocator, *staging, *blit, *render_passes,
                            *descriptor_pool, *compute_queue);
            return;
        }
    }

    ~LavapipeTextures() {
        if (scheduler) {
            scheduler->Finish();
        }
    }
};

ImageInfo AstcArray(u32 width, u32 height, s32 levels, s32 layers) {
    ImageInfo info{};
    info.format = VideoCore::Surface::PixelFormat::ASTC_2D_4X4_UNORM;
    info.type = VideoCommon::ImageType::e2D;
    info.size = {width, height, 1};
    info.resources = {.levels = levels, .layers = layers};
    info.block = {0, 4, 0};
    info.layer_stride = VideoCommon::CalculateLayerStride(info);
    info.maybe_unaligned_layer_stride = info.layer_stride;
    return info;
}

void FillVoidExtentBlocks(std::span<u8> bytes, u32 first_layer, u32 layer_stride) {
    for (size_t offset = 0; offset + 16 <= bytes.size(); offset += 16) {
        const u32 layer = first_layer + static_cast<u32>(offset / layer_stride);
        const u32 block = static_cast<u32>((offset % layer_stride) / 16);
        const std::array<u16, 8> words{
            0xFDFC, 0xFFFF, 0xFFFF, 0xFFFF, static_cast<u16>(layer * 4099),
            static_cast<u16>(block * 13), static_cast<u16>(block >> 4), 0xFFFF,
        };
        std::memcpy(bytes.data() + offset, words.data(), sizeof(words));
    }
}

std::vector<VideoCommon::BufferImageCopy> Bc3Copies(const ImageInfo& info, u32 layer) {
    std::vector<VideoCommon::BufferImageCopy> copies;
    u64 offset = 0;
    for (s32 level = 0; level < info.resources.levels; ++level) {
        const u32 width = (std::max)(info.size.width >> level, 1U);
        const u32 height = (std::max)(info.size.height >> level, 1U);
        const u32 blocks_x = Common::DivCeil(width, 4U);
        const u32 blocks_y = Common::DivCeil(height, 4U);
        const u64 size = u64{blocks_x} * blocks_y * 16;
        copies.push_back({
            .buffer_offset = offset,
            .buffer_size = size,
            .buffer_row_length = blocks_x * 4,
            .buffer_image_height = blocks_y * 4,
            .image_subresource{.base_level = level,
                               .base_layer = static_cast<s32>(layer),
                               .num_layers = 1},
            .image_offset{0, 0, 0},
            .image_extent{width, height, 1},
        });
        offset += size;
    }
    return copies;
}

std::vector<u8> Transcode(LavapipeTextures& gpu, const ImageInfo& info, u32 first_layer) {
    Image image(*gpu.runtime, info, 0x10000000, 0);
    REQUIRE(True(image.flags & VideoCommon::ImageFlagBits::AcceleratedUpload));
    auto map = gpu.runtime->UploadStagingBuffer(2 * image.guest_size_bytes);
    std::fill_n(map.mapped_span.begin(), image.guest_size_bytes, u8{0});
    map.offset += image.guest_size_bytes;
    map.mapped_span = map.mapped_span.subspan(image.guest_size_bytes);
    FillVoidExtentBlocks(map.mapped_span.first(image.guest_size_bytes), first_layer,
                         info.layer_stride);
    const auto swizzles = VideoCommon::FullUploadSwizzles(info);
    gpu.runtime->AccelerateImageUpload(image, map, swizzles, 0, 0);

    std::vector<u8> layers;
    for (u32 layer = 0; layer < static_cast<u32>(info.resources.layers); ++layer) {
        const auto copies = Bc3Copies(info, layer);
        const size_t bytes = copies.back().buffer_offset + copies.back().buffer_size;
        auto download = gpu.runtime->DownloadStagingBuffer(bytes);
        image.DownloadMemory(download, copies);
        gpu.scheduler->Finish();
        layers.insert(layers.end(), download.mapped_span.begin(),
                      download.mapped_span.begin() + bytes);
    }
    return layers;
}

u32 LargestDecodeLayers(const TextureCacheRuntime& runtime) {
    u32 layers = 0;
    for (const auto& transcode : runtime.pending_transcodes) {
        layers = (std::max)(layers, transcode.layers);
    }
    for (const auto& transcode : runtime.free_transcodes) {
        layers = (std::max)(layers, transcode.layers);
    }
    return layers;
}

}

TEST_CASE("ASTC transcode: a large array decodes in batches with the same encoded layers",
          "[video_core][vulkan][astc_batches]") {
    LavapipeTextures gpu;
    if (!gpu.runtime) {
        SKIP("lavapipe is not available");
    }
    constexpr s32 Layers = 14;
    const ImageInfo array = AstcArray(1024, 1024, 2, Layers);
    const u64 layer_bytes = VideoCommon::AstcDecodeLayerBytes(1024, 1024, 2);
    REQUIRE(layer_bytes * Layers > VideoCommon::MaxAstcDecodeBatchBytes);
    const u32 batch = VideoCommon::AstcDecodeBatchLayers(layer_bytes, Layers);
    REQUIRE(batch == 12);

    const std::vector<u8> batched = Transcode(gpu, array, 0);
    CHECK(LargestDecodeLayers(*gpu.runtime) == batch);

    const size_t encoded_layer = batched.size() / Layers;
    for (const u32 layer : {0U, batch - 1, batch, static_cast<u32>(Layers) - 1}) {
        const std::vector<u8> single = Transcode(gpu, AstcArray(1024, 1024, 2, 1), layer);
        REQUIRE(single.size() == encoded_layer);
        CHECK(std::equal(single.begin(), single.end(),
                         batched.begin() + static_cast<ptrdiff_t>(layer * encoded_layer)));
    }
}

TEST_CASE("ASTC transcode: batched decoding passes Vulkan validation",
          "[video_core][vulkan][astc_batches]") {
    LavapipeTextures gpu(true);
    if (!gpu.runtime) {
        SKIP("lavapipe or the Vulkan validation layer is not available");
    }
    const ImageInfo array = AstcArray(1024, 1024, 2, 14);
    REQUIRE(VideoCommon::AstcDecodeBatchLayers(VideoCommon::AstcDecodeLayerBytes(1024, 1024, 2),
                                               14) == 12);
    gpu.validation_errors.clear();
    Transcode(gpu, array, 0);
    gpu.scheduler->Finish();
    CHECK(gpu.validation_errors == std::vector<std::string>{});
}

TEST_CASE("ASTC transcode: a free decode image is reused only for the same shape",
          "[video_core][vulkan][astc_batches]") {
    LavapipeTextures gpu;
    if (!gpu.runtime) {
        SKIP("lavapipe is not available");
    }
    const auto decode_image = [&gpu](const ImageInfo& info) {
        Transcode(gpu, info, 0);
        return *gpu.runtime->pending_transcodes.back().image;
    };
    const VkImage first = decode_image(AstcArray(64, 64, 2, 1));
    SECTION("same shape") {
        CHECK(decode_image(AstcArray(64, 64, 2, 1)) == first);
    }
    SECTION("other width") {
        CHECK(decode_image(AstcArray(32, 64, 2, 1)) != first);
    }
    SECTION("other height") {
        CHECK(decode_image(AstcArray(64, 32, 2, 1)) != first);
    }
    SECTION("other levels") {
        CHECK(decode_image(AstcArray(64, 64, 1, 1)) != first);
    }
    SECTION("other layer count") {
        CHECK(decode_image(AstcArray(64, 64, 2, 2)) != first);
    }
}

TEST_CASE("ASTC transcode: an upload waits for decode scratch above the pending budget",
          "[video_core][vulkan][astc_batches]") {
    LavapipeTextures gpu;
    if (!gpu.runtime) {
        SKIP("lavapipe is not available");
    }
    TextureCacheRuntime& runtime = *gpu.runtime;
    const ImageInfo info = AstcArray(1024, 1024, 2, 1);
    Image image(runtime, info, 0x10000000, 0);
    const u64 tick = gpu.scheduler->CurrentTick();
    const auto pend = [&](u32 layers) {
        runtime.pending_transcodes.push_back({.tick = tick,
                                              .image = {},
                                              .views = {},
                                              .width = 4096,
                                              .height = 4096,
                                              .levels = 1,
                                              .layers = layers,
                                              .unused_frames = 0});
    };

    SECTION("below the budget nothing waits") {
        pend(7);
        runtime.PrepareImageUpload(image);
        CHECK(runtime.pending_transcodes.size() == 1);
        CHECK_FALSE(gpu.scheduler->IsFree(tick));
    }
    SECTION("a full budget waits for the oldest decode image") {
        pend(8);
        runtime.PrepareImageUpload(image);
        CHECK(runtime.pending_transcodes.empty());
        CHECK(gpu.scheduler->IsFree(tick));
    }
}

TEST_CASE("ASTC decode scratch counts the host mip chain", "[video_core][astc_batches]") {
    CHECK(VideoCommon::AstcDecodeLayerBytes(7, 5, 3) == (35 + 6 + 1) * 4);
    CHECK(VideoCommon::AstcDecodeLayerBytes(1, 8, 4) == (8 + 4 + 2 + 1) * 4);
    CHECK(VideoCommon::AstcDecodeLayerBytes(16384, 16384, 1) == u64{1} << 30);
}

TEST_CASE("ASTC decode batches fit the budget unless one layer does not",
          "[video_core][astc_batches]") {
    using namespace VideoCommon;
    const u64 layer_bytes = AstcDecodeLayerBytes(1365, 1365, 11);
    const u32 batch = AstcDecodeBatchLayers(layer_bytes, 90);
    CHECK(batch == 6);
    CHECK(layer_bytes * batch <= MaxAstcDecodeBatchBytes);
    CHECK(layer_bytes * (batch + 1) > MaxAstcDecodeBatchBytes);
    CHECK(AstcDecodeBatchLayers(layer_bytes, 3) == 3);
    CHECK(AstcDecodeBatchLayers(16, 90) == 90);
    CHECK(AstcDecodeBatchLayers(16, 0) == 0);
    CHECK(AstcDecodeBatchLayers(MaxAstcDecodeBatchBytes + 1, 4) == 1);
    CHECK(AstcDecodeBatchLayers(1, 0xFFFFFFFF) == MaxAstcDecodeBatchBytes);
}

TEST_CASE("ASTC decode waits only past the pending budget", "[video_core][astc_batches]") {
    using namespace VideoCommon;
    CHECK_FALSE(AstcDecodeNeedsWait(MaxPendingAstcDecodeBytes - MaxAstcDecodeBatchBytes,
                                    MaxAstcDecodeBatchBytes));
    CHECK(AstcDecodeNeedsWait(MaxPendingAstcDecodeBytes - MaxAstcDecodeBatchBytes + 1,
                              MaxAstcDecodeBatchBytes));
    const u64 oversized = MaxPendingAstcDecodeBytes + 1;
    CHECK_FALSE(AstcDecodeNeedsWait(0, oversized));
    CHECK(AstcDecodeNeedsWait(1, oversized));
}
