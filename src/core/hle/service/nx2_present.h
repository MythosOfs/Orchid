// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <optional>

#include "common/common_types.h"
#include "common/game_presets.h"
#include "common/math_util.h"
#include "core/hle/service/nvnflinger/buffer_transform_flags.h"

namespace Service {

inline android::BufferTransformFlags Nx2PresentTransform(u32 flags) {
    return (flags & (1U << 18)) != 0 ? android::BufferTransformFlags::FlipV
                                    : android::BufferTransformFlags::Unset;
}

inline Common::Rectangle<int> Nx2PresentCrop(u32 origin, u32 end, u32 flags, u32 width,
                                            u32 height) {
    const Common::Rectangle<int> full{0, 0, static_cast<int>(width), static_cast<int>(height)};
    if ((flags & 2) == 0) {
        return full;
    }
    const u32 left = std::min(origin & 0xffff, width);
    const u32 top = std::min(origin >> 16, height);
    const u32 right = std::min((end & 0xffff) + 1, width);
    const u32 bottom = std::min((end >> 16) + 1, height);
    if (left >= right || top >= bottom) {
        return full;
    }
    return {static_cast<int>(left), static_cast<int>(top), static_cast<int>(right),
            static_cast<int>(bottom)};
}

inline constexpr u64 XenobladeDeSwitch2ProgramId = 0x0400FF500E34A001ULL;
inline constexpr u64 Xenoblade2Switch2ProgramId = 0x0400E95004038001ULL;

enum class Nx2PresentWait { ThisFrameUnlessGpuWaits, ThisFrame, PreviousFrame, PreviousFrameOnly };

struct Nx2Fence {
    u32 id;
    u32 value;
};

inline std::optional<Nx2PresentWait> ParseNx2FramesAhead(const char* frames_ahead) {
    if (frames_ahead == nullptr) {
        return std::nullopt;
    }
    return frames_ahead[0] == '1' ? Nx2PresentWait::PreviousFrame : Nx2PresentWait::ThisFrame;
}

template <typename ProgramId>
Nx2PresentWait ChooseNx2PresentWait(std::optional<Nx2PresentWait> frames_ahead,
                                    ProgramId&& program_id) {
    if (frames_ahead) {
        return *frames_ahead;
    }
    switch (program_id()) {
    case Settings::MarioKartWorldProgramId:
    case Settings::HyruleWarriorsAgeOfImprisonmentProgramId:
    case XenobladeDeSwitch2ProgramId:
        return Nx2PresentWait::PreviousFrameOnly;
    case Xenoblade2Switch2ProgramId:
        return Nx2PresentWait::PreviousFrame;
    default:
        return Nx2PresentWait::ThisFrameUnlessGpuWaits;
    }
}

template <typename Wait, typename IsReady>
void WaitForNx2Present(Nx2PresentWait policy, Nx2Fence current, Nx2Fence previous, Wait&& wait,
                       IsReady&& is_ready) {
    switch (policy) {
    case Nx2PresentWait::ThisFrame:
        wait(current, false);
        return;
    case Nx2PresentWait::PreviousFrameOnly:
        wait(previous, false);
        return;
    case Nx2PresentWait::PreviousFrame: {
        const bool gpu_behind = !is_ready(previous);
        wait(previous, false);
        if (gpu_behind) {
            wait(current, false);
        }
        return;
    }
    case Nx2PresentWait::ThisFrameUnlessGpuWaits:
        if (!wait(current, true)) {
            wait(previous, false);
        }
        return;
    }
}

}
