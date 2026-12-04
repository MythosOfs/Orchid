// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "common/common_types.h"
#include "video_core/surface.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/types.h"
#include "video_core/texture_cache/util.h"

namespace {

using VideoCommon::ImageCopy;
using VideoCommon::ImageInfo;
using VideoCore::Surface::PixelFormat;

constexpr u32 Side = 8192;
constexpr s32 Levels = 12;
constexpr s32 Layers = 68;

ImageInfo ArrayInfo(PixelFormat format, u32 side, s32 levels, s32 layers) {
    ImageInfo info{};
    info.type = VideoCommon::ImageType::e2D;
    info.format = format;
    info.size = {side, side, 1};
    info.block = {0, 4, 0};
    info.resources = {levels, layers};
    info.layer_stride = VideoCommon::CalculateLayerStride(info);
    return info;
}

u32 LevelSide(u32 side, s32 level) {
    return std::max(side >> level, 1U);
}

ImageCopy LevelCopy(s32 src_level, s32 dst_level, s32 base_layer, s32 num_layers, u32 side) {
    return ImageCopy{
        .src_subresource = {src_level, base_layer, num_layers},
        .dst_subresource = {dst_level, base_layer, num_layers},
        .src_offset = {0, 0, 0},
        .dst_offset = {0, 0, 0},
        .extent = {side, side, 1},
    };
}

bool InsideHost(const VideoCommon::SubresourceLayers& sub, s32 host_levels, s32 layers) {
    return sub.base_level >= 0 && sub.base_level < host_levels && sub.base_layer >= 0 &&
           sub.num_layers > 0 && sub.base_layer + sub.num_layers <= layers;
}

}

TEST_CASE("HostImageCopies remaps full-level copies between trimmed BC6H arrays",
          "[video_core][texture_cache][trimmed_copies]") {
    const ImageInfo info = ArrayInfo(PixelFormat::BC6H_UFLOAT, Side, Levels, Layers);
    constexpr u32 src_offset = 2;
    constexpr u32 dst_offset = 3;
    std::vector<ImageCopy> copies;
    for (s32 level = 0; level < Levels; ++level) {
        copies.push_back(LevelCopy(level, level, 0, Layers, LevelSide(Side, level)));
    }
    const auto host = VideoCommon::HostImageCopies(copies, info, src_offset, info, dst_offset);

    REQUIRE(host.size() == Levels - dst_offset);
    s32 lowest_layer = Layers;
    s32 end_layer = 0;
    for (size_t i = 0; i < host.size(); ++i) {
        const ImageCopy& copy = host[i];
        const s32 guest_level = static_cast<s32>(i + dst_offset);
        CHECK(copy.src_subresource.base_level == guest_level - static_cast<s32>(src_offset));
        CHECK(copy.dst_subresource.base_level == guest_level - static_cast<s32>(dst_offset));
        CHECK(InsideHost(copy.src_subresource, Levels - src_offset, Layers));
        CHECK(InsideHost(copy.dst_subresource, Levels - dst_offset, Layers));
        const u32 src_side = LevelSide(Side >> src_offset, copy.src_subresource.base_level);
        const u32 dst_side = LevelSide(Side >> dst_offset, copy.dst_subresource.base_level);
        CHECK(copy.extent.width == src_side);
        CHECK(copy.extent.height == src_side);
        CHECK(copy.extent.width == dst_side);
        lowest_layer = std::min(lowest_layer, copy.dst_subresource.base_layer);
        end_layer = std::max(end_layer,
                             copy.dst_subresource.base_layer + copy.dst_subresource.num_layers);
    }
    CHECK(lowest_layer == 0);
    CHECK(end_layer == Layers);
}

