// SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <optional>
#include <unordered_set>
#include <vector>

#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/frontend/ir/program.h"
#include "shader_recompiler/ir_opt/passes.h"

namespace Shader::Optimization {
namespace {
using NodeType = IR::AbstractSyntaxNode::Type;

bool IsDivergentSource(const IR::Inst& inst) {
    switch (inst.GetOpcode()) {
    case IR::Opcode::LocalInvocationId:
    case IR::Opcode::InvocationId:
    case IR::Opcode::InvocationInfo:
    case IR::Opcode::SampleId:
    case IR::Opcode::IsHelperInvocation:
    case IR::Opcode::GetAttribute:
    case IR::Opcode::GetAttributeU32:
    case IR::Opcode::GetAttributeIndexed:
    case IR::Opcode::IsbeRead:
    case IR::Opcode::IsbeReadOutput:
    case IR::Opcode::LoadLocal:
    case IR::Opcode::LaneId:
    case IR::Opcode::SubgroupBallot:
    case IR::Opcode::SubgroupEqMask:
    case IR::Opcode::SubgroupLtMask:
    case IR::Opcode::SubgroupLeMask:
    case IR::Opcode::SubgroupGtMask:
    case IR::Opcode::SubgroupGeMask:
    case IR::Opcode::FSwizzleAdd:
    case IR::Opcode::DPdxFine:
    case IR::Opcode::DPdyFine:
    case IR::Opcode::DPdxCoarse:
    case IR::Opcode::DPdyCoarse:
    case IR::Opcode::GetInBoundsFromOp:
        return true;
    case IR::Opcode::ConditionRef:
        return false;
    default:
        return inst.MayHaveSideEffects() && inst.Type() != IR::Type::Void;
    }
}

size_t MatchingEnd(const IR::AbstractSyntaxList& syntax_list, size_t index) {
    size_t depth{};
    for (; index < syntax_list.size(); ++index) {
        switch (syntax_list[index].type) {
        case NodeType::If:
        case NodeType::Loop:
            ++depth;
            break;
        case NodeType::EndIf:
        case NodeType::Repeat:
            if (--depth == 0) {
                return index;
            }
            break;
        default:
            break;
        }
    }
    throw LogicError("Unbalanced syntax list");
}

bool IsSharedLoad(IR::Opcode opcode) {
    switch (opcode) {
    case IR::Opcode::LoadSharedU8:
    case IR::Opcode::LoadSharedS8:
    case IR::Opcode::LoadSharedU16:
    case IR::Opcode::LoadSharedS16:
    case IR::Opcode::LoadSharedU32:
    case IR::Opcode::LoadSharedU64:
    case IR::Opcode::LoadSharedU128:
        return true;
    default:
        return false;
    }
}

std::unordered_set<const IR::Inst*> SlotLoads(const IR::Program& program,
                                              const UniformBarrierPlan& plan) {
    const auto& syntax_list{program.syntax_list};
    std::vector<size_t> forced_ends;
    std::unordered_set<const IR::Inst*> loads;
    bool exited{};
    for (size_t index = 0; index < syntax_list.size(); ++index) {
        std::erase(forced_ends, index);
        if (std::ranges::find(plan.forced_ifs, index) != plan.forced_ifs.end() ||
            std::ranges::find(plan.forced_loops, index) != plan.forced_loops.end()) {
            forced_ends.push_back(MatchingEnd(syntax_list, index));
        }
        if (std::ranges::find(plan.exit_ifs, index) != plan.exit_ifs.end()) {
            exited = true;
            index = MatchingEnd(syntax_list, index);
            continue;
        }
        const IR::AbstractSyntaxNode& node{syntax_list[index]};
        if (node.type != NodeType::Block || (forced_ends.empty() && !exited)) {
            continue;
        }
        for (const IR::Inst& inst : node.data.block->Instructions()) {
            if (IsSharedLoad(inst.GetOpcode())) {
                loads.insert(&inst);
            }
        }
    }
    return loads;
}

class Divergence {
public:
    Divergence(const IR::Program& program_, const std::unordered_set<const IR::Inst*>& slot_loads_)
        : program{program_}, slot_loads{slot_loads_}, divergent_loops(program.syntax_list.size()) {
        while (Walk()) {
        }
    }

