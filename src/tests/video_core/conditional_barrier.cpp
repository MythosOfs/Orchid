// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <fmt/format.h>

#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/exception.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/frontend/ir/post_order.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/frontend/maxwell/control_flow.h"
#include "shader_recompiler/frontend/maxwell/translate_program.h"
#include "shader_recompiler/host_translate_info.h"
#include "shader_recompiler/ir_opt/passes.h"
#include "shader_recompiler/object_pool.h"
#include "shader_recompiler/profile.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/shader_environment.h"
#include "video_core/vulkan_common/vulkan_device.h"

namespace {
namespace fs = std::filesystem;

constexpr u32 VulkanCacheVersion = 0x4e4f0009;

Shader::Profile RadvLikeProfile() {
    Shader::Profile profile{};
    profile.supported_spirv = 0x00010600;
    profile.unified_descriptor_binding = true;
    profile.support_descriptor_aliasing = true;
    profile.support_int8 = true;
    profile.support_int16 = true;
    profile.support_int64 = true;
    profile.support_uniform_and_storage_buffer_8bit = true;
    profile.support_uniform_and_storage_buffer_16bit = true;
    profile.support_storage_buffer_16bit = true;
    profile.support_float_controls = true;
    profile.support_separate_denorm_behavior = true;
    profile.support_separate_rounding_mode = true;
    profile.support_fp16_denorm_preserve = true;
    profile.support_fp32_denorm_preserve = true;
    profile.support_fp16_denorm_flush = true;
    profile.support_fp32_denorm_flush = true;
    profile.support_fp16_signed_zero_nan_preserve = true;
    profile.support_fp32_signed_zero_nan_preserve = true;
    profile.support_fp64_signed_zero_nan_preserve = true;
    profile.support_explicit_workgroup_layout = true;
    profile.support_workgroup_layout_8bit_access = true;
    profile.support_workgroup_layout_16bit_access = true;
    profile.support_vote = true;
    profile.support_shuffle_relative = true;
    profile.supported_subgroup_stages = ~0U;
    profile.support_viewport_index_layer_non_geometry = true;
    profile.support_typeless_image_loads = true;
    profile.support_demote_to_helper_invocation = true;
    profile.support_int64_atomics = true;
    profile.support_derivative_control = true;
    profile.support_native_ndc = true;
    profile.support_scaled_attributes = true;
    profile.support_multi_viewport = true;
    profile.warp_size_potentially_larger_than_guest = true;
    profile.max_subgroup_size = 64;
    return profile;
}

Shader::HostTranslateInfo RadvLikeHostInfo() {
    Shader::HostTranslateInfo host_info{};
    host_info.support_float64 = true;
    host_info.support_float16 = true;
    host_info.support_int64 = true;
    host_info.needs_demote_reorder = true;
    host_info.support_snorm_render_buffer = true;
    host_info.support_viewport_index_layer = true;
    host_info.support_conditional_barrier = true;
    host_info.min_ssbo_alignment = 4;
    host_info.max_compute_shared_memory_size = 65536;
    host_info.ApplyDescriptorLimitPolicy();
    return host_info;
}

void WriteWords(const fs::path& path, const std::vector<u32>& code) {
    std::ofstream file{path, std::ios::binary};
    file.write(reinterpret_cast<const char*>(code.data()),
               static_cast<std::streamsize>(code.size() * sizeof(u32)));
}

size_t CountBarriers(const Shader::IR::Program& program) {
    size_t count{};
    for (const Shader::IR::Block* block : program.blocks) {
        for (const Shader::IR::Inst& inst : block->Instructions()) {
            count += inst.GetOpcode() == Shader::IR::Opcode::Barrier;
        }
    }
    return count;
}

std::string DumpSyntax(const Shader::IR::Program& program) {
    using Type = Shader::IR::AbstractSyntaxNode::Type;
    std::map<const Shader::IR::Block*, size_t> index;
    for (const Shader::IR::Block* block : program.blocks) {
        index.emplace(block, index.size());
    }
    const auto block = [&](const Shader::IR::Block* b) { return fmt::format("${}", index.at(b)); };
    const auto cond = [](const Shader::IR::U1& value) {
        return value.IsImmediate()
                   ? fmt::format("#{}", value.U1())
                   : fmt::format("[{:016x}]", reinterpret_cast<uintptr_t>(value.InstRecursive()));
    };
    std::string out;
    for (const Shader::IR::AbstractSyntaxNode& node : program.syntax_list) {
        switch (node.type) {
        case Type::Block:
            out += fmt::format("Block {}\n", block(node.data.block));
            break;
        case Type::If:
            out += fmt::format("If {} merge {}\n", cond(node.data.if_node.cond),
                               block(node.data.if_node.merge));
            break;
        case Type::EndIf:
            out += "EndIf\n";
            break;
        case Type::Loop:
            out += fmt::format("Loop body {} continue {} merge {}\n", block(node.data.loop.body),
                               block(node.data.loop.continue_block), block(node.data.loop.merge));
            break;
        case Type::Repeat:
            out += fmt::format("Repeat {}\n", cond(node.data.repeat.cond));
            break;
        case Type::Break:
            out += fmt::format("Break {}\n", cond(node.data.break_node.cond));
            break;
        case Type::Return:
            out += "Return\n";
            break;
        case Type::Unreachable:
            out += "Unreachable\n";
            break;
        }
    }
    return out;
}

namespace IR = Shader::IR;
using NodeType = IR::AbstractSyntaxNode::Type;
using Word = std::array<u32, 3>;
using Storage = std::map<u32, u32>;

constexpr u32 Invocations = 8;

struct Fixture {
    Shader::ObjectPool<IR::Inst> insts;
    Shader::ObjectPool<IR::Block> blocks;
    IR::Program program;

    Fixture() {
        program.stage = Shader::Stage::Compute;
        program.workgroup_size = {Invocations, 1, 1};
        program.shared_memory_size = 32;
    }

    IR::Block* New() {
        return blocks.Create(insts);
    }

    IR::Block* Place(IR::Block* block) {
        Push(NodeType::Block).data.block = block;
        return block;
    }

    IR::Block* Place() {
        return Place(New());
    }

    void If(IR::Block* header, const IR::U1& cond, IR::Block* merge) {
        auto& node{Push(NodeType::If)};
        node.data.if_node.cond = IR::IREmitter{*header}.ConditionRef(cond);
        node.data.if_node.body = nullptr;
        node.data.if_node.merge = merge;
    }

    void EndIf(IR::Block* merge) {
        Push(NodeType::EndIf).data.end_if.merge = merge;
    }

    void Loop(IR::Block* body, IR::Block* continue_block, IR::Block* merge) {
        auto& node{Push(NodeType::Loop)};
        node.data.loop.body = body;
        node.data.loop.continue_block = continue_block;
        node.data.loop.merge = merge;
    }

    void Break(IR::Block* block, const IR::U1& cond, IR::Block* merge, IR::Block* skip) {
        auto& node{Push(NodeType::Break)};
        node.data.break_node.cond = IR::IREmitter{*block}.ConditionRef(cond);
        node.data.break_node.merge = merge;
        node.data.break_node.skip = skip;
    }

    void Repeat(IR::Block* header, IR::Block* merge, IR::U1 cond = IR::U1{IR::Value{true}}) {
        auto& node{Push(NodeType::Repeat)};
        node.data.repeat.cond = cond;
        node.data.repeat.loop_header = header;
        node.data.repeat.merge = merge;
    }

    void Return() {
        Push(NodeType::Return);
    }

    void Link(IR::Block* from, IR::Block* to) {
        from->AddBranch(to);
    }

