#pragma once

#include <cstddef>
#include "common/common_types.h"

namespace Tegra {

struct GpuMappingRun {
    GPUVAddr gpu;
    DAddr device;
    std::size_t size;

    bool operator==(const GpuMappingRun&) const = default;
};

}