    std::vector<IR::Inst*> barriers;

    std::optional<UniformBarrierPlan> Plan() const {
        const auto& syntax_list{program.syntax_list};
        const std::unordered_set<const IR::Inst*> divergent_barriers(barriers.begin(),
                                                                     barriers.end());
        const auto divergent_construct{[&](size_t node) {
            const IR::AbstractSyntaxNode& construct{syntax_list[node]};
            return construct.type == NodeType::Loop ? bool{divergent_loops[node]}
                                                    : IsDivergent(construct.data.if_node.cond);
        }};
        UniformBarrierPlan plan;
        std::vector<size_t> stack;
        std::vector<size_t> pending_exits;
        std::unordered_set<size_t> exit_enclosers;
        bool unsupported_exit{};
        for (size_t index = 0; index < syntax_list.size(); ++index) {
            const IR::AbstractSyntaxNode& node{syntax_list[index]};
            switch (node.type) {
            case NodeType::Block: {
                const auto& insts{node.data.block->Instructions()};
                if (std::ranges::none_of(insts, [&](const IR::Inst& inst) {
                        return divergent_barriers.contains(&inst);
                    })) {
                    break;
                }
                if (unsupported_exit) {
                    return std::nullopt;
                }
                for (const size_t construct : stack) {
                    if (!divergent_construct(construct)) {
                        continue;
                    }
                    auto& forced{syntax_list[construct].type == NodeType::Loop ? plan.forced_loops
                                                                               : plan.forced_ifs};
                    if (std::ranges::find(forced, construct) == forced.end()) {
                        forced.push_back(construct);
                    }
                }
                plan.exit_ifs.insert(plan.exit_ifs.end(), pending_exits.begin(),
                                     pending_exits.end());
                pending_exits.clear();
                break;
            }
            case NodeType::If:
            case NodeType::Loop:
                stack.push_back(index);
                break;
            case NodeType::EndIf:
            case NodeType::Repeat:
                stack.pop_back();
                break;
            case NodeType::Return:
            case NodeType::Unreachable:
                exit_enclosers.insert(stack.begin(), stack.end());
                if (std::ranges::none_of(stack, divergent_construct)) {
                    break;
                }
                if (node.type == NodeType::Return && stack.size() == 1 &&
                    syntax_list[stack.front()].type == NodeType::If &&
                    syntax_list[index + 1].type == NodeType::EndIf) {
                    pending_exits.push_back(stack.front());
                } else {
                    unsupported_exit = true;
                }
                break;
            case NodeType::Break:
                break;
            }
        }
        const auto encloses_exit{[&](size_t forced) { return exit_enclosers.contains(forced); }};
        if (std::ranges::any_of(plan.forced_ifs, encloses_exit) ||
            std::ranges::any_of(plan.forced_loops, encloses_exit)) {
            return std::nullopt;
        }
        return plan;
    }

private:
    struct Construct {
        size_t node;
        bool divergent;
    };

    bool IsDivergent(const IR::Value& value) const {
        return !value.IsImmediate() && values.contains(value.InstRecursive());
    }

    bool Mark(const IR::Inst& inst, bool divergent_loop, bool divergent_merge) {
        if (values.contains(&inst)) {
            return false;
        }
        bool divergent{divergent_loop || IsDivergentSource(inst) || slot_loads.contains(&inst) ||
                       (divergent_merge && inst.GetOpcode() == IR::Opcode::Phi)};
        for (size_t arg = 0; !divergent && arg < inst.NumArgs(); ++arg) {
            divergent = IsDivergent(inst.Arg(arg));
        }
        return divergent && values.insert(&inst).second;
    }

    bool MarkLoop(size_t node) {
        if (divergent_loops[node]) {
            return false;
        }
        divergent_loops[node] = true;
        return true;
    }

