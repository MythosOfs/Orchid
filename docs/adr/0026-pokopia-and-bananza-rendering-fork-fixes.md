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
  (`[sparse]` test: red trap at the assert, green with the exemption). dscx/Eglantine `7b0d9d20a3`
  (diamond3500). Not ported from the same commit: the service half (main's
  `ReportUnimplementedFunction` already returns before `UNIMPLEMENTED_MSG` when auto-stub answers,
  `service.cpp:192-200`) and the nx2:camera 23-word request dump with guest pc/lr, which is
  diagnostics only.
- A clear invalidates a bound target (skips its upload from guest memory) only when it writes that
  target: `IsFullClear(view, slot)` adds `ClearWritesTarget` to the area check (`texture_cache.h`).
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
  a CPU read's flush and for a fence download without the calls. The list page copies and the
  eviction download have no unit route; they call the same barrier after the same kind of copy.
  Takoroka/Eglantine `ff6a6ac471`, idea from zortos293's Lichii fork (`aa3173300`).
