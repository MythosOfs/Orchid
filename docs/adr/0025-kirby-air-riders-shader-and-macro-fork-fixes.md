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
  host stack allows for the recursive walks; `[shader_stack]` reproduces the overflow at depth
  32768. Takoroka/Eglantine `c4f9f21e3e` and FrsrG/Lichii `8f739adeeb`.
- A uniform-handle TEX (`0xf60`) always goes through `PrepareRegisterPressure`, which knows the
  full operand spans; before, only a base register at R216 or above sent it
  there, so a span that started below R216 and ran into it was missed. Such a span cannot be
  shadowed and is rejected (`native register shadowing mode`). The step skips RZ and leaves spans
  below R216 unchanged, so running it for every `0xf60` costs nothing where no span reaches R216.
  FrsrG/Lichii `d00b8e5a74`, reduced to `0xf60`: main already rejects such spans for
  `0xb60`/`0x361`.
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

## Consequences

- Shared stores cost one extra barrier each; the emulator's own staging stores are unchanged.
- Kirby gameplay beyond the loading screen is untested (the safety rule allows Kirby only on
  lavapipe, where it stalls while loading on main too).