    bool Walk() {
        std::vector<Construct> stack;
        bool exited{};
        bool changed{};
        barriers.clear();
        const auto& syntax_list{program.syntax_list};
        for (size_t index = 0; index < syntax_list.size(); ++index) {
            const IR::AbstractSyntaxNode& node{syntax_list[index]};
            const bool divergent_flow{exited || std::ranges::any_of(stack, &Construct::divergent)};
            switch (node.type) {
            case NodeType::Block: {
                const bool divergent_loop{std::ranges::any_of(stack, [&](const Construct& c) {
                    return syntax_list[c.node].type == NodeType::Loop && c.divergent;
                })};
                const bool divergent_merge{divergent_merges.contains(node.data.block)};
                for (IR::Inst& inst : node.data.block->Instructions()) {
                    if (inst.GetOpcode() == IR::Opcode::Barrier && divergent_flow) {
                        barriers.push_back(&inst);
                    }
                    changed |= Mark(inst, divergent_loop, divergent_merge);
                }
                break;
            }
            case NodeType::If: {
                const bool divergent{IsDivergent(node.data.if_node.cond)};
                if (divergent) {
                    changed |= divergent_merges.insert(node.data.if_node.merge).second;
                }
                stack.push_back({index, divergent});
                break;
            }
            case NodeType::Loop:
                stack.push_back({index, divergent_loops[index]});
                break;
            case NodeType::Break: {
                if (std::ranges::none_of(stack, &Construct::divergent) &&
                    !IsDivergent(node.data.break_node.cond)) {
                    break;
                }
                const auto loop{
                    std::ranges::find_if(stack.rbegin(), stack.rend(), [&](const Construct& c) {
                        return syntax_list[c.node].type == NodeType::Loop;
                    })};
                if (loop != stack.rend()) {
                    changed |= MarkLoop(loop->node);
                }
                break;
            }
            case NodeType::EndIf:
                stack.pop_back();
                break;
            case NodeType::Repeat: {
                const size_t loop{stack.back().node};
                if (IsDivergent(node.data.repeat.cond)) {
                    changed |= MarkLoop(loop);
                }
                if (divergent_loops[loop]) {
                    changed |= divergent_merges.insert(node.data.repeat.merge).second;
                }
                stack.pop_back();
                break;
            }
            case NodeType::Unreachable:
                break;
            case NodeType::Return:
                if (!divergent_flow) {
                    break;
                }
                exited = true;
                for (const Construct& construct : stack) {
                    if (syntax_list[construct.node].type == NodeType::Loop) {
                        changed |= MarkLoop(construct.node);
                    }
                }
                break;
            }
        }
        ASSERT(stack.empty());
        return changed;
    }

    const IR::Program& program;
    const std::unordered_set<const IR::Inst*>& slot_loads;
    std::unordered_set<const IR::Inst*> values;
    std::unordered_set<const IR::Block*> divergent_merges;
    std::vector<bool> divergent_loops;
};

struct Variable {
    IR::Opcode get;
    IR::Opcode set;
    std::optional<IR::Value> id;

    bool operator==(const Variable&) const = default;

    IR::Value Read(IR::Block& block, IR::Block::iterator at) const {
        return IR::Value{
            &*(id ? block.PrependNewInst(at, get, {*id}) : block.PrependNewInst(at, get))};
    }