    bool MakeUniform() {
        const std::optional plan{Shader::Optimization::PlanUniformBarriers(program)};
        return plan && Shader::Optimization::UniformBarrierPass(program, blocks, insts, *plan);
    }

private:
    IR::AbstractSyntaxNode& Push(NodeType type) {
        auto& node{program.syntax_list.emplace_back()};
        node.type = type;
        return node;
    }
};

IR::U32 Lid(IR::IREmitter& ir) {
    return ir.LocalInvocationIdX();
}

void Store(IR::IREmitter& ir, const IR::U32& offset, const IR::U32& value) {
    ir.Inst(IR::Opcode::WriteStorage32, ir.Imm32(0), offset, value);
}

struct Outcome {
    bool uniform{true};
    size_t barriers{};
    Storage storage;
    std::vector<std::string> faults;
};

class Workgroup {
public:
    explicit Workgroup(const IR::Program& program_)
        : list{program_.syntax_list}, jump(list.size()), shared(program_.shared_memory_size / 4),
          written(shared.size()) {
        std::vector<size_t> stack;
        std::vector<std::pair<size_t, size_t>> breaks;
        for (size_t index = 0; index < list.size(); ++index) {
            switch (list[index].type) {
            case NodeType::If:
            case NodeType::Loop:
                stack.push_back(index);
                break;
            case NodeType::EndIf:
                jump[stack.back()] = index;
                stack.pop_back();
                break;
            case NodeType::Repeat:
                jump[stack.back()] = index;
                jump[index] = stack.back() + 1;
                stack.pop_back();
                break;
            case NodeType::Break:
                for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
                    if (list[*it].type == NodeType::Loop) {
                        breaks.emplace_back(index, *it);
                        break;
                    }
                }
                break;
            default:
                break;
            }
        }
        for (const auto& [node, loop] : breaks) {
            jump[node] = jump[loop] + 1;
        }
    }

    Outcome Run() {
        std::vector<Invocation> invocations(Invocations);
        for (u32 id = 0; id < Invocations; ++id) {
            invocations[id].id = id;
        }
        for (size_t round = 0; round < 64; ++round) {
            std::vector<const IR::Inst*> stops;
            for (Invocation& invocation : invocations) {
                stops.push_back(Resume(invocation));
            }
            EndPhase();
            if (std::ranges::all_of(stops, [](const IR::Inst* stop) { return stop == nullptr; })) {
                return std::move(outcome);
            }
            if (std::ranges::any_of(stops,
                                    [&](const IR::Inst* stop) { return stop != stops[0]; })) {
                outcome.uniform = false;
                return std::move(outcome);
            }
            ++outcome.barriers;
        }
        FAIL("Workgroup did not finish");
        return {};
    }

private:
    struct Invocation {
        u32 id{};
        size_t node{};
        std::optional<IR::Block::iterator> next;
        const IR::Block* previous{};
        std::map<const IR::Inst*, Word> values;
        std::map<u32, u32> registers;
        std::map<u32, u32> gotos;
        u32 zero_flag{};
    };

    Word Read(const Invocation& invocation, const IR::Value& value) const {
        if (!value.IsImmediate()) {
            return invocation.values.at(value.InstRecursive());
        }
        switch (value.Type()) {
        case IR::Type::U1:
            return {value.U1()};
        case IR::Type::U32:
            return {value.U32()};
        case IR::Type::Reg:
            return {static_cast<u32>(value.Reg())};
        default:
            FAIL("Unexpected immediate");
            return {};
        }
    }

    struct Access;

    u32& Shared(const Invocation& invocation, u32 offset, std::set<u32> Access::* kind) {
        if (offset / 4 >= shared.size()) {
            outcome.faults.push_back(fmt::format("shared access at {}", offset));
            return scratch;
        }
        const u32 word{offset / 4};
        (phase[word].*kind).insert(invocation.id);
        if (!written[word]) {
            shared[word] = poison++;
            written[word] = kind != &Access::readers;
        }
        return shared[word];
    }

    void EndPhase() {
        for (const auto& [word, access] : phase) {
            std::set<u32> users{access.readers};
            users.insert(access.writers.begin(), access.writers.end());
            const bool mixed_atomics{!access.atomics.empty() && !users.empty()};
            if ((!access.writers.empty() && users.size() > 1) || mixed_atomics) {
                outcome.faults.push_back(fmt::format("shared race at {}", word * 4));
            }
        }
        phase.clear();
    }

    void Execute(Invocation& invocation, IR::Inst& inst) {
        const auto arg{[&](size_t index) { return Read(invocation, inst.Arg(index))[0]; }};
        Word result{};
        switch (inst.GetOpcode()) {
        case IR::Opcode::LocalInvocationId:
            result = {invocation.id, 0, 0};
            break;
        case IR::Opcode::CompositeExtractU32x3:
            result[0] = Read(invocation, inst.Arg(0))[arg(1)];
            break;
        case IR::Opcode::IAdd32:
            result[0] = arg(0) + arg(1);
            break;
        case IR::Opcode::IMul32:
            result[0] = arg(0) * arg(1);
            break;
        case IR::Opcode::UMin32:
            result[0] = (std::min)(arg(0), arg(1));
            break;
        case IR::Opcode::ULessThan:
            result[0] = arg(0) < arg(1);
            break;
        case IR::Opcode::UGreaterThanEqual:
            result[0] = arg(0) >= arg(1);
            break;
        case IR::Opcode::IEqual:
            result[0] = arg(0) == arg(1);
            break;
        case IR::Opcode::LogicalNot:
            result[0] = !arg(0);
            break;
        case IR::Opcode::LogicalAnd:
            result[0] = arg(0) && arg(1);
            break;
        case IR::Opcode::LogicalOr:
            result[0] = arg(0) || arg(1);
            break;
        case IR::Opcode::INotEqual:
            result[0] = arg(0) != arg(1);
            break;
        case IR::Opcode::Phi:
            for (size_t index = 0; index < inst.NumArgs(); ++index) {
                if (inst.PhiBlock(index) == invocation.previous) {
                    result = Read(invocation, inst.Arg(index));
                }
            }
            break;
        case IR::Opcode::ConditionRef:
        case IR::Opcode::Identity:
            result = Read(invocation, inst.Arg(0));
            break;
        case IR::Opcode::SelectU1:
        case IR::Opcode::SelectU32:
            result[0] = arg(0) ? arg(1) : arg(2);
            break;
        case IR::Opcode::GetRegister:
            result[0] = invocation.registers[arg(0)];
            break;
        case IR::Opcode::SetRegister:
            invocation.registers[arg(0)] = arg(1);
            break;
        case IR::Opcode::GetZFlag:
            result[0] = invocation.zero_flag;
            break;
        case IR::Opcode::SetZFlag:
            invocation.zero_flag = arg(0);
            break;
        case IR::Opcode::GetGotoVariable:
            result[0] = invocation.gotos[arg(0)];
            break;
        case IR::Opcode::SetGotoVariable:
            invocation.gotos[arg(0)] = arg(1);
            break;
        case IR::Opcode::LoadSharedU32:
            result[0] = Shared(invocation, arg(0), &Access::readers);
            break;
        case IR::Opcode::WriteSharedU32:
            Shared(invocation, arg(0), &Access::writers) = arg(1);
            break;
        case IR::Opcode::SharedAtomicIAdd32: {
            u32& word{Shared(invocation, arg(0), &Access::atomics)};
            result[0] = word;
            word += arg(1);
            break;
        }
        case IR::Opcode::SharedAtomicExchange32: {
            u32& word{Shared(invocation, arg(0), &Access::atomics)};
            result[0] = word;
            word = arg(1);
            break;
        }
        case IR::Opcode::LoadStorage32:
            break;
        case IR::Opcode::WriteStorage32:
            if (!outcome.storage.emplace(arg(1), arg(2)).second) {
                outcome.faults.push_back(fmt::format("storage written twice at {}", arg(1)));
            }
            break;
        default:
            FAIL(fmt::format("Unexpected opcode {}", inst.GetOpcode()));
        }
        invocation.values[&inst] = result;
    }

