# 0027. GPU and emulator hang fixes from the fork scan

Status: accepted, 2026-12-01. Fork-scan item 24, batch A3.

## Context

Forks fixed several ways the emulator or the GPU ring can hang for good: unbounded shader retry
loops, helpers with many returns that hang NVIDIA's driver, a RADV mesh-shader packet bug, binds
lost to a submit, a GPFIFO stream that consumed a called command buffer as register data, and
three host-side waits without limit. The ports below adapt them to Orchid. Each one's test goes
red (or hangs under `timeout`) on main through the same route.

## Decision

- **CAS ceiling** (elkarbeenus/LakuenPlay `670a844fa0`). The storage and shared compare-exchange
  loops leave after 1024 attempts (`CAS_LOOP_MAX_TRIES`, a function-local counter). Trade-off: a
  loop whose compare still fails after 1024 attempts drops that one update instead of hanging the
  ring. A legal loop under contention needs far fewer attempts; `[atomic_retry]` shows 1023
  failures followed by a match still write once.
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
  - Not ported: the fork's FSR 4 state reset and cooperative-matrix flag. Main has neither.
  - Not ported: the boot log line, which is cosmetic.
  - Deferred: the compute half (bind descriptors right before the dispatch). On main, compute
    `Configure` records its descriptor bind at once (`vk_compute_pipeline.cpp:352-400`). The only
    submit found between it and an indirect dispatch is `FindBuffer` →
    `SynchronizeBufferWrites` → `runtime.Wait` (`buffer_cache.h:2630-2653`). That path runs only
    with `gpu_fence_behavior=Accurate`; the default is `Default` (`settings.h:553-556`).
    `JoinOverlap`'s `Finish` exists only under `YUZU_LEGACY`. A port needs a compute dispatch
    test with a forced submit on the Accurate path.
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

- A shader CAS loop can drop an update instead of hanging. A driver whose compare never matches
  now produces wrong values in that one word rather than a ring timeout.
- A guest that stalls a syncpoint gets `Timeout` after 500 ms and retries through its event,
  instead of freezing the emulator.
- Audio drops while the host audio device delivers no callbacks, and resumes with the first
  callback.
- The compute descriptor half of `6d3a9600d4` stays open until a submit between compute
  `Configure` and the dispatch is shown on the default fence path.
