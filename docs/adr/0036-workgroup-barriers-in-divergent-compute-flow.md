# 0036. Workgroup barriers in divergent compute control flow

Status: accepted, 2026-12-04. Item 170 (Mario Kart World hang), point 1.

## Context

Vulkan requires every invocation of a workgroup to reach an `OpControlBarrier` in uniform control
flow. Guest compute shaders may place `BAR.SYNC` behind a condition on the invocation id or after
an early `EXIT` of some invocations; Maxwell tolerates that, a host GPU may wait for the missing
invocations forever. An offline replay of two Mario Kart World pipeline caches
(`incident-153507`, `run-034036`; 97 and 109 compute programs) found 13 programs with barriers,
4 of them with a barrier in divergent control flow: `5f7463314fdbfc35`, `674f08299f626801`,
`6cdaee9ce2bfb5ed` (64×1×1) and `f233804d6422e54b` (4×4×4).

The Intel path (`support_conditional_barrier == false`) keeps `ConditionalBarrierPass`, which turns
such barriers into no-ops. That changes results whenever the barrier orders a shared-memory
exchange, so the other hosts do not use it.

## Decision

- **Analysis** (`Divergence`, `DivergentBarriers`): ported from Lichii's PR #1677, which builds on
  #1377; the ported comments were dropped. It marks values that depend on the invocation, Ifs with
  such conditions, loops that such invocations may leave at different iterations, and merges after
  divergent Ifs. Orchid change: a `Break` makes its loop divergent only when an enclosing construct
  or its own condition is divergent. Lichii's version also counted an earlier divergent `Return`;
  after the rewrite below those invocations keep running with the same uniform values, so their
  loops stay uniform.
- **Rewrite: uniform reach with predicated work** (`PlanUniformBarriers`, `UniformBarrierPass`).
  - A divergent If that encloses a divergent barrier gets the condition `true`. Its condition is
    folded into an `active` predicate (`outer && cond`) computed in the header block.
  - A top-level `If (cond) { ...; Return }` that precedes a divergent barrier loses its `Return`;
    the body falls through to the merge, and from there `active` is `outer && !cond`.
  - Every instruction with side effects that is not itself a barrier, join or reference, inside a
    forced If or after a dropped return, moves into its own block behind `If (active)`.
  - Registers, predicates, flags and goto/indirect-branch variables written inside such an If are
    read at the end of the header and restored at the merge: `Select(cond, current, saved)` for a
    forced If, `Select(cond, saved, current)` for a dropped return. Inactive invocations then hold
    the same uniform values as before, so later uniform loop bounds and conditions stay uniform.
    A wrong restore order lets returned invocations run a later barrier loop a different number of
    times; the fixture "restores uniform registers written before a partial return" checks this.
  - Shared loads in predicated spans clamp their offset to `max(shared_size, bytes) - bytes`:
    inactive invocations compute addresses from values the guest never produced.
  - Accepted limit: an inactive invocation still performs its shared load, which can hit a word
    another invocation writes in the same barrier phase. The guest has no such read, so in the
    Vulkan memory model this is a race whose loaded value is undefined. The value only reaches
    guarded side effects and variables the merge restores, so it is discarded. Guarding every
    shared load as well would split a block per load; not done.
- **Bail-outs**: the shader stays as it was and the log says "Compute shader keeps a barrier in
  divergent control flow" when the region holds storage, global or local loads (their addresses
  cannot be clamped without the buffer size), side effects with results (atomics), subgroup
  operations whose result depends on which invocations run (votes, ballot, shuffles, quad
  operations, swizzle-add, derivatives, cooperative matrix multiply), a barrier in a divergent
  loop, a return nested in two divergent constructs or inside a loop, or `Unreachable`. Any
  `Return` or `Unreachable` inside a forced If also bails: the forced condition would send every
  invocation into it, so all of them would return.
- **Conservative loop rule**: a `Break` under a divergent If marks its loop divergent even when
  every invocation that enters runs the same number of iterations
  (`if (lid < 4) { loop { barrier; if (++i == 2) break; } }`). Such a barrier keeps its divergent
  If; forcing the If would be correct here but needs a trip-count proof the analysis lacks.
- **Where it runs**: `TranslateProgram` builds a shadow program from the same CFG, runs SSA and
  constant propagation on it, and plans on the shadow because divergence needs SSA data flow. The
  plan names syntax-list positions, which match between shadow and the pre-SSA program; the pass
  skips when the two lists differ in length. Only compute programs with a barrier pay for the
  shadow.
- **No demotion**: dropping the barrier would change the exchange it orders. Shaders the rewrite
  cannot handle keep their barrier and the warning.

## Evidence

- Replay after the change: both caches translate without failures, divergent barriers drop from 4
  programs to 1, and `spirv-val --target-env vulkan1.3 --uniform-buffer-standard-layout
  --scalar-block-layout` accepts all 13 barrier programs. Replay test: `[.barrier_replay]` in
  `src/tests/video_core/conditional_barrier.cpp`, run with `ORCHID_BARRIER_REPLAY_CACHE` and
  `ORCHID_BARRIER_REPLAY_OUT`.
- Fixtures (`[barrier]`) run a hand-built program for an 8-invocation workgroup through a small
  interpreter that stops every invocation at each barrier and requires all of them to stop at the
  same one. They cover the Mario Kart World shape (partial return, then a divergent If around a
  barrier and a shared-memory exchange), uniform loop bounds after a partial return, nested
  divergent Ifs, an unchanged uniform branch and five bail-outs. With the rewrite disabled and
  Lichii's `Break` rule restored, the three rewrite fixtures fail.
- The fixture interpreter follows syntax-list positions, not CFG edges. One fixture therefore
  carries CFG edges, runs `SsaRewritePass` after the rewrite and interprets phis by the block it
  came from; it also requires every block before an `EndIf` to branch to that merge (the SPIR-V
  backend emits phis from these edges). Dropping `MoveSuccessorsTo` in the block split, or the
  exit edge of a dropped return, turns it red. The replay test requires zero translation
  failures.
- Review findings (Codex, 2026-12-04): a return after the barrier in the forced If and a ballot
  under the barrier were rewritten wrongly; both fixtures failed before the bail-outs above.
- `f233804d6422e54b` stays divergent: its loop counter starts at `LocalInvocationId.z`, steps by 4
  and ends at a constant-buffer bound, with two barriers inside. Trip counts agree only when the
  bound minus `z` rounds the same for `z = 0..3`. Making it uniform needs a workgroup-wide vote per
  iteration (a shared-memory reduction); open.
- Not yet checked on a GPU. A later run needs the maintainer's OK: Mario Kart World on RADV, the
  scenes from the hang reports, watching for the warning and for `VK_ERROR_DEVICE_LOST`.
