// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "video_core/renderer_vulkan/pipeline_helper.h"
#include "video_core/renderer_vulkan/vk_texel_buffer_range.h"

TEST_CASE("Vulkan texel ranges stay inside device and buffer limits", "[vk_texel_buffer_range]") {
    using Vulkan::ClampTexelBufferRange;
    REQUIRE(ClampTexelBufferRange(64, 512, 1024, 16, 4, 1, 64) == 256);
    REQUIRE(ClampTexelBufferRange(64, 512, 97, 16, 4, 1, 256) == 32);
    REQUIRE(ClampTexelBufferRange(32, 37, 128, 16, 12, 1, 16) == 36);
    REQUIRE(ClampTexelBufferRange(0, 512, 1024, 16, 16, 4, 33) == 128);
    REQUIRE(ClampTexelBufferRange(0, 512, 1024, 16, 4, 1, 0xffffffffu) == 512);
}

TEST_CASE("Vulkan texel ranges preserve the requested base or reject it", "[vk_texel_buffer_range]") {
    using Vulkan::ClampTexelBufferRange;
    REQUIRE(ClampTexelBufferRange(12, 36, 64, 4, 12, 1, 16) == 36);
    REQUIRE(ClampTexelBufferRange(12, 36, 64, 16, 12, 1, 16) == 0);
    REQUIRE(ClampTexelBufferRange(64, 16, 64, 16, 4, 1, 16) == 0);
    REQUIRE(ClampTexelBufferRange(0, 3, 64, 16, 4, 1, 16) == 0);
    REQUIRE(ClampTexelBufferRange(0, 0, 64, 16, 4, 1, 16) == 0);
}

TEST_CASE("Vulkan texel ranges reject degenerate formats and limits", "[vk_texel_buffer_range]") {
    using Vulkan::ClampTexelBufferRange;
    REQUIRE(ClampTexelBufferRange(0, 64, 64, 0, 4, 1, 16) == 0);
    REQUIRE(ClampTexelBufferRange(0, 64, 64, 16, 0, 1, 16) == 0);
    REQUIRE(ClampTexelBufferRange(0, 64, 64, 16, 4, 0, 16) == 0);
    REQUIRE(ClampTexelBufferRange(80, 16, 64, 16, 4, 1, 16) == 0);
    REQUIRE(ClampTexelBufferRange(60, 16, 64, 4, 4, 1, 16) == 4);
}

namespace {

using Vulkan::ChooseTexelBufferDescriptor;
using Vulkan::TexelBufferRequest;
using Vulkan::TexelBufferSource;

TexelBufferRequest Request(bool descriptor_buffer) {
    return {
        .unmapped = false,
        .descriptor_buffer = descriptor_buffer,
        .null_descriptor = false,
        .format_supported = true,
        .offset = 64,
        .size = 256,
        .buffer_size = 1024,
        .address = 0x10000,
        .dummy_address = 0x20000,
        .alignment = 16,
        .block_size = 4,
        .texels_per_block = 1,
        .max_elements = 1u << 20,
    };
}

void RequireLegal(const TexelBufferRequest& request) {
    const auto choice = ChooseTexelBufferDescriptor(request);
    CAPTURE(request.descriptor_buffer, request.null_descriptor, request.unmapped,
            static_cast<int>(choice.source), choice.offset, choice.range);
    switch (choice.source) {
    case TexelBufferSource::Guest:
        REQUIRE(choice.range != 0);
        REQUIRE(choice.offset + choice.range <= request.buffer_size);
        break;
    case TexelBufferSource::Dummy:
        REQUIRE_FALSE(request.null_descriptor);
        REQUIRE(choice.offset == 0);
        REQUIRE(choice.range == request.block_size);
        REQUIRE(choice.range <= Vulkan::NullTexelBufferSize);
        break;
    case TexelBufferSource::NullDescriptor:
        REQUIRE(request.null_descriptor);
        break;
    case TexelBufferSource::None:
        FAIL("binding without a legal descriptor");
    }
}

}