    bool Truth(const Invocation& invocation, const IR::U1& cond) const {
        return Read(invocation, cond)[0] != 0;
    }

    const IR::Inst* Resume(Invocation& invocation) {
        for (size_t steps = 0; invocation.node < list.size(); ++steps) {
            REQUIRE(steps < 10000);
            const IR::AbstractSyntaxNode& node{list[invocation.node]};
            switch (node.type) {
            case NodeType::Block: {
                auto& insts{node.data.block->Instructions()};
                for (auto it = invocation.next.value_or(insts.begin()); it != insts.end(); ++it) {
                    if (it->GetOpcode() == IR::Opcode::Barrier) {
                        invocation.next = std::next(it);
                        return &*it;
                    }
                    Execute(invocation, *it);
                }
                invocation.next.reset();
                invocation.previous = node.data.block;
                ++invocation.node;
                break;
            }
            case NodeType::If:
                invocation.node = Truth(invocation, node.data.if_node.cond) ? invocation.node + 1
                                                                            : jump[invocation.node];
                break;
            case NodeType::Repeat:
                invocation.node = Truth(invocation, node.data.repeat.cond) ? jump[invocation.node]
                                                                           : invocation.node + 1;
                break;
            case NodeType::Break:
                invocation.node = Truth(invocation, node.data.break_node.cond)
                                      ? jump[invocation.node]
                                      : invocation.node + 1;
                break;
            case NodeType::Return:
                invocation.node = list.size();
                break;
            case NodeType::Unreachable:
                FAIL("Reached Unreachable");
                break;
            default:
                ++invocation.node;
                break;
            }
        }
        return nullptr;
    }

    const IR::AbstractSyntaxList& list;
    std::vector<size_t> jump;
    struct Access {
        std::set<u32> readers;
        std::set<u32> writers;
        std::set<u32> atomics;
    };

    std::vector<u32> shared;
    std::vector<bool> written;
    u32 poison{0xbad00000U};
    std::map<u32, Access> phase;
    u32 scratch{};
    Outcome outcome;
};

bool BlocksReachTheirMerge(const IR::Program& program) {
    const IR::AbstractSyntaxList& list{program.syntax_list};
    for (size_t index = 0; index + 1 < list.size(); ++index) {
        const IR::AbstractSyntaxNode& next{list[index + 1]};
        if (list[index].type != NodeType::Block ||
            (next.type != NodeType::EndIf && next.type != NodeType::If)) {
            continue;
        }
        const IR::Block* const merge{next.type == NodeType::If ? next.data.if_node.merge
                                                               : next.data.end_if.merge};
        const auto& successors{list[index].data.block->ImmSuccessors()};
        if (std::ranges::find(successors, merge) == successors.end()) {
            return false;
        }
    }
    return true;
}

Outcome Simulate(const IR::Program& program) {
    return Workgroup{program}.Run();
}

const Storage PartialReturnStorage{{0, 11}, {4, 21}, {8, 31}, {12, 41}, {24, 106}, {28, 107},
                                   {32, 1}, {36, 1}, {40, 1}, {44, 1},  {48, 7},   {52, 7}};

