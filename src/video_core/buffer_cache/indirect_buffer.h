#pragma once

#include <optional>

#include "video_core/buffer_cache/buffer_cache_base.h"

namespace VideoCommon {
template <class P>
std::optional<std::pair<typename P::Buffer*, u32>> ObtainIndirectBuffer(BufferCache<P>& cache,
                                                                      GPUVAddr address) {
    static constexpr u32 INDIRECT_ARG_BYTES = sizeof(u32) * 3;
    auto result = cache.ObtainBuffer(address, INDIRECT_ARG_BYTES,
                                     ObtainBufferSynchronize::FullSynchronize,
                                     ObtainBufferOperation::DoNothing);
    const u32 offset = result.second;
    if (offset % sizeof(u32) != 0 || offset + INDIRECT_ARG_BYTES > result.first->SizeBytes()) {
        return std::nullopt;
    }
    return result;
}
}