TEST_CASE("Unmapped and empty texel bindings get a legal fallback in both descriptor modes",
          "[vk_texel_buffer_range]") {
    for (const bool descriptor_buffer : {false, true}) {
        for (const bool null_descriptor : {false, true}) {
            auto request = Request(descriptor_buffer);
            request.null_descriptor = null_descriptor;
            REQUIRE(ChooseTexelBufferDescriptor(request).source == TexelBufferSource::Guest);
            RequireLegal(request);

            auto unmapped = request;
            unmapped.unmapped = true;
            unmapped.offset = 0;
            unmapped.size = 0;
            unmapped.buffer_size = 0;
            unmapped.address = descriptor_buffer && null_descriptor ? 0 : unmapped.address;
            REQUIRE(ChooseTexelBufferDescriptor(unmapped).source != TexelBufferSource::Guest);
            RequireLegal(unmapped);

            auto empty = request;
            empty.size = 0;
            REQUIRE(ChooseTexelBufferDescriptor(empty).source != TexelBufferSource::Guest);
            RequireLegal(empty);

            auto rgba32 = unmapped;
            rgba32.block_size = 16;
            RequireLegal(rgba32);
        }
    }
}

TEST_CASE("Texel bindings Vulkan cannot describe fall back instead of reaching the driver",
          "[vk_texel_buffer_range]") {
    auto misaligned = Request(true);
    misaligned.address = 0x10004;
    REQUIRE(ChooseTexelBufferDescriptor(misaligned).source == TexelBufferSource::Dummy);
    misaligned.descriptor_buffer = false;
    REQUIRE(ChooseTexelBufferDescriptor(misaligned).source == TexelBufferSource::Guest);
    REQUIRE(ChooseTexelBufferDescriptor(misaligned).range == 256);

    auto offset_aligns_address = Request(true);
    offset_aligns_address.address = 0x10004;
    offset_aligns_address.offset = 12;
    REQUIRE(ChooseTexelBufferDescriptor(offset_aligns_address).source == TexelBufferSource::Guest);
    REQUIRE(ChooseTexelBufferDescriptor(offset_aligns_address).offset == 12);

    auto unaligned_offset = Request(false);
    unaligned_offset.offset = 68;
    REQUIRE(ChooseTexelBufferDescriptor(unaligned_offset).source == TexelBufferSource::Dummy);

    auto unsupported = Request(false);
    unsupported.format_supported = false;
    REQUIRE(ChooseTexelBufferDescriptor(unsupported).source == TexelBufferSource::None);
    unsupported.null_descriptor = true;
    REQUIRE(ChooseTexelBufferDescriptor(unsupported).source == TexelBufferSource::NullDescriptor);

    auto dummy_misaligned = Request(true);
    dummy_misaligned.unmapped = true;
    dummy_misaligned.dummy_address = 0x20004;
    REQUIRE(ChooseTexelBufferDescriptor(dummy_misaligned).source == TexelBufferSource::None);
    dummy_misaligned.dummy_address = 0;
    REQUIRE(ChooseTexelBufferDescriptor(dummy_misaligned).source == TexelBufferSource::None);
}

namespace {

using VideoCore::Surface::PixelFormat;

constexpr VkFormatFeatureFlags UniformTexel = VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT;
constexpr VkFormatFeatureFlags StorageTexel = VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_BIT;
constexpr VkFormatFeatureFlags AtomicTexel = VK_FORMAT_FEATURE_STORAGE_TEXEL_BUFFER_ATOMIC_BIT;

struct FakeTexelHost {
    bool null_descriptor{};
    bool narrows_view_usage{true};
    VkFormatFeatureFlags r32ui_features{UniformTexel | StorageTexel | AtomicTexel};

