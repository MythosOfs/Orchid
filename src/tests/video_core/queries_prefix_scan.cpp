// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "common/dynamic_library.h"
#include "video_core/host_shaders/queries_prefix_scan_sum_comp_spv.h"
#include "video_core/host_shaders/queries_prefix_scan_sum_nosubgroups_comp_spv.h"
#include "queries_prefix_scan_sum_nosubgroups_permuted_comp_spv.h"
#include "queries_prefix_scan_sum_permuted_comp_spv.h"
#include "video_core/renderer_vulkan/vk_compute_pass.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_instance.h"
#include "video_core/vulkan_common/vulkan_library.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace {

using namespace Vulkan;

constexpr u64 GUARD = 0x6a6a'6a6a'6a6a'6a6aULL;
constexpr size_t DISPATCH_SIZE = QueriesPrefixScanPass::DISPATCH_SIZE;

struct PushConstants {
    u32 min_accumulation_base;
    u32 max_accumulation_base;
    u32 accumulation_limit;
    u32 buffer_offset;
};

struct Lavapipe {
    std::shared_ptr<Common::DynamicLibrary> library = OpenLibrary();
    vk::InstanceDispatch dld{};
    vk::Instance instance;
    std::optional<Device> device;
    std::optional<MemoryAllocator> allocator;

    Lavapipe() {
        if (!library->IsOpen()) {
            return;
        }
        try {
            instance = CreateInstance(*library, dld, VK_API_VERSION_1_1);
            for (const VkPhysicalDevice handle : instance.EnumeratePhysicalDevices()) {
                const vk::PhysicalDevice physical(handle, dld);
                if (physical.GetProperties().deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) {
                    device.emplace(*instance, physical, VK_NULL_HANDLE, dld);
                    allocator.emplace(*device);
                    return;
                }
            }
        } catch (const vk::Exception&) {
            device.reset();
        }
    }

    static Lavapipe& Get() {
        static Lavapipe lavapipe;
        return lavapipe;
    }

    vk::Buffer HostBuffer(std::span<const u64> values) const {
        vk::Buffer buffer = allocator->CreateBuffer(
            VkBufferCreateInfo{
                .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .size = values.size_bytes(),
                .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                .queueFamilyIndexCount = 0,
                .pQueueFamilyIndices = nullptr,
            },
            MemoryUsage::Download);
        std::memcpy(buffer.Mapped().data(), values.data(), values.size_bytes());
        buffer.Flush();
        return buffer;
    }
};

struct ScanResult {
    std::vector<u64> output;
    u64 accumulation;
};