void BuildPartialReturnWithForcedBarrier(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const after_exit{f.New()};
    IR::Block* const after_forced{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    ir.SetReg(IR::Reg::R1, ir.Imm32(7));
    ir.WriteShared(32, ir.IMul(lid, ir.Imm32(4)), ir.IAdd(ir.IMul(lid, ir.Imm32(10)), ir.Imm32(1)));
    f.If(head, ir.IGreaterThanEqual(lid, ir.Imm32(6), false), after_exit);
    IR::Block* const exit_body{f.Place()};
    f.Link(head, exit_body);
    f.Link(head, after_exit);
    IR::IREmitter exit{*exit_body};
    Store(exit, exit.IMul(lid, exit.Imm32(4)), exit.IAdd(lid, exit.Imm32(100)));
    exit.SetReg(IR::Reg::R1, exit.Imm32(99));
    f.Return();
    f.EndIf(after_exit);
    f.Place(after_exit);
    IR::IREmitter merge{*after_exit};
    f.If(after_exit, merge.ILessThan(lid, merge.Imm32(4), false), after_forced);
    IR::Block* const forced_body{f.Place()};
    f.Link(after_exit, forced_body);
    f.Link(after_exit, after_forced);
    f.Link(forced_body, after_forced);
    IR::IREmitter body{*forced_body};
    body.SetReg(IR::Reg::R1, body.Imm32(1));
    body.Barrier();
    const IR::U32 neighbour{
        body.LoadShared(32, false, body.IMul(body.IAdd(lid, body.Imm32(1)), body.Imm32(4)))};
    Store(body, body.IMul(lid, body.Imm32(4)), neighbour);
    f.EndIf(after_forced);
    f.Place(after_forced);
    IR::IREmitter tail{*after_forced};
    Store(tail, tail.IAdd(tail.IMul(lid, tail.Imm32(4)), tail.Imm32(32)), tail.GetReg(IR::Reg::R1));
    f.Return();
}

void BuildUniformLoopAfterPartialReturn(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const after_exit{f.New()};
    IR::Block* const loop_body{f.New()};
    IR::Block* const skip{f.New()};
    IR::Block* const continue_block{f.New()};
    IR::Block* const loop_merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    ir.SetReg(IR::Reg::R2, ir.Imm32(2));
    ir.SetReg(IR::Reg::R3, ir.Imm32(0));
    f.If(head, ir.IGreaterThanEqual(lid, ir.Imm32(6), false), after_exit);
    IR::IREmitter exit{*f.Place()};
    exit.SetReg(IR::Reg::R2, exit.Imm32(5));
    f.Return();
    f.EndIf(after_exit);
    f.Place(after_exit);
    f.Loop(loop_body, continue_block, loop_merge);
    f.Place(loop_body);
    IR::IREmitter body{*loop_body};
    const IR::U32 count{body.IAdd(body.GetReg(IR::Reg::R3), body.Imm32(1))};
    body.SetReg(IR::Reg::R3, count);
    body.Barrier();
    f.Break(loop_body, body.IGreaterThanEqual(count, body.GetReg(IR::Reg::R2), false), loop_merge,
            skip);
    f.Place(skip);
    f.Place(continue_block);
    f.Repeat(loop_body, loop_merge);
    f.Place(loop_merge);
    IR::IREmitter tail{*loop_merge};
    Store(tail, tail.IMul(lid, tail.Imm32(4)), tail.GetReg(IR::Reg::R3));
    f.Return();
}

void BuildNestedDivergentBarrier(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const inner_merge{f.New()};
    IR::Block* const outer_merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    f.If(head, ir.ILessThan(lid, ir.Imm32(6), false), outer_merge);
    IR::Block* const outer{f.Place()};
    IR::IREmitter outer_ir{*outer};
    f.If(outer, outer_ir.IGreaterThanEqual(lid, outer_ir.Imm32(3), false), inner_merge);
    IR::IREmitter inner{*f.Place()};
    inner.Barrier();
    Store(inner, inner.IMul(lid, inner.Imm32(4)), inner.IAdd(lid, inner.Imm32(1)));
    f.EndIf(inner_merge);
    f.Place(inner_merge);
    IR::IREmitter merge{*inner_merge};
    Store(merge, merge.IAdd(merge.IMul(lid, merge.Imm32(4)), merge.Imm32(32)), merge.Imm32(50));
    f.EndIf(outer_merge);
    f.Place(outer_merge);
    f.Return();
}

void BuildUniformBranch(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    f.If(head, ir.IEqual(ir.GetReg(IR::Reg::R5), ir.Imm32(0)), merge);
    IR::IREmitter body{*f.Place()};
    body.Barrier();
    Store(body, body.IMul(lid, body.Imm32(4)), body.Imm32(1));
    f.EndIf(merge);
    f.Place(merge);
    f.Return();
}

void BuildBreakInsideIfOfDivergentLoop(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const loop_body{f.New()};
    IR::Block* const skip{f.New()};
    IR::Block* const if_merge{f.New()};
    IR::Block* const continue_block{f.New()};
    IR::Block* const loop_merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    ir.SetReg(IR::Reg::R3, ir.Imm32(0));
    f.Loop(loop_body, continue_block, loop_merge);
    f.Place(loop_body);
    IR::IREmitter body{*loop_body};
    body.Barrier();
    const IR::U32 next{body.IAdd(body.GetReg(IR::Reg::R3), body.Imm32(4))};
    body.SetReg(IR::Reg::R3, next);
    f.If(loop_body, body.IEqual(body.GetReg(IR::Reg::R5), body.Imm32(0)), if_merge);
    IR::Block* const breaking{f.Place()};
    IR::IREmitter breaking_ir{*breaking};
    f.Break(breaking,
            breaking_ir.IGreaterThanEqual(next, breaking_ir.IAdd(lid, breaking_ir.Imm32(6)), false),
            loop_merge, skip);
    f.Place(skip);
    f.EndIf(if_merge);
    f.Place(if_merge);
    f.Place(continue_block);
    f.Repeat(loop_body, loop_merge);
    f.Place(loop_merge);
    f.Return();
}

void BuildStridedLoopAfterPartialReturn(Fixture& f, u32 bound) {
    IR::Block* const head{f.Place()};
    IR::Block* const after_exit{f.New()};
    IR::Block* const loop_body{f.New()};
    IR::Block* const skip{f.New()};
    IR::Block* const continue_block{f.New()};
    IR::Block* const loop_merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    f.If(head, ir.IGreaterThanEqual(lid, ir.Imm32(bound), false), after_exit);
    f.Place();
    f.Return();
    f.EndIf(after_exit);
    f.Place(after_exit);
    IR::IREmitter start{*after_exit};
    start.SetReg(IR::Reg::R3, start.Imm32(0));
    f.Loop(loop_body, continue_block, loop_merge);
    f.Place(loop_body);
    IR::IREmitter body{*loop_body};
    const IR::U32 count{body.GetReg(IR::Reg::R3)};
    const IR::U32 index{body.IAdd(lid, body.IMul(count, body.Imm32(4)))};
    body.Barrier();
    Store(body, body.IMul(body.IAdd(body.IMul(lid, body.Imm32(8)), index), body.Imm32(4)),
          body.IAdd(lid, body.Imm32(100)));
    body.SetReg(IR::Reg::R3, body.IAdd(count, body.Imm32(1)));
    body.SetZFlag(body.IEqual(count, body.Imm32(0)));
    const IR::U32 next{body.IAdd(index, body.Imm32(4))};
    f.Break(loop_body, body.IGreaterThanEqual(next, body.Imm32(bound), false), loop_merge, skip);
    f.Place(skip);
    f.Place(continue_block);
    f.Repeat(loop_body, loop_merge);
    f.Place(loop_merge);
    IR::IREmitter tail{*loop_merge};
    Store(tail, tail.IAdd(tail.IMul(lid, tail.Imm32(4)), tail.Imm32(1024)),
          tail.GetReg(IR::Reg::R3));
    Store(tail, tail.IAdd(tail.IMul(lid, tail.Imm32(4)), tail.Imm32(2048)),
          IR::U32{tail.Select(tail.GetZFlag(), tail.Imm32(1), tail.Imm32(0))});
    f.Return();
}

Storage StridedLoopStorage(u32 bound) {
    Storage storage;
    for (u32 lid = 0; lid < (std::min)(bound, Invocations); ++lid) {
        u32 count{};
        for (u32 index = lid; index < bound; index += 4, ++count) {
            storage[(lid * 8 + index) * 4] = lid + 100;
        }
        storage[1024 + lid * 4] = count;
        storage[2048 + lid * 4] = count == 1 ? 1 : 0;
    }
    return storage;
}

void BuildBarrierOnSharedValue(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const inner_merge{f.New()};
    IR::Block* const outer_merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    ir.WriteShared(32, ir.IMul(lid, ir.Imm32(4)), ir.Imm32(1));
    ir.Barrier();
    f.If(head, ir.ILessThan(lid, ir.Imm32(4), false), outer_merge);
    IR::Block* const outer{f.Place()};
    IR::IREmitter outer_ir{*outer};
    const IR::U32 loaded{outer_ir.LoadShared(32, false, outer_ir.Imm32(0))};
    f.If(outer, outer_ir.IEqual(loaded, outer_ir.Imm32(1)), inner_merge);
    IR::IREmitter inner{*f.Place()};
    inner.Barrier();
    Store(inner, inner.IMul(lid, inner.Imm32(4)), inner.IAdd(lid, inner.Imm32(1)));
    f.EndIf(inner_merge);
    f.Place(inner_merge);
    f.EndIf(outer_merge);
    f.Place(outer_merge);
    f.Return();
}

void BuildStorageLoadUnderBarrier(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    f.If(head, ir.ILessThan(lid, ir.Imm32(4), false), merge);
    IR::IREmitter body{*f.Place()};
    body.Barrier();
    const IR::U32 loaded{body.Inst<IR::U32>(IR::Opcode::LoadStorage32, body.Imm32(0),
                                            body.IMul(lid, body.Imm32(4)))};
    Store(body, body.IMul(lid, body.Imm32(4)), loaded);
    f.EndIf(merge);
    f.Place(merge);
    f.Return();
}

void BuildNestedReturnBeforeBarrier(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const inner_merge{f.New()};
    IR::Block* const outer_merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    f.If(head, ir.ILessThan(lid, ir.Imm32(4), false), outer_merge);
    IR::Block* const outer{f.Place()};
    IR::IREmitter outer_ir{*outer};
    f.If(outer, outer_ir.ILessThan(lid, outer_ir.Imm32(2), false), inner_merge);
    f.Place();
    f.Return();
    f.EndIf(inner_merge);
    f.Place(inner_merge);
    IR::IREmitter merge{*inner_merge};
    merge.Barrier();
    f.EndIf(outer_merge);
    f.Place(outer_merge);
    f.Return();
}

void BuildReturnAfterBarrierInDivergentIf(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    f.If(head, ir.ILessThan(lid, ir.Imm32(4), false), merge);
    IR::IREmitter body{*f.Place()};
    body.Barrier();
    Store(body, body.IMul(lid, body.Imm32(4)), body.Imm32(1));
    f.Return();
    f.EndIf(merge);
    f.Place(merge);
    IR::IREmitter tail{*merge};
    Store(tail, tail.IMul(lid, tail.Imm32(4)), tail.Imm32(2));
    f.Return();
}

void BuildSharedWriteAfterBarrier(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    ir.WriteShared(32, ir.IMul(lid, ir.Imm32(4)), ir.IAdd(ir.IMul(lid, ir.Imm32(10)), ir.Imm32(1)));
    f.If(head, ir.ILessThan(lid, ir.Imm32(4), false), merge);
    IR::Block* const body_block{f.Place()};
    f.Link(head, body_block);
    f.Link(head, merge);
    f.Link(body_block, merge);
    IR::IREmitter body{*body_block};
    body.Barrier();
    const IR::U32 own{body.LoadShared(32, false, body.IMul(lid, body.Imm32(4)))};
    Store(body, body.IMul(lid, body.Imm32(4)), own);
    body.WriteShared(32, body.IMul(body.IAdd(lid, body.Imm32(4)), body.Imm32(4)), lid);
    f.EndIf(merge);
    f.Place(merge);
    f.Return();
}

void BuildSwizzleAddUnderBarrier(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    f.If(head, ir.ILessThan(lid, ir.Imm32(4), false), merge);
    IR::IREmitter body{*f.Place()};
    body.Barrier();
    const IR::F32 sum{body.FSwizzleAdd(body.Imm32(1.0f), body.Imm32(2.0f), body.Imm32(0xa5))};
    Store(body, body.IMul(lid, body.Imm32(4)), body.BitCast<IR::U32>(sum));
    f.EndIf(merge);
    f.Place(merge);
    f.Return();
}

void BuildBallotUnderBarrier(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    f.If(head, ir.ILessThan(lid, ir.Imm32(4), false), merge);
    IR::IREmitter body{*f.Place()};
    body.Barrier();
    Store(body, body.IMul(lid, body.Imm32(4)), body.SubgroupBallot(body.Imm1(true)));
    f.EndIf(merge);
    f.Place(merge);
    f.Return();
}

void BuildBarrierOnSharedValueAfterPartialReturn(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const after_exit{f.New()};
    IR::Block* const merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    ir.WriteShared(32, ir.IMul(lid, ir.Imm32(4)), ir.Imm32(1));
    ir.Barrier();
    f.If(head, ir.IGreaterThanEqual(lid, ir.Imm32(6), false), after_exit);
    f.Link(head, f.Place());
    f.Link(head, after_exit);
    f.Return();
    f.EndIf(after_exit);
    f.Place(after_exit);
    IR::IREmitter tail{*after_exit};
    const IR::U32 loaded{tail.LoadShared(32, false, tail.Imm32(0))};
    f.If(after_exit, tail.IEqual(loaded, tail.Imm32(1)), merge);
    IR::Block* const body_block{f.Place()};
    f.Link(after_exit, body_block);
    f.Link(after_exit, merge);
    f.Link(body_block, merge);
    IR::IREmitter body{*body_block};
    body.Barrier();
    Store(body, body.IMul(lid, body.Imm32(4)), body.IAdd(lid, body.Imm32(1)));
    f.EndIf(merge);
    f.Place(merge);
    f.Return();
}

void LoadStorage(IR::IREmitter& ir, const IR::U32& offset) {
    static_cast<void>(ir.Inst<IR::U32>(IR::Opcode::LoadStorage32, ir.Imm32(0), offset));
}

void BuildForcedIfBetweenUniformConstructs(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const uniform_merge{f.New()};
    IR::Block* const forced_merge{f.New()};
    IR::Block* const loop_body{f.New()};
    IR::Block* const skip{f.New()};
    IR::Block* const if_merge{f.New()};
    IR::Block* const continue_block{f.New()};
    IR::Block* const loop_merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    f.If(head, ir.IEqual(ir.GetReg(IR::Reg::R5), ir.Imm32(0)), uniform_merge);
    IR::IREmitter uniform{*f.Place()};
    LoadStorage(uniform, uniform.IMul(lid, uniform.Imm32(4)));
    f.EndIf(uniform_merge);
    f.Place(uniform_merge);
    IR::IREmitter before{*uniform_merge};
    f.If(uniform_merge, before.ILessThan(lid, before.Imm32(4), false), forced_merge);
    IR::IREmitter forced{*f.Place()};
    forced.Barrier();
    Store(forced, forced.IMul(lid, forced.Imm32(4)), forced.IAdd(lid, forced.Imm32(1)));
    f.EndIf(forced_merge);
    f.Place(forced_merge);
    IR::IREmitter after{*forced_merge};
    LoadStorage(after, after.IMul(lid, after.Imm32(4)));
    after.SetReg(IR::Reg::R3, after.Imm32(0));
    f.Loop(loop_body, continue_block, loop_merge);
    f.Place(loop_body);
    IR::IREmitter body{*loop_body};
    const IR::U32 count{body.IAdd(body.GetReg(IR::Reg::R3), body.Imm32(1))};
    body.SetReg(IR::Reg::R3, count);
    f.If(loop_body, body.IEqual(body.GetReg(IR::Reg::R5), body.Imm32(0)), if_merge);
    IR::Block* const breaking{f.Place()};
    IR::IREmitter breaking_ir{*breaking};
    f.Break(breaking, breaking_ir.IGreaterThanEqual(count, breaking_ir.Imm32(2), false), loop_merge,
            skip);
    f.Place(skip);
    f.EndIf(if_merge);
    f.Place(if_merge);
    f.Place(continue_block);
    f.Repeat(loop_body, loop_merge);
    f.Place(loop_merge);
    IR::IREmitter tail{*loop_merge};
    LoadStorage(tail, tail.IMul(lid, tail.Imm32(4)));
    Store(tail, tail.IAdd(tail.IMul(lid, tail.Imm32(4)), tail.Imm32(64)), tail.GetReg(IR::Reg::R3));
    f.Return();
}

void BuildDivergentIfRightAfterEndIf(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const first_merge{f.New()};
    IR::Block* const merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    f.If(head, ir.ILessThan(lid, ir.Imm32(6), false), first_merge);
    IR::IREmitter first{*f.Place()};
    Store(first, first.IMul(lid, first.Imm32(4)), lid);
    f.EndIf(first_merge);
    f.If(head, ir.ILessThan(lid, ir.Imm32(4), false), merge);
    IR::IREmitter body{*f.Place()};
    body.Barrier();
    f.EndIf(merge);
    f.Place(merge);
    f.Return();
}

void BuildDivergentLoopRepeatingRightAfterBreak(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const loop_body{f.New()};
    IR::Block* const skip{f.New()};
    IR::Block* const loop_merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    ir.SetReg(IR::Reg::R3, ir.Imm32(0));
    f.Loop(loop_body, loop_body, loop_merge);
    f.Place(loop_body);
    IR::IREmitter body{*loop_body};
    const IR::U32 count{body.IAdd(body.GetReg(IR::Reg::R3), body.Imm32(1))};
    body.SetReg(IR::Reg::R3, count);
    body.Barrier();
    f.Break(loop_body, body.IGreaterThanEqual(count, body.IAdd(lid, body.Imm32(1)), false),
            loop_merge, skip);
    f.Repeat(loop_body, loop_merge);
    f.Place(loop_merge);
    f.Return();
}

void BuildDivergentDoWhileBeforeForcedIf(Fixture& f) {
    IR::Block* const head{f.Place()};
    IR::Block* const loop_body{f.New()};
    IR::Block* const continue_block{f.New()};
    IR::Block* const loop_merge{f.New()};
    IR::Block* const inner_merge{f.New()};
    IR::Block* const forced_merge{f.New()};
    IR::IREmitter ir{*head};
    const IR::U32 lid{Lid(ir)};
    ir.WriteShared(32, ir.IMul(lid, ir.Imm32(4)), ir.IAdd(lid, ir.Imm32(10)));
    ir.SetReg(IR::Reg::R3, ir.Imm32(0));
    f.Loop(loop_body, continue_block, loop_merge);
    f.Place(loop_body);
    IR::IREmitter body{*loop_body};
    const IR::U32 count{body.GetReg(IR::Reg::R3)};
    body.Barrier();
    Store(body, body.IMul(body.IAdd(body.IMul(lid, body.Imm32(8)), count), body.Imm32(4)),
          body.IAdd(lid, body.Imm32(100)));
    body.SetReg(IR::Reg::R3, body.IAdd(count, body.Imm32(1)));
    f.Place(continue_block);
    IR::IREmitter next{*continue_block};
    f.Repeat(loop_body, loop_merge,
             next.ConditionRef(
                 next.ILessThan(next.GetReg(IR::Reg::R3), next.IAdd(lid, next.Imm32(1)), false)));
    f.Place(loop_merge);
    IR::IREmitter after{*loop_merge};
    Store(after, after.IAdd(after.IMul(lid, after.Imm32(4)), after.Imm32(1024)),
          after.GetReg(IR::Reg::R3));
    Store(after, after.IAdd(after.IMul(lid, after.Imm32(4)), after.Imm32(1536)),
          IR::U32{after.LoadShared(32, false, after.IMul(lid, after.Imm32(4)))});
    f.If(loop_merge, after.ILessThan(lid, after.Imm32(4), false), forced_merge);
    IR::Block* const forced{f.Place()};
    IR::IREmitter forced_ir{*forced};
    forced_ir.SetReg(IR::Reg::R1, forced_ir.Imm32(7));
    f.If(forced, forced_ir.IEqual(forced_ir.GetReg(IR::Reg::R1), forced_ir.Imm32(7)), inner_merge);
    IR::IREmitter inner{*f.Place()};
    inner.Barrier();
    Store(inner, inner.IAdd(inner.IMul(lid, inner.Imm32(4)), inner.Imm32(2048)),
          inner.IAdd(lid, inner.Imm32(1)));
    f.EndIf(inner_merge);
    f.Place(inner_merge);
    f.EndIf(forced_merge);
    f.Place(forced_merge);
    IR::IREmitter tail{*forced_merge};
    Store(tail, tail.IAdd(tail.IMul(lid, tail.Imm32(4)), tail.Imm32(2560)),
          tail.GetReg(IR::Reg::R1));
    f.Return();
}

Storage DoWhileStorage() {
    Storage storage;
    for (u32 lid = 0; lid < Invocations; ++lid) {
        for (u32 count = 0; count <= lid; ++count) {
            storage[(lid * 8 + count) * 4] = lid + 100;
        }
        storage[1024 + lid * 4] = lid + 1;
        storage[1536 + lid * 4] = lid + 10;
        if (lid < 4) {
            storage[2048 + lid * 4] = lid + 1;
        }
        storage[2560 + lid * 4] = lid < 4 ? 7 : 0;
    }
    return storage;
}

constexpr u64 S2rTidX = 0xf0c8000002170000ULL;
constexpr u64 IsetpLaneNotZero = 0x366a038000070007ULL;
constexpr u64 ExitIfP0 = 0xe30000000000000fULL;
constexpr u64 BarSync = 0xf0a81b8000070000ULL;
constexpr u64 S2rTidXToR1 = 0xf0c8000002170001ULL;
constexpr u64 Exit = 0xe30000000007000fULL;
constexpr u32 LeadingBarrierAddress = 8;

class PartialReturnEnv final : public Shader::Environment {
public:
    explicit PartialReturnEnv(u32 leading_read_to_replace_ = 0)
        : leading_read_to_replace{leading_read_to_replace_} {
        stage = Shader::Stage::Compute;
    }
    u64 ReadInstruction(u32 address) override {
        static constexpr std::array code{BarSync,  S2rTidX, IsetpLaneNotZero,
                                         ExitIfP0, BarSync, Exit};
        for (u32 i = 0; i < code.size(); ++i) {
            if (address != 8U + i * 8U + (i / 3U) * 8U) {
                continue;
            }
            if (address == LeadingBarrierAddress && ++leading_reads == leading_read_to_replace) {
                return S2rTidXToR1;
            }
            return code[i];
        }
        return Exit;
    }
    u32 ReadCbufValue(u32, u32) override {
        return 0;
    }
    Shader::TextureType ReadTextureType(u32) override {
        return Shader::TextureType::Color2D;
    }
    Shader::TexturePixelFormat ReadTexturePixelFormat(u32) override {
        return Shader::TexturePixelFormat::A8B8G8R8_UNORM;
    }
    bool IsTexturePixelFormatInteger(u32) override {
        return false;
    }
    u32 ReadViewportTransformState() override {
        return 1;
    }
    u32 TextureBoundBuffer() const override {
        return 0;
    }
    u32 LocalMemorySize() const override {
        return 0;
    }
    u32 SharedMemorySize() const override {
        return 4;
    }
    std::array<u32, 3> WorkgroupSize() const override {
        return {Invocations, 1, 1};
    }
    bool HasHLEMacroState() const override {
        return false;
    }
    std::optional<Shader::ReplaceConstant> GetReplaceConstBuffer(u32, u32) override {
        return std::nullopt;
    }
    void Dump(u64, u64) override {}

    u32 leading_reads{};

private:
    u32 leading_read_to_replace;
};

struct Translated {
    Shader::ObjectPool<IR::Inst> insts;
    Shader::ObjectPool<IR::Block> blocks;
    Shader::ObjectPool<Shader::Maxwell::Flow::Block> flow_blocks;
    IR::Program program;

    Translated(PartialReturnEnv& env, const Shader::HostTranslateInfo& host_info) {
        Shader::Maxwell::Flow::CFG cfg{env, flow_blocks, Shader::Maxwell::Location{8}};
        program = Shader::Maxwell::TranslateProgram(insts, blocks, env, cfg, host_info);
    }
};

Shader::HostTranslateInfo HostWithSharedLimit(u32 limit) {
    Shader::HostTranslateInfo host_info{RadvLikeHostInfo()};
    host_info.max_compute_shared_memory_size = limit;
    return host_info;
}

constexpr u32 PartialReturnSharedWithSlot = 16 + Shader::Optimization::InactiveSharedBytes;
}