    VkFormat TexelBufferFormat(PixelFormat format) const {
        switch (format) {
        case PixelFormat::R32_UINT:
            return VK_FORMAT_R32_UINT;
        case PixelFormat::R32_FLOAT:
            return VK_FORMAT_R32_SFLOAT;
        case PixelFormat::E5B9G9R9_FLOAT:
            return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
        default:
            return VK_FORMAT_R8_UNORM;
        }
    }
    bool SupportsTexelBuffer(VkFormat format, VkFormatFeatureFlags features) const {
        const VkFormatFeatureFlags available = format == VK_FORMAT_R32_UINT ? r32ui_features
                                               : format == VK_FORMAT_R32_SFLOAT
                                                   ? UniformTexel | StorageTexel
                                                   : UniformTexel;
        return (available & features) == features;
    }
    bool HasNullDescriptor() const {
        return null_descriptor;
    }
    bool NarrowsTexelBufferViewUsage() const {
        return narrows_view_usage;
    }
    std::uint64_t TexelBufferAlignment(std::uint32_t) const {
        return 16;
    }
    std::uint32_t MaxTexelBufferElements() const {
        return 1u << 20;
    }
};

struct FakeTexelBuffer {
    bool null{};
    std::uint64_t size{};
    std::uint64_t address{};
    std::vector<VkFormat> view_formats;
    std::vector<VkBufferUsageFlags> view_usages;

    bool IsNull() const {
        return null;
    }
    std::uint64_t SizeBytes() const {
        return size;
    }
    std::uint64_t DeviceAddress() const {
        return address;
    }
    VkBufferView View(std::uint64_t, std::uint64_t, VkFormat format, VkBufferUsageFlags usage = 0) {
        view_formats.push_back(format);
        view_usages.push_back(usage);
        return reinterpret_cast<VkBufferView>(std::uintptr_t{0x1000} + view_formats.size());
    }
};

struct TexelWrite {
    VkBufferView view;
    std::uint64_t address;
    VkFormat format;
};

struct FakeTexelQueue {
    bool descriptor_buffer{};
    std::vector<TexelWrite> writes;
    bool rejected{};

    bool UsesDescriptorBuffer() const {
        return descriptor_buffer;
    }
    void AddTexelBuffer(VkBufferView view) {
        writes.push_back({view, 0, VK_FORMAT_UNDEFINED});
    }
    void AddTexelBuffer(VkBufferView view, VkDeviceAddress address, VkDeviceSize, VkDeviceSize,
                        VkFormat format) {
        writes.push_back({view, address, format});
    }
    void RejectTexelBuffer() {
        rejected = true;
    }
};

struct TexelUse {
    PixelFormat replacement;
    bool storage;
    bool atomic;
};

constexpr TexelUse AtomicR32Uint{PixelFormat::R32_UINT, true, true};

struct TexelResult {
    Vulkan::TexelBufferSource source;
    VkFormat format;
    bool rejected;
    VkBufferUsageFlags view_usage;
};

TexelResult WriteTexel(const FakeTexelHost& host, bool descriptor_buffer, FakeTexelBuffer guest,
                       PixelFormat format, const TexelUse& use) {
    FakeTexelBuffer dummy{.size = Vulkan::NullTexelBufferSize, .address = 0x20000};
    FakeTexelQueue queue{.descriptor_buffer = descriptor_buffer};
    const auto source =
        Vulkan::WriteTexelBufferDescriptor(host, queue, guest, dummy, 0, 256, format, use);
    VkFormat written = VK_FORMAT_UNDEFINED;
    VkBufferUsageFlags view_usage = 0;
    if (!queue.writes.empty()) {
        REQUIRE(queue.writes.size() == 1);
        if (descriptor_buffer) {
            written = queue.writes[0].format;
        } else if (queue.writes[0].view != VK_NULL_HANDLE) {
            const auto& views =
                source == Vulkan::TexelBufferSource::Dummy ? dummy.view_formats : guest.view_formats;
            REQUIRE(views.size() == 1);
            written = views[0];
            view_usage = source == Vulkan::TexelBufferSource::Dummy ? dummy.view_usages[0]
                                                                    : guest.view_usages[0];
        }
    }
    return {source, written, queue.rejected, view_usage};
}

const FakeTexelBuffer UnmappedTexel{.null = true};
const FakeTexelBuffer MappedTexel{.size = 1024, .address = 0x10000};

}