    void Write(IR::Block& block, IR::Block::iterator at, const IR::Value& value) const {
        id ? block.PrependNewInst(at, set, {*id, value}) : block.PrependNewInst(at, set, {value});
    }
};

std::optional<Variable> WrittenVariable(const IR::Inst& inst) {
    using IR::Opcode;
    switch (inst.GetOpcode()) {
    case Opcode::SetRegister:
        return Variable{Opcode::GetRegister, Opcode::SetRegister, inst.Arg(0)};
    case Opcode::SetPred:
        return Variable{Opcode::GetPred, Opcode::SetPred, inst.Arg(0)};
    case Opcode::SetGotoVariable:
        return Variable{Opcode::GetGotoVariable, Opcode::SetGotoVariable, inst.Arg(0)};
    case Opcode::SetIndirectBranchVariable:
        return Variable{Opcode::GetIndirectBranchVariable, Opcode::SetIndirectBranchVariable};
    case Opcode::SetZFlag:
        return Variable{Opcode::GetZFlag, Opcode::SetZFlag};
    case Opcode::SetSFlag:
        return Variable{Opcode::GetSFlag, Opcode::SetSFlag};
    case Opcode::SetCFlag:
        return Variable{Opcode::GetCFlag, Opcode::SetCFlag};
    case Opcode::SetOFlag:
        return Variable{Opcode::GetOFlag, Opcode::SetOFlag};
    default:
        return std::nullopt;
    }
}

bool IsUnguardedLoad(IR::Opcode opcode) {
    switch (opcode) {
    case IR::Opcode::LoadGlobalU8:
    case IR::Opcode::LoadGlobalS8:
    case IR::Opcode::LoadGlobalU16:
    case IR::Opcode::LoadGlobalS16:
    case IR::Opcode::LoadGlobal32:
    case IR::Opcode::LoadGlobal64:
    case IR::Opcode::LoadGlobal128:
    case IR::Opcode::LoadStorageU8:
    case IR::Opcode::LoadStorageS8:
    case IR::Opcode::LoadStorageU16:
    case IR::Opcode::LoadStorageS16:
    case IR::Opcode::LoadStorage32:
    case IR::Opcode::LoadStorage64:
    case IR::Opcode::LoadStorage128:
    case IR::Opcode::LoadLocal:
        return true;
    default:
        return false;
    }
}

bool RunsForAllInvocations(IR::Opcode opcode) {
    switch (opcode) {
    case IR::Opcode::ConditionRef:
    case IR::Opcode::Reference:
    case IR::Opcode::PhiMove:
    case IR::Opcode::Prologue:
    case IR::Opcode::Epilogue:
    case IR::Opcode::Join:
    case IR::Opcode::Barrier:
    case IR::Opcode::WorkgroupMemoryBarrier:
    case IR::Opcode::DeviceMemoryBarrier:
        return true;
    default:
        return false;
    }
}

bool NeedsGuard(const IR::Inst& inst) {
    return inst.MayHaveSideEffects() && !RunsForAllInvocations(inst.GetOpcode());
}

bool DependsOnActiveInvocations(IR::Opcode opcode) {
    switch (opcode) {
    case IR::Opcode::VoteAll:
    case IR::Opcode::VoteAny:
    case IR::Opcode::VoteEqual:
    case IR::Opcode::SubgroupBallot:
    case IR::Opcode::ShuffleIndex:
    case IR::Opcode::ShuffleUp:
    case IR::Opcode::ShuffleDown:
    case IR::Opcode::ShuffleButterfly:
    case IR::Opcode::QuadBroadcast:
    case IR::Opcode::QuadSwap:
    case IR::Opcode::TensorMulAdd:
    case IR::Opcode::DPdxFine:
    case IR::Opcode::DPdyFine:
    case IR::Opcode::DPdxCoarse:
    case IR::Opcode::DPdyCoarse:
        return true;
    default:
        return false;
    }
}

bool CanGuard(const IR::Inst& inst) {
    return !IsUnguardedLoad(inst.GetOpcode()) && !DependsOnActiveInvocations(inst.GetOpcode()) &&
           (!NeedsGuard(inst) || inst.Type() == IR::Type::Void);
}

enum class Role { None, Forced, Exit, ForcedLoop };

class UniformBarrierRewrite {
public:
    UniformBarrierRewrite(IR::Program& program_, ObjectPool<IR::Block>& block_pool_,
                          ObjectPool<IR::Inst>& inst_pool_, const UniformBarrierPlan& plan)
        : program{program_}, block_pool{block_pool_}, inst_pool{inst_pool_},
          roles(program.syntax_list.size(), Role::None) {
        for (const size_t node : plan.forced_ifs) {
            roles.at(node) = Role::Forced;
        }
        for (const size_t node : plan.exit_ifs) {
            roles.at(node) = Role::Exit;
        }
        for (const size_t node : plan.forced_loops) {
            roles.at(node) = Role::ForcedLoop;
        }
    }