TEST_CASE("Replay a pipeline cache through the barrier analysis", "[.barrier_replay]") {
    const char* const cache = std::getenv("ORCHID_BARRIER_REPLAY_CACHE");
    const char* const out_env = std::getenv("ORCHID_BARRIER_REPLAY_OUT");
    REQUIRE(cache != nullptr);
    REQUIRE(out_env != nullptr);
    const fs::path out{out_env};
    fs::create_directories(out);
    std::ofstream report{out / "report.tsv"};
    report << "hash\tworkgroup\tbarriers\tdivergent\n";

    const Shader::Profile profile = RadvLikeProfile();
    const Shader::HostTranslateInfo host_info = RadvLikeHostInfo();
    Shader::HostTranslateInfo bail_host_info = host_info;
    bail_host_info.max_compute_shared_memory_size = 0;
    Shader::HostTranslateInfo native_host_info = bail_host_info;
    native_host_info.native_divergent_barriers = true;
    size_t programs{};
    size_t failed{};
    size_t with_barriers{};
    size_t with_divergent{};
    size_t stripped{};
    size_t kept{};
    VideoCommon::LoadPipelines(
        std::stop_token{}, cache, VulkanCacheVersion,
        [&](std::ifstream& file, VideoCommon::FileEnvironment env) {
            Vulkan::ComputePipelineCacheKey key;
            file.read(reinterpret_cast<char*>(&key), sizeof(key));
            ++programs;
            const std::string name = fmt::format("{:016x}", key.unique_hash);
            const auto translate = [&](const Shader::HostTranslateInfo& info, auto&& use) {
                Shader::ObjectPool<Shader::IR::Inst> inst_pool;
                Shader::ObjectPool<Shader::IR::Block> block_pool;
                Shader::ObjectPool<Shader::Maxwell::Flow::Block> flow_pool;
                Shader::Maxwell::Flow::CFG cfg{env, flow_pool, env.StartAddress()};
                use(Shader::Maxwell::TranslateProgram(inst_pool, block_pool, env, cfg, info));
            };
            try {
                translate(host_info, [&](Shader::IR::Program&& program) {
                    const size_t barriers = CountBarriers(program);
                    const size_t divergent =
                        Shader::Optimization::DivergentBarriers(program).size();
                    with_barriers += barriers != 0;
                    with_divergent += divergent != 0;
                    report << name << '\t' << key.workgroup_size[0] << 'x' << key.workgroup_size[1]
                           << 'x' << key.workgroup_size[2] << '\t' << barriers << '\t' << divergent
                           << '\n';
                    if (barriers != 0) {
                        std::ofstream{out / (name + ".ir")} << Shader::IR::DumpProgram(program);
                        std::ofstream{out / (name + ".ast")} << DumpSyntax(program);
                        WriteWords(out / (name + ".spv"),
                                   Shader::Backend::SPIRV::EmitSPIRV(profile, program));
                    }
                    CHECK(divergent == 0);
                });
                bool removed{};
                translate(bail_host_info, [&](Shader::IR::Program&& program) {
                    removed = program.info.removed_divergent_barriers != 0;
                    stripped += removed;
                    CHECK(Shader::Optimization::DivergentBarriers(program).empty());
                    CHECK_FALSE(program.info.keeps_divergent_barriers);
                    if (removed) {
                        WriteWords(out / (name + ".bail.spv"),
                                   Shader::Backend::SPIRV::EmitSPIRV(profile, program));
                    }
                });
                translate(native_host_info, [&](Shader::IR::Program&& program) {
                    kept += program.info.keeps_divergent_barriers;
                    CHECK(program.info.keeps_divergent_barriers == removed);
                    CHECK(program.info.removed_divergent_barriers == 0);
                });
            } catch (const Shader::Exception& exception) {
                ++failed;
                report << name << "\tfailed\t" << exception.what() << '\n';
            }
        },
        [&](std::ifstream& file, std::vector<VideoCommon::FileEnvironment>) {
            Vulkan::GraphicsPipelineCacheKey key;
            file.read(reinterpret_cast<char*>(&key), sizeof(key));
        });
    report << "# compute programs " << programs << ", failed " << failed << ", with barriers "
           << with_barriers << ", with divergent barriers " << with_divergent
           << ", stripped on bail " << stripped << ", kept on native bail " << kept << '\n';
    REQUIRE(programs != 0);
    REQUIRE(failed == 0);
    REQUIRE(stripped != 0);
    REQUIRE(kept == stripped);
}