TEST_CASE("An unmapped typed storage texel binding keeps the shader's format in both modes",
          "[vk_texel_buffer_range]") {
    const FakeTexelHost host{};
    for (const bool descriptor_buffer : {false, true}) {
        CAPTURE(descriptor_buffer);
        for (const PixelFormat format : {PixelFormat::R32_UINT, PixelFormat::Invalid}) {
            CAPTURE(static_cast<int>(format));
            const auto result = WriteTexel(host, descriptor_buffer, UnmappedTexel, format,
                                           AtomicR32Uint);
            CHECK(result.source == Vulkan::TexelBufferSource::Dummy);
            CHECK(result.format == VK_FORMAT_R32_UINT);
            CHECK_FALSE(result.rejected);
        }
        const auto typeless_float = WriteTexel(host, descriptor_buffer, UnmappedTexel,
                                               PixelFormat::Invalid,
                                               {PixelFormat::R32_FLOAT, true, false});
        CHECK(typeless_float.source == Vulkan::TexelBufferSource::Dummy);
        CHECK(typeless_float.format == VK_FORMAT_R32_SFLOAT);
    }
}

TEST_CASE("Texel descriptors need the features of the shader's accesses",
          "[vk_texel_buffer_range]") {
    FakeTexelHost host{.r32ui_features = UniformTexel | StorageTexel};
    for (const bool descriptor_buffer : {false, true}) {
        CAPTURE(descriptor_buffer);
        host.null_descriptor = false;
        const auto unmapped = WriteTexel(host, descriptor_buffer, UnmappedTexel,
                                         PixelFormat::R32_UINT, AtomicR32Uint);
        CHECK(unmapped.source == Vulkan::TexelBufferSource::None);
        CHECK(unmapped.rejected);
        const auto mapped = WriteTexel(host, descriptor_buffer, MappedTexel,
                                       PixelFormat::R32_UINT, AtomicR32Uint);
        CHECK(mapped.source == Vulkan::TexelBufferSource::None);
        CHECK(mapped.rejected);
        const auto plain_storage = WriteTexel(host, descriptor_buffer, MappedTexel,
                                              PixelFormat::R32_UINT,
                                              {PixelFormat::R32_UINT, true, false});
        CHECK(plain_storage.source == Vulkan::TexelBufferSource::Guest);
        CHECK(plain_storage.format == VK_FORMAT_R32_UINT);

        const auto sampled_r8 = WriteTexel(host, descriptor_buffer, MappedTexel,
                                           PixelFormat::R8_UNORM,
                                           {PixelFormat::R32_FLOAT, false, false});
        CHECK(sampled_r8.source == Vulkan::TexelBufferSource::Guest);
        CHECK(sampled_r8.format == VK_FORMAT_R8_UNORM);
        const auto stored_r8 = WriteTexel(host, descriptor_buffer, MappedTexel,
                                          PixelFormat::R8_UNORM,
                                          {PixelFormat::R32_FLOAT, true, false});
        CHECK(stored_r8.source == Vulkan::TexelBufferSource::Dummy);
        CHECK(stored_r8.format == VK_FORMAT_R32_SFLOAT);

        host.null_descriptor = true;
        const auto with_null = WriteTexel(host, descriptor_buffer, UnmappedTexel,
                                          PixelFormat::R32_UINT, AtomicR32Uint);
        CHECK(with_null.source == Vulkan::TexelBufferSource::NullDescriptor);
        CHECK_FALSE(with_null.rejected);
    }
}

