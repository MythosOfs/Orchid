// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <functional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#define SPV_ENABLE_UTILITY_CODE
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

void CheckIntegerOperandTypes(const std::vector<u32>& code) {
    std::unordered_map<u32, u32> type_of;
    std::unordered_map<u32, u32> pointee_of;
    std::vector<std::vector<u32>> checked;
    for (size_t offset = 5; offset < code.size();) {
        const u32 count = code[offset] >> 16;
        REQUIRE(count != 0);
        const auto op = static_cast<spv::Op>(code[offset] & 0xffffU);
        std::vector<u32> inst(code.begin() + offset, code.begin() + offset + count);
        bool has_result{};
        bool has_type{};
        spv::HasResultAndType(op, &has_result, &has_type);
        if (has_result && has_type) {
            type_of[inst[2]] = inst[1];
        }
        if (op == spv::Op::OpTypePointer) {
            pointee_of[inst[1]] = inst[3];
        }
        if (op == spv::Op::OpLoad) {
            CHECK(pointee_of.at(type_of.at(inst[3])) == inst[1]);
        }
        if (op == spv::Op::OpIAdd || op == spv::Op::OpSelect) {
            checked.push_back(std::move(inst));
        }
        offset += count;
    }
    for (const auto& inst : checked) {
        const bool select = static_cast<spv::Op>(inst[0] & 0xffffU) == spv::Op::OpSelect;
        const size_t first = select ? 4 : 3;
        CAPTURE(select, inst[2]);
        CHECK(type_of.at(inst[first]) == inst[1]);
        CHECK(type_of.at(inst[first + 1]) == inst[1]);
    }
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

namespace {
class CasLoopInterpreter {
public:
    explicit CasLoopInterpreter(const std::vector<u32>& code) {
        for (size_t offset = 5; offset < code.size();) {
            const u32 count = code[offset] >> 16;
            REQUIRE(count != 0);
            const auto op = static_cast<spv::Op>(code[offset] & 0xffffU);
            std::vector<u32> operands(code.begin() + offset + 1, code.begin() + offset + count);
            if (op == spv::Op::OpConstant && operands.size() == 3) {
                constants[operands[1]] = operands[2];
            } else if (op == spv::Op::OpConstantTrue || op == spv::Op::OpConstantFalse) {
                constants[operands[1]] = op == spv::Op::OpConstantTrue ? 1 : 0;
            } else if (op == spv::Op::OpTypePointer) {
                pointer_types.insert(operands[0]);
            } else if (op == spv::Op::OpFunction) {
                current_function = operands[1];
                functions[current_function] = instructions.size();
            } else if (op == spv::Op::OpLabel) {
                labels[operands[0]] = instructions.size();
            } else if (op == spv::Op::OpAtomicCompareExchange) {
                cas_function = current_function;
            }
            instructions.push_back({op, std::move(operands)});
            offset += count;
        }
        REQUIRE(cas_function != 0);
    }

    u32 word{};
    u32 contended_attempts{};
    bool stuck{};
    u32 attempts{};
    u32 writes{};

    void Run(const std::vector<u32>& scalars) {
        Call(cas_function, std::vector<u64>(scalars.begin(), scalars.end()));
    }

private:
    static constexpr u64 MEMORY = u64{1} << 40;
    static constexpr u64 LOCAL = u64{1} << 41;
    static constexpr u64 STEP_LIMIT = 1'000'000;

    struct Instruction {
        spv::Op op;
        std::vector<u32> operands;
    };

    u64 Value(u32 id) const {
        if (const auto it = constants.find(id); it != constants.end()) {
            return it->second;
        }
        const auto it = values.find(id);
        REQUIRE(it != values.end());
        return it->second;
    }

    u32 Load(u64 pointer) const {
        return pointer == MEMORY ? word : locals.at(static_cast<u32>(pointer & ~LOCAL));
    }

    void Store(u64 pointer, u32 value) {
        if (pointer == MEMORY) {
            word = value;
        } else {
            locals[static_cast<u32>(pointer & ~LOCAL)] = value;
        }
    }

    u32 CompareExchange(u32 desired, u32 expected) {
        ++attempts;
        if (stuck) {
            return word ^ 0x80000000U;
        }
        if (attempts <= contended_attempts) {
            word += 0x100;
        }
        if (word != expected) {
            return word;
        }
        word = desired;
        ++writes;
        return expected;
    }

    u64 Call(u32 function, const std::vector<u64>& arguments) {
        size_t pc = functions.at(function) + 1;
        size_t next_argument = 0;
        while (instructions[pc].op == spv::Op::OpFunctionParameter) {
            const u32 id = instructions[pc].operands[1];
            values[id] = pointer_types.contains(instructions[pc].operands[0])
                             ? MEMORY
                             : arguments.at(next_argument++);
            ++pc;
        }
        for (;; ++pc) {
            REQUIRE(++steps < STEP_LIMIT);
            const auto& [op, o] = instructions[pc];
            const auto set = [&](u64 value) { values[o[1]] = value; };
            const auto a = [&] { return static_cast<u32>(Value(o[2])); };
            const auto b = [&] { return static_cast<u32>(Value(o[3])); };
            switch (op) {
            case spv::Op::OpLabel:
            case spv::Op::OpLoopMerge:
            case spv::Op::OpSelectionMerge:
                break;
            case spv::Op::OpVariable:
                set(LOCAL | o[1]);
                locals[o[1]] = o.size() > 3 ? static_cast<u32>(Value(o[3])) : 0xdeadbeefU;
                break;
            case spv::Op::OpLoad:
                set(Load(Value(o[2])));
                break;
            case spv::Op::OpStore:
                Store(Value(o[0]), static_cast<u32>(Value(o[1])));
                break;
            case spv::Op::OpAccessChain:
                set(MEMORY);
                break;
            case spv::Op::OpBitcast:
                set(a());
                break;
            case spv::Op::OpIAdd:
                set(a() + b());
                break;
            case spv::Op::OpISub:
                set(a() - b());
                break;
            case spv::Op::OpIEqual:
                set(a() == b());
                break;
            case spv::Op::OpINotEqual:
                set(a() != b());
                break;
            case spv::Op::OpUGreaterThan:
                set(a() > b());
                break;
            case spv::Op::OpUGreaterThanEqual:
                set(a() >= b());
                break;
            case spv::Op::OpLogicalOr:
                set(a() || b());
                break;
            case spv::Op::OpSelect:
                set(a() ? b() : static_cast<u32>(Value(o[4])));
                break;
            case spv::Op::OpBitwiseAnd:
                set(a() & b());
                break;
            case spv::Op::OpShiftLeftLogical:
                set(a() << b());
                break;
            case spv::Op::OpShiftRightArithmetic:
                set(static_cast<u32>(static_cast<s32>(a()) >> b()));
                break;
            case spv::Op::OpBitFieldInsert: {
                const u32 offset = static_cast<u32>(Value(o[4]));
                const u32 count = static_cast<u32>(Value(o[5]));
                const u32 mask = (count == 32 ? ~0U : ((1U << count) - 1)) << offset;
                set((a() & ~mask) | ((b() << offset) & mask));
                break;
            }
            case spv::Op::OpAtomicCompareExchange:
                set(CompareExchange(static_cast<u32>(Value(o[6])), static_cast<u32>(Value(o[7]))));
                break;
            case spv::Op::OpFunctionCall: {
                std::vector<u64> call_arguments;
                for (size_t i = 3; i < o.size(); ++i) {
                    call_arguments.push_back(Value(o[i]));
                }
                set(Call(o[2], call_arguments));
                break;
            }
            case spv::Op::OpBranch:
                pc = labels.at(o[0]);
                break;
            case spv::Op::OpBranchConditional:
                pc = labels.at(Value(o[0]) ? o[1] : o[2]);
                break;
            case spv::Op::OpReturn:
                return 0;
            case spv::Op::OpReturnValue:
                return Value(o[0]);
            default:
                FAIL("unsupported SPIR-V opcode " << static_cast<u32>(op));
            }
        }
    }

    std::vector<Instruction> instructions;
    std::unordered_map<u32, u32> constants;
    std::unordered_map<u32, size_t> functions;
    std::unordered_map<u32, size_t> labels;
    std::unordered_set<u32> pointer_types;
    std::unordered_map<u32, u64> values;
    std::unordered_map<u32, u32> locals;
    u32 current_function{};
    u32 cas_function{};
    u64 steps{};
};

struct CasLoopCase {
    const char* name;
    std::function<void(Shader::IR::IREmitter&, Shader::IR::Block&, Shader::IR::Program&,
                       Shader::Profile&)>
        build;
    std::vector<u32> scalars;
    std::function<u32(u32)> stored;
    u32 stuck_attempts;
};

std::vector<u32> EmitCasProgram(const CasLoopCase& test) {
    using namespace Shader;
    ObjectPool<IR::Inst> pool;
    IR::Block block{pool};
    IR::IREmitter ir{block};
    IR::Program program;
    program.stage = Stage::Compute;
    program.workgroup_size = {1, 1, 1};
    Profile profile{};
    profile.supported_spirv = 0x00010300;
    profile.support_descriptor_aliasing = true;
    profile.unified_descriptor_binding = true;
    test.build(ir, block, program, profile);
    program.blocks = {&block};
    program.post_order_blocks = {&block};
    program.syntax_list = {{{.block = &block}, IR::AbstractSyntaxNode::Type::Block},
                           {{}, IR::AbstractSyntaxNode::Type::Return}};
    return Backend::SPIRV::EmitSPIRV(profile, program);
}
}

TEST_CASE("Compare-exchange loops keep retrying while the word changes and stop when it stalls",
          "[shader_recompiler][atomic_retry]") {
    using namespace Shader;
    const auto storage = [](IR::Program& program) {
        program.info.used_storage_buffer_types = IR::Type::U32;
        program.info.storage_buffers_descriptors = {{0, 0, 1, true}};
    };
    const auto increment = [](u32 seen) { return seen + 1; };
    const auto byte_store = [](u32 seen) { return (seen & ~0xffU) | 0xabU; };
    const std::vector<CasLoopCase> cases{
        {"storage increment",
         [&](IR::IREmitter& ir, IR::Block& block, IR::Program& program, Profile&) {
             block.AppendNewInst(IR::Opcode::StorageAtomicInc32,
                                 {ir.Imm32(0), ir.Imm32(0), ir.Imm32(~0U)});
             storage(program);
             program.info.uses_global_increment = true;
         },
         {0, ~0U},
         increment,
         2},
        {"shared increment",
         [&](IR::IREmitter& ir, IR::Block& block, IR::Program& program, Profile&) {
             block.AppendNewInst(IR::Opcode::SharedAtomicInc32, {ir.Imm32(0), ir.Imm32(~0U)});
             program.shared_memory_size = 4;
             program.info.uses_shared_increment = true;
         },
         {0, ~0U},
         increment,
         2},
        {"shared byte store",
         [&](IR::IREmitter& ir, IR::Block&, IR::Program& program, Profile& profile) {
             ir.WriteShared(8, ir.Imm32(0), ir.Imm32(0xab));
             program.shared_memory_size = 4;
             program.info.uses_int8 = true;
             profile.support_int8 = true;
             profile.support_storage_buffer_8bit = true;
         },
         {0, 0xab},
         byte_store,
         1024},
        {"storage byte store",
         [&](IR::IREmitter& ir, IR::Block& block, IR::Program& program, Profile&) {
             block.AppendNewInst(IR::Opcode::WriteStorageU8,
                                 {ir.Imm32(0), ir.Imm32(0), ir.Imm32(0xab)});
             storage(program);
             program.info.uses_int8 = true;
         },
         {0xab, 0, 8},
         byte_store,
         2},
    };
    for (const auto& test : cases) {
        CAPTURE(test.name);
        const auto code = EmitCasProgram(test);
        CheckIntegerOperandTypes(code);
        const auto run = [&](u32 contended, bool stuck) {
            CasLoopInterpreter loop{code};
            loop.word = 0x11223305;
            loop.contended_attempts = contended;
            loop.stuck = stuck;
            loop.Run(test.scalars);
            return loop;
        };

        const auto first = run(0, false);
        CHECK(first.attempts == 1);
        CHECK(first.writes == 1);
        CHECK(first.word == test.stored(0x11223305));

        const auto contended = run(2048, false);
        CHECK(contended.attempts == 2049);
        CHECK(contended.writes == 1);
        CHECK(contended.word == test.stored(0x11223305 + 2048 * 0x100));

        const auto stuck = run(0, true);
        CHECK(stuck.attempts == test.stuck_attempts);
        CHECK(stuck.writes == 0);
        CHECK(stuck.word == 0x11223305);
    }
}

TEST_CASE("Global memory helpers branch per buffer and return only from their last block",
          "[shader_recompiler][global_memory]") {
    using namespace Shader;
    const bool native = GENERATE(false, true);
    CAPTURE(native);
    ObjectPool<IR::Inst> pool;
    IR::Block block{pool};
    IR::IREmitter ir{block};
    const IR::U64 address{ir.Imm64(u64{0x1000})};
    const IR::U32 loaded{ir.LoadGlobal32(address)};
    const IR::U32 added{ir.GlobalAtomicIAdd(address, loaded)};
    ir.WriteGlobal32(address, ir.GlobalAtomicCompareExchange(address, added, ir.Imm32(2)));

    IR::Program program;
    program.stage = Stage::Compute;
    program.workgroup_size = {1, 1, 1};
    program.blocks = {&block};
    program.post_order_blocks = {&block};
    program.syntax_list = {{{.block = &block}, IR::AbstractSyntaxNode::Type::Block},
                           {{}, IR::AbstractSyntaxNode::Type::Return}};
    auto& info = program.info;
    info.uses_global_memory = true;
    info.uses_int64 = true;
    info.native_global_bounds = native;
    info.nvn_buffer_base = 0x110;
    info.nvn_buffer_used.set(0);
    info.nvn_buffer_used.set(1);
    info.used_storage_buffer_types = IR::Type::U32 | IR::Type::U32x2 | IR::Type::U32x4;
    info.storage_buffers_descriptors = {{0, 0x110, 1, true}, {0, 0x120, 1, true}};
    info.constant_buffer_mask = 1;
    info.constant_buffer_descriptors = {{0, 1}};
    info.constant_buffer_used_sizes[0] = 0x200;
    info.used_constant_buffer_types = IR::Type::U32 | IR::Type::U32x2;

    Profile profile{};
    profile.supported_spirv = 0x00010300;
    profile.support_descriptor_aliasing = true;
    profile.unified_descriptor_binding = true;
    profile.support_int64 = true;
    profile.min_ssbo_alignment = 16;
    const auto code = Backend::SPIRV::EmitSPIRV(profile, program);
    CheckIntegerOperandTypes(code);

    std::unordered_map<u32, u32> constants;
    std::unordered_map<u32, std::vector<u32>> selects;
    std::vector<std::vector<std::vector<u32>>> functions;
    for (size_t offset = 5; offset < code.size();) {
        const u32 count = code[offset] >> 16;
        REQUIRE(count != 0);
        const auto op = static_cast<spv::Op>(code[offset] & 0xffffU);
        std::vector<u32> inst(code.begin() + offset, code.begin() + offset + count);
        if (op == spv::Op::OpConstant && count == 4) {
            constants[inst[2]] = inst[3];
        } else if (op == spv::Op::OpSelect) {
            selects[inst[2]] = inst;
        } else if (op == spv::Op::OpFunction) {
            functions.emplace_back();
        }
        if (!functions.empty()) {
            functions.back().push_back(std::move(inst));
        }
        offset += count;
    }
    const auto op_of = [](const std::vector<u32>& inst) {
        return static_cast<spv::Op>(inst[0] & 0xffffU);
    };
    const auto is_constant = [&](u32 id, u32 value) {
        return constants.contains(id) && constants.at(id) == value;
    };

    size_t helpers{};
    for (const auto& function : functions) {
        const auto merges = std::ranges::count_if(
            function, [&](const auto& inst) { return op_of(inst) == spv::Op::OpSelectionMerge; });
        if (merges == 0) {
            continue;
        }
        ++helpers;
        CHECK(merges == 2);
        const auto returns = std::ranges::count_if(function, [&](const auto& inst) {
            return op_of(inst) == spv::Op::OpReturn || op_of(inst) == spv::Op::OpReturnValue;
        });
        CHECK(returns == 1);
        REQUIRE(function.size() >= 2);
        const auto& last = function[function.size() - 2];
        CHECK((op_of(last) == spv::Op::OpReturn || op_of(last) == spv::Op::OpReturnValue));
        CHECK(op_of(function.back()) == spv::Op::OpFunctionEnd);

        std::vector<u32> routes;
        for (size_t i = 0; i + 1 < function.size(); ++i) {
            if (op_of(function[i]) == spv::Op::OpSelectionMerge) {
                CHECK(op_of(function[i + 1]) == spv::Op::OpBranchConditional);
            }
            if (op_of(function[i]) != spv::Op::OpBranchConditional) {
                continue;
            }
            const auto equal = std::ranges::find_if(function, [&](const auto& inst) {
                return op_of(inst) == spv::Op::OpIEqual && inst[2] == function[i][1];
            });
            REQUIRE(equal != function.end());
            routes.push_back((*equal)[3]);
            CHECK(is_constant((*equal)[4], static_cast<u32>(routes.size() - 1)));
        }
        REQUIRE(routes.size() == 2);
        CHECK(routes[0] == routes[1]);
        REQUIRE(selects.contains(routes[0]));
        const auto& first = selects.at(routes[0]);
        CHECK(is_constant(first[4], 0));
        REQUIRE(selects.contains(first[5]));
        const auto& second = selects.at(first[5]);
        CHECK(is_constant(second[4], 1));
        CHECK(is_constant(second[5], ~0U));
    }
    CHECK(helpers == 8);
}
