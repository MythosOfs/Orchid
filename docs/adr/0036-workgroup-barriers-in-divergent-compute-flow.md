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
  - Shared loads in predicated spans read `Select(active, offset, slot)`. The slot is the first
    16 of 32 bytes the rewrite appends behind the guest's shared memory (rounded up to 16), which
    no guest store reaches. An inactive invocation would otherwise load a guest address in the same barrier phase
    another invocation writes it, a data race Vulkan forbids ("Applications must ensure that no
    data races occur"), even though the value is discarded. Guarding the loads instead would
    split a block per load. When the guest size plus the slot exceeds the host's
    `maxComputeSharedMemorySize`, the shader keeps its divergent barrier. The Mario Kart World
    programs use 48 KiB, so on drivers with a 48 KiB limit they stay as before.
  - Loads from the slot count as divergent sources in the analysis: the value an inactive
    invocation reads there differs from what the guest load would have returned, so anything
    computed from it must not steer a later barrier. Review R1 finding 2: without this a forced
    If could make a later branch divergent.
- **Forced loops** (review R1, finding 1): a loop whose barriers sit in divergent control flow
  only because invocations leave it at different iterations (`f233804d6422e54b`: counter starts at
  `LocalInvocationId.z`, bound from a constant buffer) runs until the last invocation leaves.
  - The loop keeps an `active` predicate in a goto variable (`0x80000000 + node index`); a `Break`
    clears it for the leaving invocations and no longer leaves the loop.
  - Work in the body is predicated on `active`, and writes to registers, predicates and flags are
    frozen with `Select(active, new, old)`, so a finished invocation keeps the values it left with.
  - The `Repeat` condition becomes a workgroup vote: barrier, every invocation atomically exchanges
    the vote word with 0, barrier, every invocation that stays adds 1 atomically, barrier, repeat
    when the word is not 0. Three barriers per iteration, all in uniform flow. The vote word is the second
    16 bytes of the slot. Workgroup shared memory starts undefined in SPIR-V, so the vote never
    reads the word before its own reset. The reset is atomic in every invocation rather than a
    store by one elected invocation: no writer to pick and no race between plain stores.
- **Bail-outs**: the rewrite gives up when the region holds storage, global or local loads (their addresses
  cannot be clamped without the buffer size), side effects with results (atomics), subgroup
  operations whose result depends on which invocations run (votes, ballot, shuffles, quad
  operations, derivatives, cooperative matrix multiply; swizzle-add reads only its own lane id
  and is predicated like other arithmetic), a divergent loop the forced-loop rewrite cannot
  handle, a return nested in two divergent constructs or inside a loop, or `Unreachable`. Any
  `Return` or `Unreachable` inside a forced If also bails: the forced condition would send every
  invocation into it, so all of them would return. This holds even for a return no invocation
  can reach (`if (false) return;`); constant folding usually removes those first.
- **Conservative loop rule**: a `Break` under a divergent If marks its loop divergent even when
  every invocation that enters runs the same number of iterations
  (`if (lid < 4) { loop { barrier; if (++i == 2) break; } }`). Such a barrier keeps its divergent
  If; forcing the If would be correct here but needs a trip-count proof the analysis lacks.
- **Where it runs**: `TranslateProgram` builds a shadow program from the same CFG, runs SSA and
  constant propagation on it, and plans on the shadow because divergence needs SSA data flow. The
  plan names syntax-list positions, which match between shadow and the pre-SSA program; the pass
  skips when the two lists differ in length. Only compute programs with a barrier pay for the
  shadow.
- **What happens on a bail-out depends on the host** (coordinator decision, 2026-12-04; the
  maintainer wants the hang prevented before it happens, and the hang reports come from
  AMD/RADV):
  - Drivers that run divergent barriers natively (NVIDIA Volta and newer,
    `HostTranslateInfo::native_divergent_barriers`) keep the shader as it is and log "keeps
    barriers in divergent control flow" (`Info::keeps_divergent_barriers`). The Vulkan pipeline
    cache decides this with `KeepsDivergentBarriersNatively(is_nvidia, architecture)`, a free
    function so a CPU test pins the Volta threshold without a device.
  - All other hosts, in particular RADV/AMD and Intel, replace every divergent barrier with
    `Identity` and log a warning per shader hash with the count
    (`Info::removed_divergent_barriers`). A possible race or rendering error is preferred to a
    GPU hang.
  - Rejected: dropping the shader or its dispatch; missing effects can break games.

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
- The fixture interpreter records which invocations read and write each shared word between two
  barriers and reports a race when a written word has more than one user. Second review: with
  the earlier offset clamp, forced invocations 4-7 of "keeps shared loads of forced invocations
  out of other writes" read words 4-7 while invocations 0-3 wrote them; the fixture reported four
  races and passes with the slot. Replay after that change: same counts, the three rewritten
  programs grow their shared array by 16 bytes, all 26 modules pass spirv-val.
- Review R1 (2026-12-04): `f233804d6422e54b` kept two divergent barriers in its loop, and a slot
  load could feed a later branch. Red before the change: the replay reported one program with
  divergent barriers, and fixtures for the forced loop and the slot source failed. After it: both
  caches 0 programs with divergent barriers, 4 programs rewritten, `spirv-val` accepts all 34
  modules (normal and forced-bail variants). The forced-bail variant of the replay
  (`max_compute_shared_memory_size = 0`) reports "stripped on bail 4" for the RADV profile and
  "kept on native bail 4" for the NVIDIA profile, with no divergent barrier in the stripped output.
- Review R2 (2026-12-04): the R1 vote read the word before any store. The fixture interpreter
  now returns a fresh poison value for every read of a word nothing wrote; with it the forced-loop
  fixture at bound 4 (no invocation stays after the first iteration) failed against R1 and passes
  with the reset. Replay of both caches: same counts as R1, all 34 modules pass `spirv-val`; in
  `f233804d6422e54b` the vote word is reached by `OpAtomicExchange`, then `OpAtomicIAdd`, then
  `OpLoad`, each behind a workgroup barrier.
- Not yet checked on a GPU. A later run needs the maintainer's OK: Mario Kart World on RADV, the
  scenes from the hang reports, watching for the warning and for `VK_ERROR_DEVICE_LOST`.
