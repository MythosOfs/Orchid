

#pragma once

#include "video_core/buffer_cache/buffer_cache_base.h"

namespace VideoCommon {
template <class Cache> auto ObtainIndirectBuffer(Cache& cache, GPUVAddr address) {
    auto result = cache.ObtainBuffer(address, 12, ObtainBufferSynchronize::FullSynchronize,
                                     ObtainBufferOperation::DoNothing);
    result.first->MarkUsage(result.second, 12);
    return result;
}
}