TEST_CASE("A texel buffer view carries only usages its format supports",
          "[vk_texel_buffer_range]") {
    const TexelUse sampled{PixelFormat::R32_FLOAT, false, false};
    const TexelUse stored{PixelFormat::R32_FLOAT, true, false};
    for (const bool narrows : {false, true}) {
        CAPTURE(narrows);
        const FakeTexelHost host{.narrows_view_usage = narrows};
        const auto set_sampled =
            WriteTexel(host, false, MappedTexel, PixelFormat::E5B9G9R9_FLOAT, sampled);
        if (narrows) {
            CHECK(set_sampled.source == Vulkan::TexelBufferSource::Guest);
            CHECK(set_sampled.format == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32);
            CHECK(set_sampled.view_usage == VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT);
        } else {
            CHECK(set_sampled.source == Vulkan::TexelBufferSource::Dummy);
            CHECK(set_sampled.format == VK_FORMAT_R32_SFLOAT);
        }
        const auto set_stored =
            WriteTexel(host, false, MappedTexel, PixelFormat::R32_FLOAT, stored);
        CHECK(set_stored.source == Vulkan::TexelBufferSource::Guest);
        CHECK(set_stored.view_usage == VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT);
        const auto buffer_sampled =
            WriteTexel(host, true, MappedTexel, PixelFormat::E5B9G9R9_FLOAT, sampled);
        CHECK(buffer_sampled.source == Vulkan::TexelBufferSource::Guest);
        CHECK(buffer_sampled.format == VK_FORMAT_E5B9G9R9_UFLOAT_PACK32);
        const auto buffer_stored =
            WriteTexel(host, true, MappedTexel, PixelFormat::E5B9G9R9_FLOAT, stored);
        CHECK(buffer_stored.source == Vulkan::TexelBufferSource::Dummy);
        CHECK(buffer_stored.format == VK_FORMAT_R32_SFLOAT);
    }
    const FakeTexelHost storage_only{.r32ui_features = StorageTexel};
    for (const bool descriptor_buffer : {false, true}) {
        CAPTURE(descriptor_buffer);
        const auto read = WriteTexel(storage_only, descriptor_buffer, MappedTexel,
                                     PixelFormat::R32_UINT, sampled);
        CHECK(read.source == Vulkan::TexelBufferSource::Dummy);
        CHECK(read.format == VK_FORMAT_R32_SFLOAT);
        const auto written =
            WriteTexel(storage_only, descriptor_buffer, MappedTexel, PixelFormat::R32_UINT, stored);
        CHECK(written.source == Vulkan::TexelBufferSource::Guest);
        CHECK(written.format == VK_FORMAT_R32_UINT);
    }
}

TEST_CASE("The texel probe agrees with the descriptor writer", "[vk_texel_buffer_range]") {
    FakeTexelHost host{.r32ui_features = UniformTexel | StorageTexel};
    for (const bool descriptor_buffer : {false, true}) {
        for (const bool atomic : {false, true}) {
            FakeTexelBuffer guest = UnmappedTexel;
            FakeTexelBuffer dummy{.size = Vulkan::NullTexelBufferSize, .address = 0x20000};
            Vulkan::TexelBufferProbe probe{descriptor_buffer};
            const TexelUse use{PixelFormat::R32_UINT, true, atomic};
            const auto probed = Vulkan::WriteTexelBufferDescriptor(host, probe, guest, dummy, 0,
                                                                   256, PixelFormat::R32_UINT, use);
            CHECK(probed == WriteTexel(host, descriptor_buffer, UnmappedTexel,
                                       PixelFormat::R32_UINT, use)
                                .source);
            CHECK((probed == Vulkan::TexelBufferSource::None) == atomic);
        }
    }
}

