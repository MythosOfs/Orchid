// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstring>
#include <numeric>
#include <span>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "core/hle/service/nvdrv/devices/ioctl_serialization.h"
#include "video_core/dma_pusher.h"

namespace {

using namespace Service::Nvidia;
using namespace Service::Nvidia::Devices;

struct Params {
    u32 count;
    u32 sum;
};

struct FakeDevice {
    std::vector<u32> seen;
    int extra = 0;

    NvResult Submit(Params& params, std::span<u32> entries, int tag) {
        seen.assign(entries.begin(), entries.end());
        extra = tag;
        params.count = static_cast<u32>(entries.size());
        params.sum = std::accumulate(entries.begin(), entries.end(), 0u);
        for (auto& entry : entries) {
            entry += 1000;
        }
        return NvResult::Success;
    }

    NvResult SubmitInline(Params& params, std::span<const u32> entries, int tag) {
        seen.assign(entries.begin(), entries.end());
        extra = tag;
        params.count = static_cast<u32>(entries.size());
        return NvResult::Success;
    }
};

std::vector<u8> MakeInput(size_t entries) {
    std::vector<u8> bytes(sizeof(Params) + entries * sizeof(u32));
    for (size_t i = 0; i < entries; ++i) {
        const u32 value = static_cast<u32>(i * 7 + 1);
        std::memcpy(bytes.data() + sizeof(Params) + i * sizeof(u32), &value, sizeof(value));
    }
    return bytes;
}

std::vector<u32> Expected(size_t entries) {
    std::vector<u32> values(entries);
    for (size_t i = 0; i < entries; ++i) {
        values[i] = static_cast<u32>(i * 7 + 1);
    }
    return values;
}

template <size_t InputCapacity>
void CheckFixedVariable() {
    for (const size_t entries : {size_t{0}, size_t{1}, size_t{3}, size_t{4}, size_t{5}, size_t{9}}) {
        CAPTURE(InputCapacity, entries);
        const auto input = MakeInput(entries);
        std::vector<u8> output(input.size(), 0xCD);
        FakeDevice device;
        REQUIRE(WrapFixedVariable<InputCapacity>(&device, &FakeDevice::Submit, input, output, 42) ==
                NvResult::Success);
        REQUIRE(device.seen == Expected(entries));
        REQUIRE(device.extra == 42);

        Params params{};
        std::memcpy(&params, output.data(), sizeof(params));
        REQUIRE(params.count == entries);
        const auto expected = Expected(entries);
        REQUIRE(params.sum == std::accumulate(expected.begin(), expected.end(), 0u));
        for (size_t i = 0; i < entries; ++i) {
            u32 written;
            std::memcpy(&written, output.data() + sizeof(Params) + i * sizeof(u32), sizeof(written));
            REQUIRE(written == expected[i] + 1000);
        }
    }
}

template <size_t InputCapacity>
void CheckFixedInlIn() {
    for (const size_t entries : {size_t{0}, size_t{2}, size_t{4}, size_t{5}, size_t{11}}) {
        CAPTURE(InputCapacity, entries);
        const auto with_header = MakeInput(entries);
        const std::span<const u8> fixed{with_header.data(), sizeof(Params)};
        const std::span<const u8> inline_input{with_header.data() + sizeof(Params),
                                               entries * sizeof(u32)};
        std::vector<u8> output(sizeof(Params));
        FakeDevice device;
        REQUIRE(WrapFixedInlIn<InputCapacity>(&device, &FakeDevice::SubmitInline, fixed,
                                              inline_input, output, 7) == NvResult::Success);
        REQUIRE(device.seen == Expected(entries));
        REQUIRE(device.extra == 7);
        Params params{};
        std::memcpy(&params, output.data(), sizeof(params));
        REQUIRE(params.count == entries);
    }
}

}

TEST_CASE("Inline ioctl input buffers pass every entry and write them back", "[ioctl_serialization]") {
    CheckFixedVariable<0>();
    CheckFixedVariable<4>();
}

TEST_CASE("Inline ioctl inline-input buffers pass every entry", "[ioctl_serialization]") {
    CheckFixedInlIn<0>();
    CheckFixedInlIn<4>();
}

TEST_CASE("Default-initialised command lists own the requested header count",
          "[ioctl_serialization]") {
    for (const size_t entries : {size_t{0}, size_t{1}, size_t{512}, size_t{513}}) {
        CAPTURE(entries);
        Tegra::CommandList list(entries, boost::container::default_init);
        REQUIRE(list.command_lists.size() == entries);
        REQUIRE(list.prefetch_command_list.empty());
    }
}
