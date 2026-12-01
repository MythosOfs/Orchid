# 0027. GPU and emulator hang fixes from the fork scan

Status: accepted, 2026-12-01. Fork-scan item 24, batch A3.

## Context

Forks fixed several ways the emulator or the GPU ring can hang for good: unbounded shader retry
loops, helpers with many returns that hang NVIDIA's driver, a RADV mesh-shader packet bug, binds
lost to a submit, a GPFIFO stream that consumed a called command buffer as register data, and
three host-side waits without limit. The ports below adapt them to Orchid. Each one's test goes
red (or hangs under `timeout`) on main through the same route.

## Decision

- **CAS stall bound** (adapted from elkarbeenus/LakuenPlay `670a844fa0`). The source leaves every
  compare-exchange loop after 1024 attempts. That drops a legal update: an increment that loses
  to a peer before each of 1024 attempts would have matched on attempt 1025 (review R1). Orchid
  bounds only loops that make no progress, which is the source's actual failure: an exchange that
  keeps returning a word it was not given, as for an out-of-bounds word under robust buffer
  access.
  - Loops that reload the word before each attempt (the shared narrow store, the `F16x2` storage
    atomics) count attempts in a function-local counter that resets whenever the exchange returns
    a different word than on the previous attempt. They leave after 1024 attempts that all saw the
    same word (`CAS_LOOP_MAX_TRIES`). A peer's write changes the word, so contention never counts.
  - Loops that expect the word the previous exchange returned (the `U32` and packed atomics, the
    storage narrow store) carry no counter. A failed attempt there always returns a word other
    than the one it expected, so the reset policy above would reset on every failure. A stable
    wrong word becomes the next expectation and ends the loop on the next attempt. Their per-attempt
    code is identical to main's.
  - Not bounded: an exchange that returns a different wrong word on every attempt. Inside the
    shader it looks the same as a peer's progress.
  - `[atomic_retry]` runs the emitted functions: 2048 peer increments then a match write once in
    all four loops, and a stuck word stops after 1024 attempts (reload) or 2 (returned word)
    without a write.
- **One return per global memory helper** (thatrandomalt/Lichii `16e476ac21`). The helpers pick
  the buffer with an `OpSelect` chain, branch per candidate, merge every branch and return the
  value through `OpPhi`s. Each branch's route compare is emitted before its `OpSelectionMerge`:
  the merge must directly precede `OpBranchConditional`, and RADV crashed in pipeline creation on
  a first version that broke this. Not ported: the fork's earlier `OpSwitch` step. Main never had it, and
  the fork went back to per-buffer branches after `OpSwitch` made NVIDIA mis-cull Ocarina's
  foliage.
- **RADV mesh user SGPRs** (myshadowww/Lichii `8303e71d5f`). With
  `Profile::has_broken_mesh_user_sgprs` (RADV, driver below 26.2.5) the mesh epilogue reads
  `NumWorkgroups.x`, so RADV gives the shader the grid-size SGPR and the next mesh draw's
  `SET_SH_REG` packet matches. The fork's startup log line is not ported. The test host runs
  Mesa 27.0, so only the emitted SPIR-V is tested (`[mesh_user_sgprs]`). The driver gate has not
  run on an affected driver.