TEST_CASE("Shader declarations pick the texel replacement format and accesses",
          "[vk_texel_buffer_range]") {
    using Vulkan::TexelBufferUseOf;
    const auto texture = TexelBufferUseOf(Shader::TextureBufferDescriptor{});
    CHECK(texture.replacement == PixelFormat::R32_FLOAT);
    CHECK_FALSE(texture.storage);
    CHECK_FALSE(texture.atomic);

    Shader::ImageBufferDescriptor image{};
    image.format = Shader::ImageFormat::R32_UINT;
    image.is_read = true;
    image.is_written = true;
    auto use = TexelBufferUseOf(image);
    CHECK(use.replacement == PixelFormat::R32_UINT);
    CHECK(use.storage);
    CHECK(use.atomic);
    image.is_read = false;
    CHECK_FALSE(TexelBufferUseOf(image).atomic);
    image.is_read = true;
    image.is_written = false;
    CHECK_FALSE(TexelBufferUseOf(image).atomic);

    image.format = Shader::ImageFormat::R32G32_UINT;
    image.is_written = true;
    use = TexelBufferUseOf(image);
    CHECK(use.replacement == PixelFormat::R32G32_UINT);
    CHECK_FALSE(use.atomic);

    image.format = Shader::ImageFormat::Typeless;
    image.is_integer = true;
    use = TexelBufferUseOf(image);
    CHECK(use.replacement == PixelFormat::R32_UINT);
    CHECK(use.storage);
    CHECK_FALSE(use.atomic);
    image.is_integer = false;
    CHECK(TexelBufferUseOf(image).replacement == PixelFormat::R32_FLOAT);
}

