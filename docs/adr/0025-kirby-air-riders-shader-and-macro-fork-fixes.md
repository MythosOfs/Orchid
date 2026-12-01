# 0025. Kirby Air Riders shader and macro fixes from the fork scan

Status: accepted, 2026-12-01. Fork-scan item 24, batch A1.

## Context

Kirby Air Riders overflowed the host stack while compiling a shader, called the wrong macro when
one method run wrote several macros, and read stale shared memory in warp-synchronous code. Forks
fixed each of these; the ports below adapt them to Orchid.

## Decision

- Storage buffer pass and identity chains walk iteratively
  (`ir_opt/strongly_connected.h`, `TrackAddend`, `CollectIteratorWords`, `CollectPointerSlots`,
  `Value::InstRecursive`/`Resolve`). Kirby's programs nest phi and iterator graphs deeper than the
  host stack allows for the recursive walks; `[shader_stack]` reproduces the SCC overflow at depth
  32768 (red on the recursive walk, green on the iterative one). The identity accessors lost their
  recursion in the same change, but no isolated test shows the old ones overflowing: the
  65536-link identity test passes with recursion too and only checks that the accessors agree.
  Takoroka/Eglantine `c4f9f21e3e` and FrsrG/Lichii `8f739adeeb`.
- A uniform-handle TEX (`0xf60`) always goes through `PrepareRegisterPressure`; before, only a
  base register at R216 or above sent it there. The fork fixed spans that started below R216 and
  ran into it, which its lowering read or wrote unchecked. Main's lowering of `0xf60` already
  rejected each such span itself: destination pairs (`native uniform bindless texture destination
  pair`), array, LOD, comparison and gradient operand pairs (`... array operands`, `... lod
  operands`, `... comparison operands`, `native uniform gradient texture registers`) all require
  `reg + count <= 216`, and a single register at R216 or above already counted as a base register.
  So main produced no wrong code here: the port moves the rejection into the shadowing step
  (`native register shadowing mode`), which knows the full spans for every `0xf60` form, and the
  outcome (the program is not lowered) stays the same. It also runs the operand analysis for every
  `0xf60` at translation time; `[pressure]` shows the same instruction count for a span below R216,
  not identical output. FrsrG/Lichii `d00b8e5a74`, reduced to `0xf60`. The commit message of
  `535153a271` overstates the old gap (it says such a span was neither shadowed nor rejected).
  The path a TEX takes through `src/shader_recompiler/frontend/ampere/lower_to_maxwell.h`:
  1. Lowerer scan. `uses_uniform_bank` is set when any instruction of the program is a uniform-bank
     op (`touches_uniform_bank`, 60-63, lists `0xf60`, not `0xb60`/`0x361`) or one of the extra
     forms at 75-76. The per-instruction scan reads the registers in bits 16, 24 and 64, and in
     bit 32 for register forms (`0x361` among them) and the listed opcodes (`0xb60`, `0xf60` among
     them) (139-148). A base at R246-R254 without the bank or R216-R254 with it sets
     `requires_shadow` (146). Without the bank that ends in "native program uses lowering
     scratch registers" (154), before `PrepareRegisterPressure` is called; with the bank the
     instruction goes on to stage 2 (155).
  2. `PrepareRegisterPressure`, called only at 155 with `reserved` R216 and `borrow_limit` R180 (the
     bound for borrowed quartets); a failure is "native register shadowing mode" (156). Line 149
     sets `requires_shadow` for every `0xf60`, and `0xf60` always enables the bank (63, 75), so
     every `0xf60` enters the shadow analysis even when all its bases are below R216. `0xb60` and
     `0x361` enter only through a stage-1 base with the bank. Emission then reads the shadowed
     instruction (157).
  3. TEX emission, case `0x361`/`0xb60` (2598-2599), for every TEX that stage 1 and 2 let through.
     The array depth-compare path needs even sources and sources and destination below R248,
     otherwise "native array depth comparison sample mode" (2610-2616). The compact (TEXS) path
     (2720-2738) needs an even multi-component destination pair below R254, an even split RGBA
     second destination below R254 and an even first source below R249 for depth compare, arrays
     and LOD form 3; every other form goes to the general emitter (2731). The general emitter
     checks the source, destination and split-destination spans against
     `uses_uniform_bank ? 216 : 246`, so R246 without the bank and R216 with it (2653-2662).
- Every guest shared store (`STS`) is followed by a subgroup `OpMemoryBarrier` with acquire-release
  workgroup semantics. NVIDIA guest code reads words another lane of its warp stored without a
  barrier; Vulkan orders that only through a barrier, and RADV otherwise returns the word from
  before the store (Orbitals' GPU sort lost one warp in four). atmanli/Lichii `5fcc5329d0`.
- An incrementing method run can write several macros back to back (Kirby: `0xe10`, `0xe11`,
  `0xe12`, ...). A write to the call method (even register) of another macro ends the current
  call, which runs with the parameters collected so far (`StartsAnotherMacro`, on the back thread
  in `ProcessMacro` and on the split front in `FrontCallMethod`/`FrontCallMultiMethod`). Before,
  the second macro's parameters were appended to the first call. SoyMoikas/Eglantine
  `b291757872`.
- On the split front, a command-list entry that holds exactly one draw record is taken as the
  indirect argument of a pending draw macro without reading its GPU-written words
  (`FrontTakesIndirectParameters`). That holds only when the entry stays without incrementing on
  the macro's call or argument method. A write to the call method of the running macro is one
  more parameter of the same call on both the front and the back (`StartsAnotherMacro` excludes
  it, as the SoyMoikas port does), so a non-incrementing run on the call method feeds the record
  to the same draw macro, as before the split-front change. The entry continues the packet that
  started the macro, so a non-incrementing packet stays on that call method and an increase-once
  packet on its argument method: the packet mode alone decides it, and a method comparison would
  never fail. An incrementing run that reaches the next method writes another macro's call, and
  its GPU-written words are read as usual.
  `[macro_calls]` runs the increase-once, non-incrementing and incrementing forms through the real
  `DmaPusher` and split front.

## Deferred

- zortos293/Eglantine `9ffb3639f6` (PR #2538, Kirby light-bake descriptor index; twin
  puddleglum56/Lichii `66544d376`). A direct transplant does not fit: it combines shared-spill
  tracing, a guard against reducing a dynamic OR handle to its static word, and a 512-entry compute
  cap on top of the fork's handle tables. Main already has dynamic descriptor arrays (host cap
  `DESCRIPTOR_MAX_COUNT` = 1024) and a per-draw handle evaluator (`texture_pass.cpp`, `MakeInst`).
  The smaller adaptation: trace a provably unique dominating shared store to recover the dynamic
  index, keep it through the existing descriptor-array path and check the real cap on a captured
  bake shader. Changing only the cap or adding only the OR check can leave the breadth-first
  fallback sampling the wrong descriptor. It needs an IR fixture and a bake result first. The
  message of `afc969f432` (needs handle tables main lacks) is superseded by this.

## Consequences

- Shared stores cost one extra barrier each; the emulator's own staging stores are unchanged.
- Kirby gameplay beyond the loading screen is untested (the safety rule allows Kirby only on
  lavapipe, where it stalls while loading on main too).
