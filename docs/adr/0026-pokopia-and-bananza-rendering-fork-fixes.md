# 0026. Pokopia and Donkey Kong Bananza rendering fixes from the fork scan

Status: accepted, 2026-12-01. Fork-scan item 24, batch A2.

## Context

Pokopia (#78, #125) and Donkey Kong Bananza (#124) render through the texture cache's sparse,
clear and render-target paths, the buffer cache's download path and the shader pipeline's
storage-buffer and geometry-passthrough handling. Forks fixed several cases there; the ports below
adapt them to Orchid. Rows that main already covers, or that would do harm, are in
`.github/fork-scan-skip` with the covering code.

## Decision

- JoinImages drops a GPU-modified overlap without `UNIMPLEMENTED()` when it is an unwritten sparse
  image (`texture_cache.h`, the `join_ignore_textures` loop). Such an image never had device memory:
  a CPU write (`MarkImageWritten`) or a replacement marks it `Remapped`, `PrepareImage` allows a
  write into it once it is `Remapped`, and the next overlapping lookup replaces it. There is no
  GPU content to keep. With debug asserts on, the old assert stopped the emulator there
  (`[sparse]` test, debug asserts on: outside Windows it counts the assert's trap in a SIGTRAP handler
  (red with one trap without the exemption, green with none); the handler is behind `#ifndef _WIN32`
  like the repo's other POSIX-only test code, so on MSVC the route runs and a regression ends in
  `DebugBreak`. A remapped image the GPU never wrote is still dropped without a trap). The check is
  two nested `if`s rather than one `&&`, so the mutation gate has no `&&`->`&` equivalent to report. dscx/Eglantine `7b0d9d20a3`
  (diamond3500). Not ported from the same commit: the service half (main's
  `ReportUnimplementedFunction` already returns before `UNIMPLEMENTED_MSG` when auto-stub answers,
  `service.cpp:192-200`) and the nx2:camera 23-word request dump with guest pc/lr, which is
  diagnostics only.
- A clear invalidates a bound target (skips its upload from guest memory) only when it writes that
  target: `IsFullClear(view, slot)` adds `ClearWritesTarget` to the area check (`texture_cache.h`).
  Every bound colour and depth view must also be at least as large as the cleared one
  (`texture_cache.h:4824-4836`, early returns): Vulkan's framebuffer render area is the smallest attachment
  (`vk_texture_cache.cpp:4476-4504`) and the clear is clamped to it (`vk_rasterizer.cpp:1081-1083`),
  so a 128x128 target 0 next to a 64x64 target 1 keeps its guest bytes outside 64x64. The fork's
  own `IsFullClear` names this hole; JoinImages already checked it. `[clear]` sections "a smaller",
  "a narrower", "a shorter colour target" and "a smaller depth target" go red without the check; "a
  larger colour target does not limit it" pins the other direction.
  The clear must start at layer 0 and write at least one layer (`UpdateRenderTargets(true,
  layer_count)` from both rasterizers), name the colour slot with R, G, B and A, or be a Z clear for
  a depth target, an S clear with the low 8 bits of the stencil mask set for a stencil target, or
  both for a combined one. 3D targets are never invalidated: a clear writes only the bound slices.
  Before, a clear of colour target 0 dropped target 1's and the depth target's guest data. The
  JoinImages check for a new target overwritten by a clear uses the same rule by address
  (`ClearAnySlot`), so its stencil mask check now ignores the bits above 8 like the hardware.
  danieljesus/Lichii `f29e0ce7d7`. Not ported: the fork's `NoteClearedWhole`/`ClearWritesWhole`,
  which main does not have, and its separate `clear_targets.h` (the rule is one member of the
  texture cache here).
- A native global store or atomic through a pointer array read at a dynamic offset marks every
  bound descriptor of that array written, also slots past the 16 the candidate search enumerates
  (`global_memory_to_storage_buffer_pass.cpp`, `written_arrays` and the loop after collection,
  line 1437). Such an access stays global and the SPIR-V backend routes it at run time to the
  descriptor whose base is closest below the address, among all bound descriptors
  (`spirv_emit_context.cpp:1133`). A later slot bound by another, read-only access was a write
  target without `is_written`, so the buffer cache never saw the GPU write. The rule runs after
  all accesses are collected, so the order of the two accesses does not matter; descriptors outside
  the array stay read-only (`[pointer_array]` test: store, atomic and load, both orders).
  myshadowww/Lichii `fe508021dc` (RomainROCH). Not ported: the fork's holder-pointer path,
  `indirect` addresses, `unbounded_writes` and write extents, none of which main has.
- Every buffer download the CPU reads records a `TRANSFER_WRITE -> HOST_READ` memory barrier
  after its copies (`BufferCacheRuntime::HostReadBarrier`, `vk_buffer_cache.cpp:654`): the fence
  downloads in `CommitAsyncFlushesHigh`, the guest list page copies in `Nx2CopyListPages`, and
  `DownloadBuffersMemory`/`DownloadBufferMemory` before their `Finish`. A fence wait makes device
  writes available, not visible to the host; Vulkan needs a dependency on the host stage, and
  `PostCopyBarrier` reaches only graphics, compute and transfer (`vk_buffer_cache.cpp:640`). The
  destination is the host stage, so no later GPU work waits on it. OpenGL needs nothing
  (`gl_buffer_cache.h`, empty). The `[host_read]` test models a driver that keeps transfer writes
  host-invisible until such a barrier (`FixtureRuntime::host_reads_need_barrier`) and goes red for
  a CPU read's flush, a fence download and the eviction download (`TickFrame` past 60 frames with
  a reported 2 GiB device use runs the aggressive collector) without the calls. The list page
  copies have no unit route; they call the same barrier after the same kind of copy.
  Takoroka/Eglantine `ff6a6ac471`, idea from zortos293's Lichii fork (`aa3173300`).