namespace {

std::string ReadVideoCoreSource(const char* path) {
    std::ifstream file{std::string{ORCHID_VIDEO_CORE_DIR} + "/" + path};
    REQUIRE(file);
    return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

std::string_view FunctionBody(std::string_view source, std::string_view signature) {
    const auto begin = source.find(signature);
    REQUIRE(begin != std::string_view::npos);
    const auto end = source.find("\n}\n", begin);
    REQUIRE(end != std::string_view::npos);
    return source.substr(begin, end - begin);
}

void RequireBefore(std::string_view body, std::string_view first,
                   std::initializer_list<std::string_view> later) {
    const auto first_pos = body.find(first);
    CAPTURE(first);
    REQUIRE(first_pos != std::string_view::npos);
    for (const std::string_view step : later) {
        CAPTURE(step);
        const auto step_pos = body.find(step);
        REQUIRE(step_pos != std::string_view::npos);
        CHECK(first_pos < step_pos);
    }
}

}

TEST_CASE("Vulkan pipelines validate descriptors before any write-side preparation",
          "[vk_texel_buffer_range]") {
    const std::string graphics = ReadVideoCoreSource("renderer_vulkan/vk_graphics_pipeline.cpp");
    const auto draw = FunctionBody(graphics, "bool GraphicsPipeline::ConfigureImpl(bool is_indexed)");
    const std::initializer_list<std::string_view> write_side{
        "CommitImageViews",        "RequestOutsideRenderPassOperationContext",
        "BindHostGeometryBuffers", "BindHostStageBuffers",
        "PushImageDescriptors",    "UpdateRenderTargets"};
    RequireBefore(draw, "descriptor_buffer_ring.CanAllocate", write_side);
    RequireBefore(draw, "CanBindStageTextureBuffers", write_side);
    CHECK(graphics.find("Failed to reserve descriptor memory") == std::string::npos);

    const std::string compute = ReadVideoCoreSource("renderer_vulkan/vk_compute_pipeline.cpp");
    const auto dispatch = FunctionBody(compute, "bool ComputePipeline::Configure(");
    RequireBefore(dispatch, "descriptor_buffer_ring.CanAllocate",
                  {"Acquire(", "BindHostComputeBuffers", "PushImageDescriptors"});
    RequireBefore(dispatch, "CanBindComputeTextureBuffers",
                  {"CommitImageViews", "BindHostComputeBuffers", "PushImageDescriptors"});
    CHECK(compute.find("Failed to reserve descriptor memory") == std::string::npos);
}

TEST_CASE("Vulkan graphics draws allocate descriptors and recheck geometry only through one helper",
          "[vk_texel_buffer_range][geometry_rebind]") {
    const std::string graphics = ReadVideoCoreSource("renderer_vulkan/vk_graphics_pipeline.cpp");
    const auto count = [&](std::string_view needle) {
        size_t found{};
        for (auto pos = graphics.find(needle); pos != std::string::npos;
             pos = graphics.find(needle, pos + 1)) {
            ++found;
        }
        return found;
    };
    CHECK(count("AllocateDrawDescriptorsThenRebindGeometry(") == 1);
    CHECK(count("descriptor_buffer_ring.Allocate(") == 0);
    CHECK(count("RebindHostGeometryBuffersIfSubmitted(") == 0);
    CHECK(count("CurrentTick()") == 1);
    const auto configure =
        FunctionBody(graphics, "bool GraphicsPipeline::ConfigureImpl(bool is_indexed)");
    RequireBefore(configure, "const u64 geometry_tick = scheduler.CurrentTick();",
                  {"BindHostGeometryBuffers("});
    const auto draw = FunctionBody(graphics, "bool GraphicsPipeline::ConfigureDraw(");
    CHECK(draw.find("is_indexed, geometry_tick,") != std::string_view::npos);
    RequireBefore(draw, "AllocateDrawDescriptorsThenRebindGeometry(",
                  {"RequestRenderpass(", "scheduler.Record("});
}

TEST_CASE("The push-descriptor diagnostic env changes nothing on hardware drivers",
          "[vk_texel_buffer_range][descriptor_ring_diagnostic]") {
    for (const auto driver : {VK_DRIVER_ID_MESA_RADV, VK_DRIVER_ID_AMD_PROPRIETARY,
                              VK_DRIVER_ID_AMD_OPEN_SOURCE, VK_DRIVER_ID_NVIDIA_PROPRIETARY,
                              VK_DRIVER_ID_MESA_NVK, VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA,
                              VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, VK_DRIVER_ID_MESA_TURNIP,
                              VK_DRIVER_ID_QUALCOMM_PROPRIETARY, VK_DRIVER_ID_ARM_PROPRIETARY}) {
        CAPTURE(driver);
        CHECK_FALSE(Vulkan::DropsPushDescriptorsForRingDiagnostic(driver, true, "1"));
        CHECK_FALSE(Vulkan::DropsPushDescriptorsForRingDiagnostic(driver, true, nullptr));
    }
    CHECK(Vulkan::DropsPushDescriptorsForRingDiagnostic(VK_DRIVER_ID_MESA_LLVMPIPE, true, "1"));
    CHECK(Vulkan::DropsPushDescriptorsForRingDiagnostic(VK_DRIVER_ID_MESA_LLVMPIPE, true, ""));
    CHECK_FALSE(
        Vulkan::DropsPushDescriptorsForRingDiagnostic(VK_DRIVER_ID_MESA_LLVMPIPE, true, nullptr));
    CHECK_FALSE(
        Vulkan::DropsPushDescriptorsForRingDiagnostic(VK_DRIVER_ID_MESA_LLVMPIPE, false, "1"));

    const std::string device = ReadVideoCoreSource("vulkan_common/vulkan_device.cpp");
    const auto count = [&](std::string_view needle) {
        size_t found{};
        for (auto pos = device.find(needle); pos != std::string::npos;
             pos = device.find(needle, pos + 1)) {
            ++found;
        }
        return found;
    };
    CHECK(count("std::getenv(\"EDEN_NX2_NO_PUSH_DESCRIPTORS\")") == 1);
    const auto gate = device.find(
        "if (DropsPushDescriptorsForRingDiagnostic(GetDriverID(), extensions.push_descriptor,");
    REQUIRE(gate != std::string::npos);
    CHECK(device.find("std::getenv(\"EDEN_NX2_NO_PUSH_DESCRIPTORS\")", gate) - gate < 160);
}
