// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstdlib>
#include <memory>
#include <optional>

#include <catch2/catch_test_macros.hpp>

#include "video_core/renderer_vulkan/vk_state_tracker.h"

#include "common/dynamic_library.h"
#include "common/literals.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/vulkan_common/vma.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_instance.h"
#include "video_core/vulkan_common/vulkan_library.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace {

using namespace Vulkan;
using namespace Common::Literals;

constexpr size_t HELD = 40_MiB;
constexpr size_t NEXT = 48_MiB;

struct SmallLavapipe {
    std::shared_ptr<Common::DynamicLibrary> library = OpenLibrary();
    vk::InstanceDispatch dld{};
    vk::Instance instance;
    std::optional<Device> device;
    std::optional<MemoryAllocator> allocator;
    StateTracker state_tracker;
    std::optional<Scheduler> scheduler;
    std::optional<StagingBufferPool> pool;

    SmallLavapipe() {
        if (!library->IsOpen()) {
            return;
        }
        instance = CreateInstance(*library, dld, VK_API_VERSION_1_1);
        for (const VkPhysicalDevice handle : instance.EnumeratePhysicalDevices()) {
            const vk::PhysicalDevice physical(handle, dld);
            if (physical.GetProperties().deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) {
                continue;
            }
            setenv("EDEN_NX2_VRAM_LIMIT_MIB", "192", 1);
            device.emplace(*instance, physical, VK_NULL_HANDLE, dld);
            unsetenv("EDEN_NX2_VRAM_LIMIT_MIB");
            allocator.emplace(*device);
            scheduler.emplace(*device, state_tracker);
            pool.emplace(*device, *allocator, *scheduler);
            return;
        }
    }

    ~SmallLavapipe() {
        if (scheduler) {
            scheduler->Finish();
        }
    }

    VkDeviceSize AllocatedBytes() const {
        std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> budgets{};
        vmaGetHeapBudgets(device->GetAllocator(), budgets.data());
        VkDeviceSize bytes = 0;
        for (const VmaBudget& budget : budgets) {
            bytes += budget.statistics.allocationBytes;
        }
        return bytes;
    }
};

}

TEST_CASE("Staging OOM: idle staging buffers are freed for a request that does not fit",
          "[video_core][vulkan][staging_oom]") {
    SmallLavapipe lavapipe;
    if (!lavapipe.pool) {
        SKIP("lavapipe is not available");
    }
    StagingBufferPool& pool = *lavapipe.pool;
    const VkDeviceSize empty = lavapipe.AllocatedBytes();
    const StagingBufferRef held = pool.Request(HELD, MemoryUsage::Upload);
    REQUIRE(held.buffer != pool.StreamBuf());
    lavapipe.scheduler->Finish();

    const StagingBufferRef next = pool.Request(NEXT, MemoryUsage::Upload);
    CHECK(next.buffer != pool.StreamBuf());
    CHECK(next.mapped_span.size() == NEXT);
    CHECK(lavapipe.AllocatedBytes() - empty < HELD + NEXT);
}

TEST_CASE("Staging OOM: a buffer handed out this tick survives and the upload uses the stream",
          "[video_core][vulkan][staging_oom]") {
    SmallLavapipe lavapipe;
    if (!lavapipe.pool) {
        SKIP("lavapipe is not available");
    }
    StagingBufferPool& pool = *lavapipe.pool;
    const StagingBufferRef held = pool.Request(HELD, MemoryUsage::Upload);
    REQUIRE(held.buffer != pool.StreamBuf());
    const VkDeviceSize before = lavapipe.AllocatedBytes();

    const StagingBufferRef next = pool.Request(NEXT, MemoryUsage::Upload);
    CHECK(next.buffer == pool.StreamBuf());
    CHECK(next.mapped_span.size() == NEXT);
    CHECK(lavapipe.AllocatedBytes() == before);

    lavapipe.scheduler->Finish();
    const StagingBufferRef again = pool.Request(HELD, MemoryUsage::Upload);
    CHECK(again.buffer == held.buffer);
}

TEST_CASE("Staging OOM: a download that cannot fit still throws",
          "[video_core][vulkan][staging_oom]") {
    SmallLavapipe lavapipe;
    if (!lavapipe.pool) {
        SKIP("lavapipe is not available");
    }
    StagingBufferPool& pool = *lavapipe.pool;
    const StagingBufferRef held = pool.Request(HELD, MemoryUsage::Upload);
    REQUIRE(held.buffer != pool.StreamBuf());
    CHECK_THROWS_AS(pool.Request(NEXT, MemoryUsage::Download), vk::Exception);
}
