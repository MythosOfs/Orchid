# 0027. GPU and emulator hang fixes from the fork scan

Status: accepted, 2026-12-01. Fork-scan item 24, batch A3.

## Context

Forks fixed several ways the emulator or the GPU ring can hang for good: unbounded shader retry
loops, helpers with many returns that hang NVIDIA's driver, a RADV mesh-shader packet bug, binds
lost to a submit, a GPFIFO stream that consumed a called command buffer as register data, and
three host-side waits without limit. The ports below adapt them to Orchid. Each one's test goes
red (or hangs under `timeout`) on main through the same route.

## Decision

- **CAS loops expect the returned word** (Orchid's own replacement for the rejected ceiling of
  elkarbeenus/LakuenPlay `670a844fa0`; the investigation is credited to that commit). The
  source leaves every compare-exchange loop after 1024 attempts to end a livelock: a loop that
  reloads the word before each attempt spins forever when the exchange keeps returning a word the
  load did not see, as for an out-of-bounds word under robust buffer access. Any attempt bound
  drops legal updates. An increment that loses to a peer before each of 1024 attempts would have
  matched on attempt 1025 (review R1). Counting only attempts whose exchange returned the same word
  as the previous one fails too: peers that turn the word from `0x1200` into `0x5600` before each
  exchange and back after it make every return identical while they progress (review R2). Neither
  the returned word nor the pair of loaded and returned word tells a stuck exchange from that
  schedule.
  - Orchid ports no bound. Every loop instead expects the word the previous exchange returned, as
    main already did for the `U32`, packed `F32x2` and storage narrow-store loops. Review R2 moved
    the two remaining reload loops: the shared narrow store and the `F16x2` storage atomics. The
    `F16x2` loop bitcasts the returned `u32` to `f16vec2`. Main's version loaded an `f16vec2`
    through a `u32` pointer, which `spirv-val` rejects.
  - Under normal CAS semantics an exchange that returns its expected word has written, so a loop
    that leaves on that test has written its update. That equality proves nothing about a broken
    exchange: one that reports the expected word without storing still loses the write. A stuck
    exchange that keeps returning one wrong word makes that word the next expectation and leaves
    on attempt 2 without a write.
  - The original livelock (Ocarina of Time on RADV in the source fork) was not reproduced here, so
    whether these loops end it is not verified.
  - Still unbounded, as on main: an exchange that returns a different wrong word on every attempt.
    Inside the shader it looks the same as a peer's progress.
  - `[atomic_retry]` runs the emitted functions of five loops (storage and shared increment,
    storage and shared byte store, `F16x2` max) under three schedules. With 2048 peer increments
    the loop writes once, on attempt 2049. A stuck word stops after 2 attempts without a write.
    With the R2 schedule (`0x1200`/`0x5600`, 1024 peer rounds) the loop writes on attempt 2 over
    `0x5600`. It also checks that every function variable comes first in its function.
  - Cost: static only. The loops emit the same instructions per attempt as main's returned-word
    loops. No game's CAS throughput was measured.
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
    elsewhere and from passing a fresh `CurrentTick()` in place of the tick taken before the
    geometry bind (review R2).
  - Diagnostics, off by default: `EDEN_NX2_DESCRIPTOR_FRAME_BYTES` sets the ring's frame size.
    `EDEN_NX2_NO_PUSH_DESCRIPTORS` acts only on lavapipe (`VK_DRIVER_ID_MESA_LLVMPIPE`,
    `DropsPushDescriptorsForRingDiagnostic`); on any other driver its presence changes nothing
    (`[descriptor_ring_diagnostic]`). On lavapipe it drops `VK_KHR_push_descriptor` and sets the
    buffer-device-address flag, so graphics pipelines can take the ring. Pipelines without
    descriptors, pipelines that fail the descriptor-buffer capability checks
    (`pipeline_helper.h`) and draws whose descriptors exceed a chunk (`vk_graphics_pipeline.cpp`)
    still skip it. Together the envs force rollover on lavapipe. With debug logging the draw path
    logs the ring per pipeline and each rebind.
  - Without that env the ring is not built on physical devices with Vulkan 1.2 or later:
    `extensions.buffer_device_address` is set only through `FEATURE_EXTENSION` below 1.2
    (`GetSuitability`), the promoted feature query does not set it, and `DescriptorBufferRing`
    returns before creating chunks. Vulkan 1.1 devices were not checked. The R2 lavapipe pair with
    push descriptors off logged no ring pipeline on either build. On 1.2+ devices the rebind order
    therefore guards a path that only the diagnostic env reaches.
  - With both envs and an 8 KiB frame, Mario Tennis Fever on lavapipe with validation (R2,
    `item24-a3/sol/result-r2-p2b.md`): 107 ring pipelines and about 3150 exhausted frames per run on
    both builds. Base 68d4359113 reports `vkCmdDrawIndexed-None-04007` and `-07312` (missing vertex
    and index binds); this branch reports neither and logs 3119 rebinds. Both builds also report
    `vkCmdSetDescriptorBufferOffsetsEXT-pBufferIndices-08065`: after the ring's own `Finish` the new
    command buffer sets offsets without binding the descriptor buffers. That is open in the ring
    path and must be fixed before the ring is turned on for real.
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

- A shader CAS loop whose exchange keeps returning the same wrong word leaves on its second
  attempt without writing. An exchange that returns a new wrong word on every attempt still
  spins, as on main. Legal contention keeps retrying until its update is written.
- A guest that stalls a syncpoint gets `Timeout` after 500 ms and retries through its event,
  instead of freezing the emulator.
- Audio drops while the host audio device delivers no callbacks, and resumes with the first
  callback.
- The compute descriptor half of `6d3a9600d4` stays open for `gpu_fence_behavior=Accurate` with
  indirect dispatches (see Decision).
- The MKW async-off hang fix (Djihads80/Eglantine `1b4e0ca8ba`) is skipped. After the VRAM fix of
  item 170, main with async GPU off reached the Mario Bros. Circuit race and drove about 60 s
  without a deadlock (harness run 20261205-232639-7e46db30, `be37eb8035`).
  `Nx2GpuCommandScope` already routes the nvhost_as_gpu map/unmap calls through
  RunInOrder/MapInOrder, so the blocking call the fork removes does not deadlock on main.