ScanResult Dispatch(std::span<const u32> code, const std::vector<u64>& input, size_t first,
                    size_t count, size_t bound, u64 accumulation) {
    Lavapipe& lavapipe = Lavapipe::Get();
    const Device& device = *lavapipe.device;
    const vk::Device& dld = device.GetLogical();
    REQUIRE(first * sizeof(u64) % device.GetStorageBufferAlignment() == 0);

    const std::vector<u64> guards(input.size(), GUARD);
    const std::array<u64, 1> start{accumulation};
    vk::Buffer src = lavapipe.HostBuffer(input);
    vk::Buffer dst = lavapipe.HostBuffer(guards);
    vk::Buffer acc = lavapipe.HostBuffer(start);

    std::array<VkDescriptorSetLayoutBinding, 3> bindings{};
    for (u32 i = 0; i < bindings.size(); i++) {
        bindings[i] = {
            .binding = i,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
            .pImmutableSamplers = nullptr,
        };
    }
    const vk::DescriptorSetLayout set_layout = dld.CreateDescriptorSetLayout({
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .bindingCount = static_cast<u32>(bindings.size()),
        .pBindings = bindings.data(),
    });
    const size_t dispatches = (count + DISPATCH_SIZE - 1) / DISPATCH_SIZE;
    const VkDescriptorPoolSize pool_size{
        .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = static_cast<u32>(3 * dispatches),
    };
    const vk::DescriptorPool pool = dld.CreateDescriptorPool({
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .maxSets = static_cast<u32>(dispatches),
        .poolSizeCount = 1,
        .pPoolSizes = &pool_size,
    });
    const std::vector<VkDescriptorSetLayout> set_layouts(dispatches, *set_layout);
    const vk::DescriptorSets sets = pool.Allocate({
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .pNext = nullptr,
        .descriptorPool = *pool,
        .descriptorSetCount = static_cast<u32>(dispatches),
        .pSetLayouts = set_layouts.data(),
    });
    const VkPushConstantRange push_range{
        .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        .offset = 0,
        .size = sizeof(PushConstants),
    };
    const vk::PipelineLayout layout = dld.CreatePipelineLayout({
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .setLayoutCount = 1,
        .pSetLayouts = set_layout.address(),
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push_range,
    });
    const vk::ShaderModule shader = BuildShader(device, code);
    const vk::Pipeline pipeline = dld.CreateComputePipeline({
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .stage{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = *shader,
            .pName = "main",
            .pSpecializationInfo = nullptr,
        },
        .layout = *layout,
        .basePipelineHandle = VK_NULL_HANDLE,
        .basePipelineIndex = 0,
    });
    const vk::CommandPool command_pool = dld.CreateCommandPool({
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .queueFamilyIndex = device.GetGraphicsFamily(),
    });
    const vk::CommandBuffers cmdbufs = command_pool.Allocate(1, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    const vk::CommandBuffer cmdbuf{cmdbufs[0], device.GetDispatchLoader()};
    cmdbuf.Begin({
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .pNext = nullptr,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        .pInheritanceInfo = nullptr,
    });
    cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);
    static constexpr VkMemoryBarrier compute_barrier{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .dstAccessMask =
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT,
    };
    for (size_t dispatch = 0; dispatch < dispatches; dispatch++) {
        const size_t offset = dispatch * DISPATCH_SIZE;
        const size_t runs = std::min(count - offset, DISPATCH_SIZE);
        const std::array<VkDescriptorBufferInfo, 3> infos{{
            {*src, first * sizeof(u64), bound * sizeof(u64)},
            {*dst, first * sizeof(u64), bound * sizeof(u64)},
            {*acc, 0, sizeof(u64)},
        }};
        std::array<VkWriteDescriptorSet, 3> writes{};
        for (u32 i = 0; i < writes.size(); i++) {
            writes[i] = {
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext = nullptr,
                .dstSet = sets[dispatch],
                .dstBinding = i,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pImageInfo = nullptr,
                .pBufferInfo = &infos[i],
                .pTexelBufferView = nullptr,
            };
        }
        dld.UpdateDescriptorSets(writes, {});
        cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *layout, 0, sets[dispatch], {});
        cmdbuf.PushConstants(*layout, VK_SHADER_STAGE_COMPUTE_BIT,
                             PushConstants{
                                 .min_accumulation_base = static_cast<u32>(count),
                                 .max_accumulation_base = static_cast<u32>(count),
                                 .accumulation_limit = static_cast<u32>(runs - 1),
                                 .buffer_offset = static_cast<u32>(offset),
                             });
        cmdbuf.Dispatch(1, 1, 1);
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0,
                               compute_barrier);
    }
    cmdbuf.End();
    const vk::Fence fence = dld.CreateFence({
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
    });
    const VkSubmitInfo submit{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .pNext = nullptr,
        .waitSemaphoreCount = 0,
        .pWaitSemaphores = nullptr,
        .pWaitDstStageMask = nullptr,
        .commandBufferCount = 1,
        .pCommandBuffers = cmdbuf.address(),
        .signalSemaphoreCount = 0,
        .pSignalSemaphores = nullptr,
    };
    REQUIRE(device.GetGraphicsQueue().Submit(submit, *fence) == VK_SUCCESS);
    fence.Wait();

    dst.Invalidate();
    acc.Invalidate();
    ScanResult result{std::vector<u64>(input.size()), 0};
    std::memcpy(result.output.data(), dst.Mapped().data(), input.size() * sizeof(u64));
    std::memcpy(&result.accumulation, acc.Mapped().data(), sizeof(u64));
    return result;
}