    bool Valid() const {
        const auto& syntax_list{program.syntax_list};
        std::vector<size_t> stack;
        size_t forced_depth{};
        bool exited{};
        for (size_t index = 0; index < syntax_list.size(); ++index) {
            const IR::AbstractSyntaxNode& node{syntax_list[index]};
            const bool after_block{index != 0 && syntax_list[index - 1].type == NodeType::Block};
            switch (node.type) {
            case NodeType::Block:
                if ((forced_depth != 0 || exited) &&
                    !std::ranges::all_of(node.data.block->Instructions(), CanGuard)) {
                    return false;
                }
                break;
            case NodeType::If:
            case NodeType::Loop:
                if (roles[index] != Role::None && !after_block) {
                    return false;
                }
                if (roles[index] == Role::Exit &&
                    syntax_list[MatchingEnd(syntax_list, index) - 1].type != NodeType::Return) {
                    return false;
                }
                forced_depth += roles[index] == Role::Forced || roles[index] == Role::ForcedLoop;
                stack.push_back(index);
                break;
            case NodeType::EndIf:
            case NodeType::Repeat: {
                const Role role{roles[stack.back()]};
                if (role == Role::ForcedLoop && !after_block) {
                    return false;
                }
                forced_depth -= role == Role::Forced || role == Role::ForcedLoop;
                exited |= role == Role::Exit;
                stack.pop_back();
                break;
            }
            case NodeType::Break: {
                const auto loop{std::ranges::find_if(stack.rbegin(), stack.rend(), [&](size_t c) {
                    return syntax_list[c].type == NodeType::Loop;
                })};
                if (loop == stack.rend() ||
                    std::any_of(stack.rbegin(), loop,
                                [&](size_t c) { return roles[c] != Role::None; }) ||
                    (roles[*loop] == Role::ForcedLoop &&
                     (loop != stack.rbegin() || !after_block))) {
                    return false;
                }
                break;
            }
            default:
                break;
            }
        }
        for (size_t index = 0; index < syntax_list.size(); ++index) {
            const NodeType expected{roles[index] == Role::ForcedLoop ? NodeType::Loop
                                                                     : NodeType::If};
            if (roles[index] != Role::None && syntax_list[index].type != expected) {
                return false;
            }
        }
        return true;
    }

    void Apply() {
        const IR::AbstractSyntaxList& syntax_list{program.syntax_list};
        IR::AbstractSyntaxList result;
        std::vector<Frame> frames;
        std::optional<IR::U1> active;
        IR::Block* tail{};
        for (size_t index = 0; index < syntax_list.size(); ++index) {
            IR::AbstractSyntaxNode node{syntax_list[index]};
            switch (node.type) {
            case NodeType::Block:
                result.push_back(node);
                tail = active ? Guard(node.data.block, *active, forced_loops != 0, result)
                              : node.data.block;
                continue;
            case NodeType::If: {
                Frame frame{roles[index], node.data.if_node.cond, active, tail,
                            node.data.if_node.merge};
                if (frame.role != Role::None) {
                    frame.saved = SaveVariables(*tail, index);
                }
                if (frame.role == Role::Forced) {
                    IR::IREmitter ir{*tail};
                    active = active ? ir.LogicalAnd(*active, frame.cond) : frame.cond;
                    node.data.if_node.cond = ir.Imm1(true);
                }
                frames.push_back(std::move(frame));
                break;
            }
            case NodeType::Loop: {
                Frame frame{roles[index], {}, active, tail, node.data.loop.merge};
                if (frame.role == Role::ForcedLoop) {
                    frame.variable = LoopVariable + static_cast<u32>(index);
                    IR::IREmitter ir{*tail};
                    ir.SetGotoVariable(frame.variable, active.value_or(ir.Imm1(true)));
                    IR::Block& body{*node.data.loop.body};
                    active = IR::IREmitter{body, body.begin()}.GetGotoVariable(frame.variable);
                    ++forced_loops;
                }
                frames.push_back(std::move(frame));
                break;
            }
            case NodeType::Break:
                if (frames.back().role == Role::ForcedLoop) {
                    IR::IREmitter ir{*tail};
                    active = ir.LogicalAnd(*active, ir.LogicalNot(node.data.break_node.cond));
                    ir.SetGotoVariable(frames.back().variable, *active);
                    node.data.break_node.cond = ir.Imm1(false);
                }
                break;
            case NodeType::EndIf:
                if (frames.back().role != Role::None) {
                    active = Leave(frames.back());
                }
                frames.pop_back();
                break;
            case NodeType::Repeat:
                if (frames.back().role == Role::ForcedLoop) {
                    node.data.repeat.cond =
                        Vote(frames.back().variable, node.data.repeat.cond, *active, tail, result);
                    active = frames.back().outer;
                    --forced_loops;
                }
                frames.pop_back();
                break;
            case NodeType::Return:
                if (!frames.empty() && frames.back().role == Role::Exit &&
                    syntax_list[index + 1].type == NodeType::EndIf) {
                    tail->AddBranch(frames.back().merge);
                    tail = nullptr;
                    continue;
                }
                break;
            default:
                break;
            }
            result.push_back(node);
            tail = nullptr;
        }
        program.syntax_list = std::move(result);
    }

private:
    struct Saved {
        Variable variable;
        IR::Value value;
    };