TEST_CASE("Uniform barrier pass keeps a partial return and a divergent if in step",
          "[video_core][shader][barrier]") {
    Fixture f;
    BuildPartialReturnWithForcedBarrier(f);
    REQUIRE(Shader::Optimization::DivergentBarriers(f.program).size() == 1);
    REQUIRE(f.MakeUniform());
    CHECK(Shader::Optimization::DivergentBarriers(f.program).empty());
    const Outcome outcome{Simulate(f.program)};
    CHECK(outcome.uniform);
    CHECK(outcome.barriers == 1);
    CHECK(outcome.faults.empty());
    CHECK(outcome.storage == PartialReturnStorage);
}

TEST_CASE("Uniform barrier pass leaves control flow edges SSA construction can follow",
          "[video_core][shader][barrier]") {
    Fixture f;
    BuildPartialReturnWithForcedBarrier(f);
    REQUIRE(f.MakeUniform());
    CHECK(BlocksReachTheirMerge(f.program));
    f.program.post_order_blocks = IR::PostOrder(f.program.syntax_list.front());
    Shader::Optimization::SsaRewritePass(f.program);
    const Outcome outcome{Simulate(f.program)};
    CHECK(outcome.uniform);
    CHECK(outcome.faults.empty());
    CHECK(outcome.storage == PartialReturnStorage);
}