void CheckScan(std::span<const u32> code, const std::vector<u64>& segment, size_t first,
               u64 accumulation, bool bind_guard_space = false) {
    std::vector<u64> input(first + segment.size() + DISPATCH_SIZE, GUARD);
    std::copy(segment.begin(), segment.end(), input.begin() + first);
    const size_t bound = bind_guard_space ? input.size() - first : segment.size();
    const ScanResult result = Dispatch(code, input, first, segment.size(), bound, accumulation);

    u64 prefix = accumulation;
    size_t wrong = 0;
    for (size_t i = 0; i < input.size(); i++) {
        const bool active = i >= first && i < first + segment.size();
        if (active) {
            prefix += input[i];
        }
        const u64 expected = active ? prefix : GUARD;
        if (result.output[i] != expected) {
            if (wrong++ == 0) {
                INFO("first wrong slot " << i << " of " << input.size() << ", segment at " << first
                                         << " with " << segment.size() << " slots");
                CHECK(result.output[i] == expected);
            }
        }
    }
    CHECK(wrong == 0);
    CHECK(result.accumulation == prefix);
}

std::vector<u64> Ones(size_t count) {
    return std::vector<u64>(count, 1);
}

std::vector<u64> Random(size_t count, u32 seed) {
    std::mt19937 random{seed};
    std::vector<u64> values(count);
    for (u64& value : values) {
        value = random() % 4 == 0 ? 0xffff'ffffULL : random() % 1000;
    }
    return values;
}

void CheckShader(std::span<const u32> code) {
    const size_t alignment = Lavapipe::Get().device->GetStorageBufferAlignment() / sizeof(u64);
    const size_t first = std::max<size_t>(alignment, 1) * 16;
    SECTION("65 one-sample slots cross the first subgroup boundary") {
        CheckScan(code, Ones(65), 0, 0);
    }
    SECTION("2048 one-sample slots fill a whole dispatch") {
        CheckScan(code, Ones(2048), 0, 0);
    }
    SECTION("a 257-slot segment leaves its neighbours' guard slots alone") {
        CheckScan(code, Random(257, 1), first, 0);
    }
    SECTION("a 257-slot segment bound with its guard space writes only its own slots") {
        CheckScan(code, Random(257, 1), first, 0, true);
    }
    SECTION("a nonzero accumulator with 64-bit carries starts every prefix") {
        CheckScan(code, Random(1000, 2), first, 0xffff'fff0ULL);
    }
    SECTION("two dispatches carry the accumulator across the chunk") {
        CheckScan(code, Random(DISPATCH_SIZE + 300, 3), first, 0x1'0000'0005ULL);
    }
}

}

TEST_CASE("Queries prefix scan shaders match a prefix-count oracle on lavapipe",
          "[video_core][query_cache][lavapipe]") {
    Lavapipe& lavapipe = Lavapipe::Get();
    if (!lavapipe.device) {
        SKIP("no lavapipe Vulkan device");
    }
    SECTION("subgroup shader") {
        const Device& device = *lavapipe.device;
        if (!device.IsSubgroupFeatureSupported(VK_SUBGROUP_FEATURE_ARITHMETIC_BIT) ||
            !device.IsSubgroupFeatureSupported(VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT)) {
            SKIP("lavapipe lacks the subgroup features of the subgroup shader");
        }
        CheckShader(QUERIES_PREFIX_SCAN_SUM_COMP_SPV);
    }
    SECTION("subgroup shader with adjacent local IDs swapped against their lanes") {
        const Device& device = *lavapipe.device;
        if (!device.IsSubgroupFeatureSupported(VK_SUBGROUP_FEATURE_ARITHMETIC_BIT) ||
            !device.IsSubgroupFeatureSupported(VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT)) {
            SKIP("lavapipe lacks the subgroup features of the subgroup shader");
        }
        CheckShader(QUERIES_PREFIX_SCAN_SUM_PERMUTED_COMP_SPV);
    }
    SECTION("fallback shader without subgroups") {
        CheckShader(QUERIES_PREFIX_SCAN_SUM_NOSUBGROUPS_COMP_SPV);
    }
    SECTION("fallback shader with adjacent local IDs swapped against their lanes") {
        CheckShader(QUERIES_PREFIX_SCAN_SUM_NOSUBGROUPS_PERMUTED_COMP_SPV);
    }
}
