// SPDX-License-Identifier: GPL-3.0-or-later

#include <chrono>

#include <catch2/catch_test_macros.hpp>

#include "video_core/renderer_vulkan/vk_query_result_poll.h"

using Vulkan::PollQueryResults;
using namespace std::chrono_literals;

TEST_CASE("Query reads poll until the results are available", "[vk_query_result_poll]") {
    int reads = 0;
    const VkResult result = PollQueryResults(
        [&] { return ++reads < 4 ? VK_NOT_READY : VK_SUCCESS; }, [] { return true; }, 10s);
    CHECK(result == VK_SUCCESS);
    CHECK(reads == 4);
}

TEST_CASE("Query reads keep waiting while the GPU has not passed the submission",
          "[vk_query_result_poll]") {
    int reads = 0;
    const auto start = std::chrono::steady_clock::now();
    const VkResult result = PollQueryResults(
        [&] {
            ++reads;
            return std::chrono::steady_clock::now() - start < 30ms ? VK_NOT_READY : VK_SUCCESS;
        },
        [] { return false; }, 0ms);
    CHECK(result == VK_SUCCESS);
    CHECK(reads > 1);
}

TEST_CASE("Query reads give up once the GPU passed the submission for the timeout",
          "[vk_query_result_poll]") {
    int checks = 0;
    const auto start = std::chrono::steady_clock::now();
    const VkResult result = PollQueryResults(
        [&] { return std::chrono::steady_clock::now() - start < 2s ? VK_NOT_READY : VK_INCOMPLETE; },
        [&] { return ++checks >= 3; }, 20ms);
    CHECK(result == VK_TIMEOUT);
    CHECK(checks == 3);
    CHECK(std::chrono::steady_clock::now() - start >= 20ms);
}

TEST_CASE("Query read errors are returned without polling", "[vk_query_result_poll]") {
    int reads = 0;
    int checks = 0;
    const VkResult result = PollQueryResults(
        [&] {
            ++reads;
            return VK_ERROR_DEVICE_LOST;
        },
        [&] { return ++checks > 0; }, 0ms);
    CHECK(result == VK_ERROR_DEVICE_LOST);
    CHECK(reads == 1);
    CHECK(checks == 0);
}