    struct Frame {
        Role role{Role::None};
        IR::U1 cond;
        std::optional<IR::U1> outer;
        IR::Block* header{};
        IR::Block* merge{};
        std::vector<Saved> saved;
        u32 variable{};
    };

    static constexpr u32 LoopVariable{0x80000000U};
    static constexpr u32 VoteSlot{16};

    std::vector<Saved> SaveVariables(IR::Block& header, size_t if_index) const {
        std::vector<Saved> saved;
        const size_t end{MatchingEnd(program.syntax_list, if_index)};
        for (size_t index = if_index + 1; index < end; ++index) {
            const IR::AbstractSyntaxNode& node{program.syntax_list[index]};
            if (node.type != NodeType::Block) {
                continue;
            }
            for (const IR::Inst& inst : node.data.block->Instructions()) {
                const std::optional<Variable> variable{WrittenVariable(inst)};
                if (variable && std::ranges::none_of(saved, [&](const Saved& entry) {
                        return entry.variable == *variable;
                    })) {
                    saved.push_back({*variable, variable->Read(header, header.end())});
                }
            }
        }
        return saved;
    }

    std::optional<IR::U1> Leave(const Frame& frame) {
        IR::Block& merge{*frame.merge};
        const auto at{merge.begin()};
        IR::IREmitter ir{merge, at};
        for (const Saved& entry : frame.saved) {
            const IR::Value current{entry.variable.Read(merge, at)};
            const IR::Value value{frame.role == Role::Forced
                                      ? ir.Select(frame.cond, current, entry.value)
                                      : ir.Select(frame.cond, entry.value, current)};
            entry.variable.Write(merge, at, value);
        }
        if (frame.role == Role::Forced) {
            return frame.outer;
        }
        IR::IREmitter header{*frame.header};
        const IR::U1 stays{header.LogicalNot(frame.cond)};
        return frame.outer ? header.LogicalAnd(*frame.outer, stays) : stays;
    }

    u32 InactiveSharedOffset() {
        if (!inactive_shared_offset) {
            inactive_shared_offset = (program.shared_memory_size + 15U) & ~15U;
            program.shared_memory_size = *inactive_shared_offset + InactiveSharedBytes;
        }
        return *inactive_shared_offset;
    }

    IR::U1 Vote(u32 variable, const IR::U1& repeat, const IR::U1& active, IR::Block* block,
                IR::AbstractSyntaxList& result) {
        IR::IREmitter ir{*block};
        const IR::U1 stays{ir.LogicalAnd(active, repeat)};
        ir.SetGotoVariable(variable, stays);
        const IR::U32 slot{ir.Imm32(InactiveSharedOffset() + VoteSlot)};
        ir.Barrier();
        static_cast<void>(ir.SharedAtomicExchange(slot, ir.Imm32(0)));
        ir.Barrier();
        const IR::U1 cond{ir.ConditionRef(stays)};
        static_cast<void>(ir.SharedAtomicIAdd(slot, ir.Imm32(1)));
        IR::IREmitter rest{*Split(block, std::prev(block->end()), cond, result)};
        rest.Barrier();
        const IR::U32 votes{rest.Inst<IR::U32>(IR::Opcode::LoadSharedU32, slot)};
        return rest.ConditionRef(rest.INotEqual(votes, rest.Imm32(0)));
    }

    IR::Block* Guard(IR::Block* block, const IR::U1& active, bool freeze,
                     IR::AbstractSyntaxList& result) {
        auto it{block->begin()};
        while (it != block->end()) {
            IR::Inst& inst{*it};
            if (IsSharedLoad(inst.GetOpcode())) {
                IR::IREmitter ir{*block, it};
                inst.SetArg(0, ir.Select(active, inst.Arg(0), ir.Imm32(InactiveSharedOffset())));
            }
            if (const std::optional<Variable> variable{WrittenVariable(inst)}; freeze && variable) {
                const size_t value{variable->id ? 1U : 0U};
                IR::IREmitter ir{*block, it};
                inst.SetArg(value, ir.Select(active, inst.Arg(value), variable->Read(*block, it)));
            }
            if (!NeedsGuard(inst)) {
                ++it;
                continue;
            }
            const IR::U1 cond{IR::IREmitter{*block, it}.ConditionRef(active)};
            block = Split(block, it, cond, result);
            it = block->begin();
        }
        return block;
    }

