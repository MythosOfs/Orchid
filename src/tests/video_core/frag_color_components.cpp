// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>

#include <catch2/catch_test_macros.hpp>

#include "shader_recompiler/environment.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/ir_opt/passes.h"

namespace {
namespace IR = Shader::IR;

class FragmentEnvironment final : public Shader::Environment {
public:
    FragmentEnvironment() { stage = Shader::Stage::Fragment; }
    u64 ReadInstruction(u32) override { return 0; }
    u32 ReadCbufValue(u32, u32) override { return 0; }
    Shader::TextureType ReadTextureType(u32) override { return Shader::TextureType::Color2D; }
    Shader::TexturePixelFormat ReadTexturePixelFormat(u32) override {
        return Shader::TexturePixelFormat::A8B8G8R8_UNORM;
    }
    bool IsTexturePixelFormatInteger(u32) override { return false; }
    u32 ReadViewportTransformState() override { return 1; }
    u32 TextureBoundBuffer() const override { return 0; }
    u32 LocalMemorySize() const override { return 0; }
    u32 SharedMemorySize() const override { return 0; }
    std::array<u32, 3> WorkgroupSize() const override { return {1, 1, 1}; }
    bool HasHLEMacroState() const override { return false; }
    std::optional<Shader::ReplaceConstant> GetReplaceConstBuffer(u32, u32) override {
        return std::nullopt;
    }
    void Dump(u64, u64) override {}
};

Shader::Info CollectFragColors(std::initializer_list<std::pair<u32, u32>> writes) {
    Shader::ObjectPool<IR::Inst> pool;
    IR::Block block{pool};
    IR::Program program;
    program.stage = Shader::Stage::Fragment;
    program.blocks = {&block};
    program.post_order_blocks = {&block};
    IR::IREmitter ir{block};
    for (const auto& [render_target, component] : writes) {
        ir.SetFragColor(render_target, component, ir.Imm32(1.0f));
    }
    FragmentEnvironment env;
    Shader::Optimization::CollectShaderInfoPass(env, program);
    return program.info;
}
}

TEST_CASE("Fragment shader info lists the written components of each render target",
          "[frag_color_components]") {
    const Shader::Info info = CollectFragColors({{0, 3}, {1, 0}, {1, 2}, {1, 2}, {7, 1}});
    CHECK(info.frag_color_components == std::array<u8, 8>{0b1000, 0b0101, 0, 0, 0, 0, 0, 0b0010});
    CHECK(info.stores_frag_color == std::array<bool, 8>{true, true, false, false, false, false,
                                                        false, true});
}

TEST_CASE("A fragment shader without color outputs writes no component",
          "[frag_color_components]") {
    const Shader::Info info = CollectFragColors({});
    CHECK(info.frag_color_components == std::array<u8, 8>{});
}
