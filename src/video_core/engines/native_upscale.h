// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <optional>
#include <span>
#include "common/common_types.h"
#include "video_core/textures/texture.h"

namespace Tegra::Engines {

struct NativeUpscaleRegions {
    // Half-open coordinates; allocation dimensions stay unchanged for tiled addressing.
    std::array<u32, 4> source;
    std::array<u32, 4> destination;
};

// The formats the upscale stand-in can copy between (KeplerCompute::UpscaleInsteadOfNativeProgram
// maps exactly these to render target formats). An image of any other format in a program's
// constants, such as a compressed texture, is not its input or output.
constexpr bool IsNativeUpscaleFormat(Texture::TextureFormat format) {
    using Texture::TextureFormat;
    return format == TextureFormat::A2B10G10R10 || format == TextureFormat::A8B8G8R8 ||
           format == TextureFormat::B10G11R11 || format == TextureFormat::R16G16B16A16;
}

// The compact DLSS parameter layout of one-dimensional thread blocks has a dispatch header,
// followed by inclusive source/destination rectangles at 0x10/0x20. Words 1-3 repeat the grid;
// match them before using this layout. Word 0 is not the block width: Donkey Kong Bananza stores
// 128 with 128-thread blocks, Xenoblade Chronicles 2 stores 160 with 128-thread blocks.
inline std::optional<NativeUpscaleRegions> DecodeNativeUpscaleRegions(
    std::span<const u32> words, const std::array<u32, 3>& block, const std::array<u32, 3>& grid,
    const std::array<u32, 2>& source_size, const std::array<u32, 2>& destination_size) {
    if (words.size() < 12 || block[1] != 1 || block[2] != 1 ||
        !std::equal(grid.begin(), grid.end(), words.begin() + 1)) {
        return std::nullopt;
    }
    const auto rectangle = [](const u32* data, const std::array<u32, 2>& size)
        -> std::optional<std::array<u32, 4>> {
        if (data[0] > data[2] || data[1] > data[3] || data[2] >= size[0] || data[3] >= size[1]) {
            return std::nullopt;
        }
        return std::array<u32, 4>{data[0], data[1], data[2] + 1, data[3] + 1};
    };
    const auto source = rectangle(words.data() + 4, source_size);
    const auto destination = rectangle(words.data() + 8, destination_size);
    if (!source || !destination || (*destination)[2] - (*destination)[0] < (*source)[2] - (*source)[0] ||
        (*destination)[3] - (*destination)[1] < (*source)[3] - (*source)[1]) {
        return std::nullopt;
    }
    return NativeUpscaleRegions{*source, *destination};
}

inline void FindNativeSrgbDecode(std::span<const u32> code, bool& threshold, bool& exponent) {
    for (size_t word = 0; word + 1 < code.size(); word += 4) {
        const u32 opcode = code[word] & 0xfff, immediate = code[word + 1];
        threshold |= (opcode == 0x434 && immediate == 0x292d292d) ||
                     (opcode == 0x80b && immediate == 0x3d25aee6);
        exponent |= (opcode == 0x832 && immediate == 0x40cc40cc) ||
                    (opcode == 0x820 && immediate == 0x4019999a);
    }
}

} // namespace Tegra::Engines
