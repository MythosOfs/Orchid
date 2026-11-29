// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <chrono>
#include <optional>
#include <thread>

#include "video_core/vulkan_common/vulkan.h"

namespace Vulkan {

template <typename Read, typename GpuPassed>
[[nodiscard]] VkResult PollQueryResults(Read&& read, GpuPassed&& gpu_passed,
                                        std::chrono::steady_clock::duration timeout) {
    VkResult result = read();
    std::optional<std::chrono::steady_clock::time_point> passed_at;
    while (result == VK_NOT_READY) {
        if (!passed_at && gpu_passed()) {
            passed_at = std::chrono::steady_clock::now();
        }
        if (passed_at && std::chrono::steady_clock::now() - *passed_at > timeout) {
            return VK_TIMEOUT;
        }
        std::this_thread::yield();
        result = read();
    }
    return result;
}

}