TEST_CASE("HostImageCopies drops copies outside the trimmed image's subresources",
          "[video_core][texture_cache][trimmed_copies]") {
    const ImageInfo info = ArrayInfo(PixelFormat::BC6H_UFLOAT, Side, Levels, Layers);
    const ImageCopy invalid = GENERATE(
        LevelCopy(Levels, 5, 0, 1, 1), LevelCopy(5, Levels, 0, 1, 1),
        LevelCopy(3, 3, Layers - 4, 8, LevelSide(Side, 3)),
        LevelCopy(3, 3, -1, 1, LevelSide(Side, 3)), LevelCopy(3, 3, 0, 0, LevelSide(Side, 3)),
        LevelCopy(3, 3, 0, 1, LevelSide(Side, 2)), [] {
            ImageCopy copy = LevelCopy(3, 3, 0, 1, 16);
            copy.src_offset = {static_cast<s32>(LevelSide(Side, 3)) - 8, 0, 0};
            return copy;
        }(),
        [] {
            ImageCopy copy = LevelCopy(3, 3, 0, 1, 16);
            copy.dst_offset = {0, static_cast<s32>(LevelSide(Side, 3)) - 8, 0};
            return copy;
        }(),
        [] {
            ImageCopy copy = LevelCopy(3, 3, 0, 1, 16);
            copy.src_offset = {-4, 0, 0};
            return copy;
        }(),
        [] {
            ImageCopy copy = LevelCopy(3, 3, 0, 1, 16);
            copy.dst_offset = {0, -4, 0};
            return copy;
        }(),
        LevelCopy(-1, 3, 0, 1, 16), LevelCopy(3, -1, 0, 1, 16),
        LevelCopy(Levels - 1, Levels - 1, 0, 1, 1), LevelCopy(Levels - 3, Levels - 3, 0, 1, 2),
        [] {
            ImageCopy copy = LevelCopy(3, 3, 0, 1, 16);
            copy.src_offset = {2, 0, 0};
            return copy;
        }(),
        [] {
            ImageCopy copy = LevelCopy(3, 3, 0, 1, 16);
            copy.dst_offset = {0, 6, 0};
            return copy;
        }());
    const std::vector<ImageCopy> copies{invalid};

    CHECK(VideoCommon::HostImageCopies(copies, info, 2, info, 3).empty());
    CHECK(VideoCommon::HostImageCopies(copies, info, 2, info, 0).empty());
}

TEST_CASE("HostImageCopies keeps legal edge copies of the smallest BC6H levels",
          "[video_core][texture_cache][trimmed_copies]") {
    const ImageInfo info = ArrayInfo(PixelFormat::BC6H_UFLOAT, Side, 14, Layers);
    const s32 level = GENERATE(9, 11, 12, 13);
    const u32 side = LevelSide(Side, level);
    const u32 extent = std::min(side, 8U);
    const s32 offset = static_cast<s32>(side - extent);
    ImageCopy copy = LevelCopy(level, level, Layers - 1, 1, extent);
    copy.src_offset = {offset, offset, 0};
    copy.dst_offset = {offset, offset, 0};
    const std::vector<ImageCopy> copies{copy};
    const auto host = VideoCommon::HostImageCopies(copies, info, 2, info, 2);

    REQUIRE(host.size() == 1);
    CHECK(host[0].src_subresource.base_level == level - 2);
    CHECK(host[0].extent.width == extent);
    CHECK(host[0].dst_offset.x == offset);
}

TEST_CASE("HostImageCopies drops BC6H copies Vulkan rejects at the smallest levels",
          "[video_core][texture_cache][trimmed_copies]") {
    const ImageInfo info = ArrayInfo(PixelFormat::BC6H_UFLOAT, Side, 14, Layers);
    const auto [level, extent] = GENERATE(table<s32, u32>({{12, 4}, {12, 1}, {13, 4}, {11, 2}}));
    const std::vector<ImageCopy> copies{LevelCopy(level, level, 0, 1, extent)};

    CHECK(VideoCommon::HostImageCopies(copies, info, 2, info, 2).empty());
}

