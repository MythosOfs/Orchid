// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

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