TEST_CASE("Uniform barrier pass restores uniform registers written before a partial return",
          "[video_core][shader][barrier]") {
    Fixture f;
    BuildUniformLoopAfterPartialReturn(f);
    REQUIRE(Shader::Optimization::DivergentBarriers(f.program).size() == 1);
    REQUIRE(f.MakeUniform());
    CHECK(Shader::Optimization::DivergentBarriers(f.program).empty());
    const Outcome outcome{Simulate(f.program)};
    CHECK(outcome.uniform);
    CHECK(outcome.barriers == 2);
    CHECK(outcome.faults.empty());
    const Storage expected{{0, 2}, {4, 2}, {8, 2}, {12, 2}, {16, 2}, {20, 2}};
    CHECK(outcome.storage == expected);
}

TEST_CASE("Uniform barrier pass combines nested divergent conditions",
          "[video_core][shader][barrier]") {
    Fixture f;
    BuildNestedDivergentBarrier(f);
    REQUIRE(Shader::Optimization::DivergentBarriers(f.program).size() == 1);
    REQUIRE(f.MakeUniform());
    CHECK(Shader::Optimization::DivergentBarriers(f.program).empty());
    const Outcome outcome{Simulate(f.program)};
    CHECK(outcome.uniform);
    CHECK(outcome.barriers == 1);
    CHECK(outcome.faults.empty());
    const Storage expected{{12, 4},  {16, 5},  {20, 6},  {32, 50}, {36, 50},
                           {40, 50}, {44, 50}, {48, 50}, {52, 50}};
    CHECK(outcome.storage == expected);
}

TEST_CASE("Uniform barrier pass keeps shared loads of forced invocations out of other writes",
          "[video_core][shader][barrier]") {
    Fixture f;
    BuildSharedWriteAfterBarrier(f);
    REQUIRE(f.MakeUniform());
    const Outcome outcome{Simulate(f.program)};
    CHECK(outcome.uniform);
    CHECK(outcome.faults == std::vector<std::string>{});
    const Storage expected{{0, 1}, {4, 11}, {8, 21}, {12, 31}};
    CHECK(outcome.storage == expected);
}

TEST_CASE("Uniform barrier pass runs a strided loop after a partial return in step",
          "[video_core][shader][barrier]") {
    const u32 bound{GENERATE(4U, 5U, 8U)};
    Fixture f;
    BuildStridedLoopAfterPartialReturn(f, bound);
    REQUIRE_FALSE(Shader::Optimization::DivergentBarriers(f.program).empty());
    REQUIRE(f.MakeUniform());
    CHECK(Shader::Optimization::DivergentBarriers(f.program).empty());
    const Outcome outcome{Simulate(f.program)};
    CHECK(outcome.uniform);
    CHECK(outcome.barriers == (bound > Invocations / 2 ? 8 : 4));
    CHECK(outcome.faults == std::vector<std::string>{});
    CHECK(outcome.storage == StridedLoopStorage(bound));
}

TEST_CASE("Uniform barrier pass forces conditions on shared loads of forced invocations",
          "[video_core][shader][barrier]") {
    Fixture f;
    BuildBarrierOnSharedValue(f);
    REQUIRE(f.MakeUniform());
    CHECK(Shader::Optimization::DivergentBarriers(f.program).empty());
    const Outcome outcome{Simulate(f.program)};
    CHECK(outcome.uniform);
    CHECK(outcome.barriers == 2);
    CHECK(outcome.faults == std::vector<std::string>{});
    const Storage expected{{0, 1}, {4, 2}, {8, 3}, {12, 4}};
    CHECK(outcome.storage == expected);
}