TEST_CASE("HostImageCopies scales the extent between BC6H and 16-byte texels",
          "[video_core][texture_cache][trimmed_copies]") {
    const ImageInfo bc6h = ArrayInfo(PixelFormat::BC6H_UFLOAT, Side, Levels, Layers);
    const ImageInfo raw = ArrayInfo(PixelFormat::R32G32B32A32_UINT, Side / 16, 10, Layers);
    const u32 blocks = LevelSide(Side, 2) / 4;
    REQUIRE(blocks == LevelSide(raw.size.width, 0));

    const std::vector<ImageCopy> into_raw{LevelCopy(2, 0, 0, Layers, LevelSide(Side, 2))};
    const auto host = VideoCommon::HostImageCopies(into_raw, bc6h, 2, raw, 0);
    REQUIRE(host.size() == 1);
    CHECK(host[0].src_subresource.base_level == 0);
    CHECK(host[0].dst_subresource.base_level == 0);
    CHECK(host[0].extent.width == LevelSide(Side, 2));

    const std::vector<ImageCopy> from_raw{LevelCopy(0, 2, 0, Layers, blocks)};
    CHECK(VideoCommon::HostImageCopies(from_raw, raw, 0, bc6h, 2).size() == 1);

    const std::vector<ImageCopy> too_wide{LevelCopy(2, 1, 0, Layers, LevelSide(Side, 2))};
    CHECK(VideoCommon::HostImageCopies(too_wide, bc6h, 2, raw, 0).empty());

    const ImageInfo bc6h_full = ArrayInfo(PixelFormat::BC6H_UFLOAT, Side, 14, Layers);
    const std::vector<ImageCopy> into_last_block{LevelCopy(9, 13, 0, Layers, 1)};
    CHECK(VideoCommon::HostImageCopies(into_last_block, raw, 0, bc6h_full, 2).size() == 1);
}

TEST_CASE("HostImageCopies leaves ASTC copies inside the trimmed levels unchanged",
          "[video_core][texture_cache][trimmed_copies]") {
    const ImageInfo info = ArrayInfo(PixelFormat::ASTC_2D_8X8_UNORM, Side, Levels, Layers);
    ImageCopy copy = LevelCopy(5, 5, 7, 3, 64);
    copy.src_offset = {8, 16, 0};
    const s32 edge = static_cast<s32>(LevelSide(Side, 5)) - 64;
    copy.dst_offset = {edge, edge, 0};
    const std::vector<ImageCopy> copies{
        copy, LevelCopy(Levels - 1, Levels - 1, 0, Layers, LevelSide(Side, Levels - 1))};
    const auto host = VideoCommon::HostImageCopies(copies, info, 2, info, 2);

    REQUIRE(host.size() == 2);
    CHECK(host[0].src_subresource.base_level == 3);
    CHECK(host[0].dst_subresource.base_level == 3);
    CHECK(host[0].src_subresource.base_layer == 7);
    CHECK(host[0].src_subresource.num_layers == 3);
    CHECK(host[0].src_offset.x == 8);
    CHECK(host[0].dst_offset.y == edge);
    CHECK(host[0].extent.width == 64);
    CHECK(host[1].src_subresource.base_level == Levels - 3);
}

TEST_CASE("HostImageCopies passes rescaled copies between untrimmed images through",
          "[video_core][texture_cache][trimmed_copies]") {
    const ImageInfo info = ArrayInfo(PixelFormat::R32G32B32A32_UINT, 256, 1, 4);
    const std::vector<ImageCopy> copies{LevelCopy(0, 0, 0, 4, 512), LevelCopy(0, 0, 3, 1, 384)};
    const auto host = VideoCommon::HostImageCopies(copies, info, 0, info, 0);

    REQUIRE(host.size() == copies.size());
    for (size_t i = 0; i < host.size(); ++i) {
        CHECK(host[i].src_subresource.base_level == 0);
        CHECK(host[i].dst_subresource.base_layer == copies[i].dst_subresource.base_layer);
        CHECK(host[i].extent.width == copies[i].extent.width);
    }
}

TEST_CASE("The trimmed BC6H array stages each layer's remaining mip chain",
          "[video_core][texture_cache][trimmed_copies]") {
    const ImageInfo info = ArrayInfo(PixelFormat::BC6H_UFLOAT, Side, Levels, Layers);
    const s32 offset = GENERATE(2, 3);
    const ImageInfo trimmed = VideoCommon::TrimmedLevelsInfo(info, offset);

    u64 bytes = 0;
    for (s32 level = offset; level < Levels; ++level) {
        const u64 blocks = (LevelSide(Side, level) + 3) / 4;
        bytes += blocks * blocks * 16;
    }
    CHECK(trimmed.size.width == LevelSide(Side, offset));
    CHECK(trimmed.resources.levels == Levels - offset);
    CHECK(trimmed.resources.layers == Layers);
    CHECK(VideoCommon::CalculateUnswizzledSizeBytes(trimmed) == bytes * Layers);
    CHECK(trimmed.layer_stride >= bytes);
    CHECK(trimmed.layer_stride < info.layer_stride);
}
