// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <cstdint>

namespace Vulkan {

[[nodiscard]] constexpr std::uint64_t ClampTexelBufferRange(
    std::uint64_t offset, std::uint64_t requested, std::uint64_t buffer_size,
    std::uint64_t alignment, std::uint32_t block_size, std::uint32_t texels_per_block,
    std::uint32_t max_elements) {
    if (offset >= buffer_size || alignment == 0 || offset % alignment != 0 ||
        block_size == 0 || texels_per_block == 0) {
        return 0;
    }
    const auto blocks = (std::min)({requested / block_size, (buffer_size - offset) / block_size,
                                    std::uint64_t{max_elements / texels_per_block}});
    return blocks * block_size;
}

inline constexpr std::uint64_t NullTexelBufferSize = 16;

enum class TexelBufferSource { Guest, NullDescriptor, Dummy, None };

struct TexelBufferRequest {
    bool unmapped;
    bool descriptor_buffer;
    bool null_descriptor;
    bool format_supported;
    std::uint64_t offset;
    std::uint64_t size;
    std::uint64_t buffer_size;
    std::uint64_t address;
    std::uint64_t dummy_address;
    std::uint64_t alignment;
    std::uint32_t block_size;
    std::uint32_t texels_per_block;
    std::uint32_t max_elements;
};

struct TexelBufferDescriptor {
    TexelBufferSource source;
    std::uint64_t offset;
    std::uint64_t range;
};

[[nodiscard]] constexpr TexelBufferDescriptor ChooseTexelBufferDescriptor(
    const TexelBufferRequest& request) {
    const auto legal_range = [&](std::uint64_t offset, std::uint64_t size,
                                 std::uint64_t buffer_size, std::uint64_t address) {
        if (request.descriptor_buffer &&
            (address == 0 || request.alignment == 0 || (address + offset) % request.alignment != 0)) {
            return std::uint64_t{0};
        }
        return ClampTexelBufferRange(offset, size, buffer_size,
                                     request.descriptor_buffer ? 1 : request.alignment,
                                     request.block_size, request.texels_per_block,
                                     request.max_elements);
    };
    if (!request.unmapped && request.format_supported) {
        if (const auto range = legal_range(request.offset, request.size, request.buffer_size,
                                           request.address)) {
            return {TexelBufferSource::Guest, request.offset, range};
        }
    }
    if (request.null_descriptor) {
        return {TexelBufferSource::NullDescriptor, 0, 0};
    }
    if (request.format_supported) {
        if (const auto range = legal_range(0, request.block_size, NullTexelBufferSize,
                                           request.dummy_address)) {
            return {TexelBufferSource::Dummy, 0, range};
        }
    }
    return {TexelBufferSource::None, 0, 0};
}

}
