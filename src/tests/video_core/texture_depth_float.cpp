// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <catch2/catch_test_macros.hpp>

#include "shader_recompiler/environment.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/host_translate_info.h"
#include "shader_recompiler/ir_opt/passes.h"
#include "tests/video_core/shader_test_environment.h"

namespace {
using namespace Shader;

// Every texture reads as an integer format, as an out-of-range TIC entry did in Ocarina of Time.
class IntegerTextureEnvironment final : public Tests::FakeEnvironment {
public:
    u32 ReadCbufValue(u32 index, u32 offset) override {
        REQUIRE(index == 2);
        REQUIRE(offset == 0x520);
        return 0x1234;
    }
    Shader::TexturePixelFormat ReadTexturePixelFormat(u32) override {
        return Shader::TexturePixelFormat::R16G16_UINT;
    }
    bool IsTexturePixelFormatInteger(u32) override { return true; }
    u32 TextureBoundBuffer() const override { return 2; }
};
} // Anonymous namespace

// OpImageSampleDref* needs a float sampled type: an integer one is invalid SPIR-V, and RADV's
// spirv_to_nir failed on it and crashed the pipeline build.
TEST_CASE("Depth-compare texture descriptors stay float on an integer texture format",
          "[video_core][texture]") {
    IntegerTextureEnvironment env;
    ObjectPool<IR::Inst> pool;
    IR::Block block{pool};
    IR::Program program;
    program.blocks = {&block};
    program.post_order_blocks = {&block};
    IR::IREmitter ir{block};
    const IR::Value coords{ir.CompositeConstruct(ir.Imm32(0.5f), ir.Imm32(0.5f))};
    IR::TextureInstInfo info{};
    info.type.Assign(TextureType::Color2D);
    info.is_depth.Assign(1);
    (void)ir.ImageSampleDrefImplicitLod(ir.Imm32(0x520U), coords, ir.Imm32(0.5f), {}, {}, {},
                                        info);
    info.is_depth.Assign(0);
    (void)ir.ImageSampleImplicitLod(ir.Imm32(0x520U), coords, {}, {}, {}, info);

    HostTranslateInfo host_info;
    host_info.ApplyDescriptorLimitPolicy();
    Optimization::TexturePass(env, program, host_info);
    const auto& descriptors = program.info.texture_descriptors;
    REQUIRE(descriptors.size() == 2);
    for (const auto& descriptor : descriptors) {
        REQUIRE(descriptor.is_integer == !descriptor.is_depth);
    }
}
