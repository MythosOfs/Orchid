// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <spirv/unified1/spirv.hpp11>

#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/profile.h"

namespace {
std::vector<std::vector<u32>> Instructions(const std::vector<u32>& code, u32 opcode) {
    std::vector<std::vector<u32>> result;
    for (size_t offset = 5; offset < code.size();) {
        const u32 count = code[offset] >> 16;
        REQUIRE(count != 0);
        REQUIRE(offset + count <= code.size());
        if ((code[offset] & 0xffffU) == opcode) {
            result.emplace_back(code.begin() + offset + 1, code.begin() + offset + count);
        }
        offset += count;
    }
    return result;
}
} // namespace

TEST_CASE("Storage float atomic retries use the returned word", "[shader_recompiler][atomic_retry]") {
    using namespace Shader;
    ObjectPool<IR::Inst> pool;
    IR::Block block{pool};
    IR::IREmitter ir{block};
    block.AppendNewInst(IR::Opcode::StorageAtomicAddF32, {ir.Imm32(0), ir.Imm32(0), ir.Imm32(1.0f)});

    IR::Program program;
    program.stage = Stage::Compute;
    program.workgroup_size = {1, 1, 1};
    program.blocks = {&block};
    program.post_order_blocks = {&block};
    program.syntax_list = {{{.block = &block}, IR::AbstractSyntaxNode::Type::Block},
                           {{}, IR::AbstractSyntaxNode::Type::Return}};
    program.info.uses_atomic_f32_add = true;
    program.info.used_storage_buffer_types = IR::Type::U32;
    program.info.storage_buffers_descriptors = {{0, 0, 1, true}};

    Profile profile{};
    profile.supported_spirv = 0x00010300;
    profile.support_descriptor_aliasing = true;
    profile.unified_descriptor_binding = true;
    const auto code = Backend::SPIRV::EmitSPIRV(profile, program);

    constexpr u32 OpLoad = 61;
    constexpr u32 OpStore = 62;
    constexpr u32 OpAtomicCompareExchange = 230;
    const auto exchanges = Instructions(code, OpAtomicCompareExchange);
    REQUIRE(exchanges.size() == 1);
    const auto& exchange = exchanges.front();
    REQUIRE(exchange.size() == 8);

    const auto loads = Instructions(code, OpLoad);
    const auto expected = std::ranges::find_if(loads, [&](const auto& load) {
        return load[1] == exchange[7];
    });
    REQUIRE(expected != loads.end());
    const auto stores = Instructions(code, OpStore);
    CHECK(std::ranges::any_of(stores, [&](const auto& store) {
        return store[0] == (*expected)[2] && store[1] == exchange[1];
    }));
}

TEST_CASE("Shared stores order for the rest of the warp", "[shader_recompiler][shared_order]") {
    using namespace Shader;
    for (const bool explicit_layout : {false, true}) {
        CAPTURE(explicit_layout);
        ObjectPool<IR::Inst> pool;
        IR::Block block{pool};
        IR::IREmitter ir{block};
        ir.WriteShared(8, ir.Imm32(0), ir.Imm32(1));
        ir.WriteShared(16, ir.Imm32(2), ir.Imm32(2));
        ir.WriteShared(32, ir.Imm32(4), ir.Imm32(3));
        ir.WriteShared(64, ir.Imm32(8), ir.CompositeConstruct(ir.Imm32(4), ir.Imm32(5)));
        ir.WriteShared(128, ir.Imm32(16),
                       ir.CompositeConstruct(ir.Imm32(6), ir.Imm32(7), ir.Imm32(8), ir.Imm32(9)));

        IR::Program program;
        program.stage = Stage::Compute;
        program.workgroup_size = {32, 1, 1};
        program.shared_memory_size = 32;
        program.blocks = {&block};
        program.post_order_blocks = {&block};
        program.syntax_list = {{{.block = &block}, IR::AbstractSyntaxNode::Type::Block},
                               {{}, IR::AbstractSyntaxNode::Type::Return}};
        program.info.uses_int8 = true;
        program.info.uses_int16 = true;

        Profile profile{};
        profile.supported_spirv = 0x00010400;
        profile.support_int8 = true;
        profile.support_int16 = true;
        profile.support_explicit_workgroup_layout = explicit_layout;
        profile.support_workgroup_layout_8bit_access = explicit_layout;
        profile.support_workgroup_layout_16bit_access = explicit_layout;
        const auto code = Backend::SPIRV::EmitSPIRV(profile, program);

        constexpr u32 OpConstant = 43;
        constexpr u32 OpMemoryBarrier = 225;
        const auto constant = [&](u32 id) {
            for (const auto& operands : Instructions(code, OpConstant)) {
                if (operands[1] == id) return operands[2];
            }
            FAIL("missing constant " << id);
            return 0U;
        };
        const auto barriers = Instructions(code, OpMemoryBarrier);
        CHECK(barriers.size() == 5);
        for (const auto& barrier : barriers) {
            CHECK(constant(barrier[0]) == static_cast<u32>(spv::Scope::Subgroup));
            CHECK(constant(barrier[1]) ==
                  static_cast<u32>(spv::MemorySemanticsMask::AcquireRelease |
                                   spv::MemorySemanticsMask::WorkgroupMemory));
        }
    }
}
