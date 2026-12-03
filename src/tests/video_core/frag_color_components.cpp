// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>

#include <catch2/catch_test_macros.hpp>

#include "shader_recompiler/environment.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/ir_opt/passes.h"
#include "tests/video_core/shader_test_environment.h"

namespace {
namespace IR = Shader::IR;

class FragmentEnvironment final : public Tests::FakeEnvironment {
public:
    FragmentEnvironment() { stage = Shader::Stage::Fragment; }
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