- **Geometry rebind after a submit** (BuildCraft-Team/lichii-dusk `6d3a9600d4`, the same fix as
  zortos293/Eglantine `fced4c09e3`). `ConfigureImpl` remembers the scheduler tick of the
  vertex/index bind. `RebindHostGeometryBuffersIfSubmitted` binds again when a wait in between
  submitted the command buffer.
  - The final check runs after the descriptor-buffer allocation, not before it as in the forks:
    `DescriptorBufferRing::Allocate` waits for a reused frame and calls `Finish` when the last
    chunk is full (review R1). `AllocateDrawDescriptorsThenRebindGeometry`
    (`vk_descriptor_buffer.h`) does both in that order and is the only place `ConfigureDraw`
    allocates or rechecks; `[geometry_rebind]` runs it on the real `BufferCache` with a ring that
    submits, and a source check keeps `vk_graphics_pipeline.cpp` from allocating or rechecking
    elsewhere.
  - Not ported: the fork's FSR 4 state reset and cooperative-matrix flag. Main has neither.
  - Not ported: the boot log line, which is cosmetic.
  - Open, a known gap on a supported setting: the compute half (bind descriptors right before the
    dispatch). Compute `Configure` records its descriptor bind at once
    (`vk_compute_pipeline.cpp:363-401`). An indirect dispatch then obtains its arguments through
    `ObtainIndirectBuffer` → `FindBuffer` → `SynchronizeBufferWrites`, which with
    `gpu_fence_behavior=Accurate` can wait for a write of the current tick
    (`buffer_cache.h:2630-2653`) and so flush the command buffer (`vk_scheduler.h:169-178`). The
    dispatch then runs without its descriptors. The default fence setting does not take this
    path (`settings.h:553-556`); `JoinOverlap`'s `Finish` exists only under `YUZU_LEGACY`.
    The fork's tracker expression alone does not fix it, because Orchid has no deferred bind
    API. A fix records the bind after the arguments are obtained and decides the descriptor-buffer
    binding from the scheduler state then, including the ring's lifetime bookkeeping. Its
    regression test forces a current-tick wait on the Accurate indirect path and checks that the
    bind lands in the dispatch's command buffer.
- **Split register writes around a call** (Djihads80/Eglantine `292bbb9fd8`, `9cd4f3df21`;
  zortos293/Eglantine `afb1c3af45`). A following entry runs as a call, and the split write is
  parked, when all of these hold:
  - the write targets a register below the macro range;
  - the entry neither starts at the write's end nor holds exactly its remaining words;
  - a later entry of the same GP list starts at the write's end.

  Macro parameters keep continuing in an entry elsewhere, which title 4 relies on.
- **Bounded stalled syncpoint wait** (joebenberry-afk/Eglantine `25ad7ab110`). After three cleared
  waits, `IocCtrlEventWait` waits on the host syncpoint for at most 500 ms
  (`SyncpointManager::WaitHostFor`). After that it registers the host action and returns
  `Timeout`, as for any wait. 500 ms is far above a frame, so a syncpoint that arrives within it still
  returns `Success`.
- **Audio back-pressure** (same commit). `WaitFreeSpace` stops waiting after 2 s without a device
  callback and drops appended audio until the next callback. While callbacks keep coming, it
  waits as before.
  - Callbacks are counted only in `ProcessAudioOutAndRender`. `WaitFreeSpace` runs only for the
    output stream (`audio_renderer.cpp:198`), and input streams never queue.
  - Not ported, already on main: the cubeb Start/Stop guard (`cubeb_sink.cpp:87-147`), the GPU
    shutdown fence return (`gpu.cpp:168-171`, `223-238`) and the bounded present retries
    (`MAX_PRESENT_ATTEMPTS`).
  - Not ported: the Windows crash-log flush. It is diagnostics only and cannot be checked here.
- **Shared font fallback** (zortos293/Eglantine `830e1e8fcc`). `OpenSharedFontFile` falls back
  to the synthesized archive when the installed one does not extract or lacks the file.
  - The test drives that selection with the RomFS each NAND entry yields.
  - It does not use a NAND fixture with an installed NCA, because main has none.

## Consequences

- A shader CAS loop whose exchange keeps returning the same wrong word drops that update after
  1024 attempts instead of hanging the ring. Legal contention keeps retrying as on main.
- A guest that stalls a syncpoint gets `Timeout` after 500 ms and retries through its event,
  instead of freezing the emulator.
- Audio drops while the host audio device delivers no callbacks, and resumes with the first
  callback.
- The compute descriptor half of `6d3a9600d4` stays open for `gpu_fence_behavior=Accurate` with
  indirect dispatches (see Decision).