TEST_CASE("Uniform barrier pass forces ifs around lane-local swizzle adds",
          "[video_core][shader][barrier]") {
    Fixture f;
    BuildSwizzleAddUnderBarrier(f);
    REQUIRE(f.MakeUniform());
    CHECK(Shader::Optimization::DivergentBarriers(f.program).empty());
}

TEST_CASE("Uniform barrier pass leaves uniform branches alone", "[video_core][shader][barrier]") {
    Fixture f;
    BuildUniformBranch(f);
    const size_t nodes{f.program.syntax_list.size()};
    CHECK(Shader::Optimization::DivergentBarriers(f.program).empty());
    REQUIRE(f.MakeUniform());
    CHECK(f.program.syntax_list.size() == nodes);
    const Outcome outcome{Simulate(f.program)};
    CHECK(outcome.uniform);
    CHECK(outcome.barriers == 1);
    CHECK(outcome.storage.size() == Invocations);
}

TEST_CASE("Uniform barrier pass rejects shapes it cannot keep in step",
          "[video_core][shader][barrier]") {
    const auto check{[](void (*build)(Fixture&)) {
        Fixture f;
        build(f);
        const size_t nodes{f.program.syntax_list.size()};
        CHECK_FALSE(Shader::Optimization::DivergentBarriers(f.program).empty());
        CHECK_FALSE(f.MakeUniform());
        CHECK(f.program.syntax_list.size() == nodes);
    }};
    SECTION("break inside a condition of a loop whose trip count depends on the invocation") {
        check(BuildBreakInsideIfOfDivergentLoop);
    }
    SECTION("storage load the guard cannot predicate") {
        check(BuildStorageLoadUnderBarrier);
    }
    SECTION("return nested in two divergent conditions") {
        check(BuildNestedReturnBeforeBarrier);
    }
    SECTION("return after the barrier inside the divergent condition") {
        check(BuildReturnAfterBarrierInDivergentIf);
    }
    SECTION("subgroup ballot that would see the forced invocations") {
        check(BuildBallotUnderBarrier);
    }
    SECTION("divergent condition that does not follow a block") {
        check(BuildDivergentIfRightAfterEndIf);
    }
    SECTION("divergent loop that repeats right after its break") {
        check(BuildDivergentLoopRepeatingRightAfterBreak);
    }
}

TEST_CASE("Uniform barrier pass keeps uniform constructs around a forced one as they are",
          "[video_core][shader][barrier]") {
    Fixture f;
    BuildForcedIfBetweenUniformConstructs(f);
    REQUIRE(Shader::Optimization::DivergentBarriers(f.program).size() == 1);
    REQUIRE(f.MakeUniform());
    CHECK(Shader::Optimization::DivergentBarriers(f.program).empty());
    const Outcome outcome{Simulate(f.program)};
    CHECK(outcome.uniform);
    CHECK(outcome.barriers == 1);
    CHECK(outcome.faults == std::vector<std::string>{});
    Storage expected;
    for (u32 lid = 0; lid < Invocations; ++lid) {
        if (lid < 4) {
            expected[lid * 4] = lid + 1;
        }
        expected[64 + lid * 4] = 2;
    }
    CHECK(outcome.storage == expected);
}

TEST_CASE("Uniform barrier pass runs a divergent do-while in step and lets a later forced if "
          "write registers for every invocation",
          "[video_core][shader][barrier]") {
    Fixture f;
    BuildDivergentDoWhileBeforeForcedIf(f);
    REQUIRE(Shader::Optimization::DivergentBarriers(f.program).size() == 2);
    REQUIRE(f.MakeUniform());
    CHECK(Shader::Optimization::DivergentBarriers(f.program).empty());
    const Outcome outcome{Simulate(f.program)};
    CHECK(outcome.uniform);
    CHECK(outcome.barriers == 4 * Invocations + 1);
    CHECK(outcome.faults == std::vector<std::string>{});
    CHECK(outcome.storage == DoWhileStorage());
}

TEST_CASE("Uniform barrier pass forces conditions on shared loads after a partial return",
          "[video_core][shader][barrier]") {
    Fixture f;
    BuildBarrierOnSharedValueAfterPartialReturn(f);
    REQUIRE(f.MakeUniform());
    CHECK(Shader::Optimization::DivergentBarriers(f.program).empty());
    const Outcome outcome{Simulate(f.program)};
    CHECK(outcome.uniform);
    CHECK(outcome.faults == std::vector<std::string>{});
    const Storage expected{{0, 1}, {4, 2}, {8, 3}, {12, 4}, {16, 5}, {20, 6}};
    CHECK(outcome.storage == expected);
}

TEST_CASE("Translator keeps a barrier after a partial return in step or bails per host",
          "[video_core][shader][barrier]") {
    SECTION("shared memory and the inactive slot fit exactly") {
        PartialReturnEnv env;
        Translated t{env, HostWithSharedLimit(PartialReturnSharedWithSlot)};
        CHECK(Shader::Optimization::DivergentBarriers(t.program).empty());
        CHECK(CountBarriers(t.program) != 0);
        CHECK(t.program.info.removed_divergent_barriers == 0);
        CHECK_FALSE(t.program.info.keeps_divergent_barriers);
    }
    SECTION("one byte short of the slot strips the divergent barrier") {
        PartialReturnEnv env;
        Translated t{env, HostWithSharedLimit(PartialReturnSharedWithSlot - 1)};
        CHECK(Shader::Optimization::DivergentBarriers(t.program).empty());
        CHECK(CountBarriers(t.program) == 1);
        CHECK(t.program.info.removed_divergent_barriers == 1);
        CHECK_FALSE(t.program.info.keeps_divergent_barriers);
    }
    SECTION("a host with native divergent barriers keeps it") {
        PartialReturnEnv env;
        Shader::HostTranslateInfo host_info{HostWithSharedLimit(PartialReturnSharedWithSlot - 1)};
        host_info.native_divergent_barriers = true;
        Translated t{env, host_info};
        CHECK(Shader::Optimization::DivergentBarriers(t.program).size() == 1);
        CHECK(t.program.info.removed_divergent_barriers == 0);
        CHECK(t.program.info.keeps_divergent_barriers);
    }
    SECTION("a shadow with another barrier count falls back to the conditional barrier pass") {
        PartialReturnEnv counting;
        Translated{counting, HostWithSharedLimit(PartialReturnSharedWithSlot - 1)};
        PartialReturnEnv env{counting.leading_reads};
        Translated t{env, HostWithSharedLimit(PartialReturnSharedWithSlot - 1)};
        CHECK(env.leading_reads == counting.leading_reads);
        CHECK(Shader::Optimization::DivergentBarriers(t.program).empty());
        CHECK(CountBarriers(t.program) == 1);
        CHECK(t.program.info.removed_divergent_barriers == 1);
        CHECK_FALSE(t.program.info.keeps_divergent_barriers);
    }
}

TEST_CASE("Only NVIDIA from Volta on keeps divergent barriers natively",
          "[video_core][shader][barrier]") {
    using Vulkan::NvidiaArchitecture;
    CHECK_FALSE(Vulkan::KeepsDivergentBarriersNatively(true, NvidiaArchitecture::Arch_Pascal));
    CHECK(Vulkan::KeepsDivergentBarriersNatively(true, NvidiaArchitecture::Arch_Volta));
    CHECK(Vulkan::KeepsDivergentBarriersNatively(true, NvidiaArchitecture::Arch_AmpereOrNewer));
    CHECK_FALSE(Vulkan::KeepsDivergentBarriersNatively(false, NvidiaArchitecture::Arch_Volta));
    CHECK_FALSE(
        Vulkan::KeepsDivergentBarriersNatively(false, NvidiaArchitecture::Arch_AmpereOrNewer));
}