    IR::Block* Split(IR::Block* block, IR::Block::iterator it, const IR::U1& cond,
                     IR::AbstractSyntaxList& result) {
        IR::Block* const body{block_pool.Create(inst_pool)};
        IR::Block* const rest{block_pool.Create(inst_pool)};
        rest->Instructions().splice(rest->end(), block->Instructions(), std::next(it),
                                    block->end());
        body->Instructions().splice(body->end(), block->Instructions(), it);
        block->MoveSuccessorsTo(rest);
        block->AddBranch(body);
        block->AddBranch(rest);
        body->AddBranch(rest);

        auto& if_node{result.emplace_back()};
        if_node.type = NodeType::If;
        if_node.data.if_node = {cond, body, rest};
        auto& body_node{result.emplace_back()};
        body_node.type = NodeType::Block;
        body_node.data.block = body;
        auto& end_node{result.emplace_back()};
        end_node.type = NodeType::EndIf;
        end_node.data.end_if.merge = rest;
        auto& rest_node{result.emplace_back()};
        rest_node.type = NodeType::Block;
        rest_node.data.block = rest;
        return rest;
    }

    IR::Program& program;
    ObjectPool<IR::Block>& block_pool;
    ObjectPool<IR::Inst>& inst_pool;
    std::vector<Role> roles;
    std::optional<u32> inactive_shared_offset;
    size_t forced_loops{};
};
}

std::vector<IR::Inst*> DivergentBarriers(const IR::Program& program) {
    return Divergence{program, {}}.barriers;
}

std::optional<UniformBarrierPlan> PlanUniformBarriers(const IR::Program& program) {
    std::unordered_set<const IR::Inst*> slot_loads;
    while (true) {
        std::optional plan{Divergence{program, slot_loads}.Plan()};
        if (!plan) {
            return plan;
        }
        std::unordered_set loads{SlotLoads(program, *plan)};
        if (loads.size() == slot_loads.size()) {
            return plan;
        }
        slot_loads = std::move(loads);
    }
}

bool UniformBarrierPass(IR::Program& program, ObjectPool<IR::Block>& block_pool,
                        ObjectPool<IR::Inst>& inst_pool, const UniformBarrierPlan& plan) {
    UniformBarrierRewrite rewrite{program, block_pool, inst_pool, plan};
    if (!rewrite.Valid()) {
        return false;
    }
    rewrite.Apply();
    return true;
}

void ConditionalBarrierPass(IR::Program& program) {
    s32 conditional_control_flow_count{0};
    s32 conditional_return_count{0};
    for (IR::AbstractSyntaxNode& node : program.syntax_list) {
        switch (node.type) {
        case IR::AbstractSyntaxNode::Type::If:
        case IR::AbstractSyntaxNode::Type::Loop:
            conditional_control_flow_count++;
            break;
        case IR::AbstractSyntaxNode::Type::EndIf:
        case IR::AbstractSyntaxNode::Type::Repeat:
            conditional_control_flow_count--;
            break;
        case IR::AbstractSyntaxNode::Type::Unreachable:
        case IR::AbstractSyntaxNode::Type::Return:
            if (conditional_control_flow_count > 0) {
                conditional_return_count++;
            }
            break;
        case IR::AbstractSyntaxNode::Type::Block:
            for (IR::Inst& inst : node.data.block->Instructions()) {
                if ((conditional_control_flow_count > 0 || conditional_return_count > 0) &&
                    inst.GetOpcode() == IR::Opcode::Barrier) {
                    LOG_WARNING(Shader, "Barrier within conditional control flow");
                    inst.ReplaceOpcode(IR::Opcode::Identity);
                }
            }
            break;
        default:
            break;
        }
    }
    ASSERT(conditional_control_flow_count == 0);
}

} // namespace Shader::Optimization