- A CPU store to GPU-cached memory marks its pages before it stores (`HandleRasterizerWrite` in
  `Write`, `WriteBlockImpl`, `ZeroBlock`, `WriteExclusive`, `WriteExclusive128`). A cache that
  untracks the pages in that mark (`RasterizerVulkan::OnCPUWrite` -> `texture_cache.WriteMemory`)
  and tracks them again before the store reads the old bytes and treats the pages as clean, so
  the stored bytes never reach it. The partial texture upload re-tracks its dirty pages
  (`RestorePartialPages`) before it reads them (`RefreshPartialContents`, `texture_cache.h:4289`),
  like the full path (`TrackImage` before the read). Re-tracking after the read let a store between
  read and re-track see an untracked page, report nothing and get lost while the cache cleared
  `CpuModified`. A store reported during the upload waits on `texture_cache.mutex` in
  `OnCPUWrite` (`vk_rasterizer.cpp:1487-1489`) and dirties the page again after it. The
  `[partial_upload]` test stores through a real `Core::Memory` from inside the upload and goes red
  with the old order. Outside the guarantee: a single store whose page check runs before the
  re-track and whose bytes land after the read (main's full path has the same window), and
  NCE/direct host writes that bypass `Memory`. The fence each intercepted store and each positive
  tracking call now pays is not measured on its own; gameplay gives scene-level timing only.
  Tracking a page again bumps `g_pages_tracked_generation`
  (`device_memory_manager.h:37`, bumped at `device_memory_manager.inc:725` after a positive
  `UpdatePagesCachedCountNoLock`); each store reads the generation before its mark and
  `NoteStoredWrite` (`memory.cpp:1102`) marks again after the store when it changed and a page of
  the store is cached again. Both sides use seq_cst fences: either the cache's read sees the store
  or the store's check sees the bump, for a store that starts on a tracked page. Exclusive stores mark again only when the compare-and-swap
  stored. The `[tracked_generation]` test drives `Memory::Write32`, `WriteBlock` and
  `WriteExclusive32` through `HandleRasterizerWrite`, `GPU::OnCPUWrite` and a rasterizer that
  resyncs the page inside its first report; it goes red without the second mark. A store to a
  page the cache drops in that report, while it re-tracks the page below, is not marked again:
  only the store's own pages count. `Write16`/`Write32`/`Write64` split unaligned stores
  (`memory.cpp:211-236`) and `WriteBlock` stores page by page, so `NoteStoredWrite` sees one page
  per call; its page loop is the fork's general form. The fork's
  `marked_again` counter and its `LOG_INFO` are dropped (diagnostics only); the
  `GpuTrace::NoteCpuWrite` lines around the stores are fork context main does not have. The test reaches
  `system.GPU()` through `System::EmplaceGPUForTest`, built only with `ORCHID_TEST_SEAMS`.
  BuildCraft-Team/lichii-dusk `073ee46ee3` (Mr-Tb), a port of zortos293/Lichii PR #1829.
