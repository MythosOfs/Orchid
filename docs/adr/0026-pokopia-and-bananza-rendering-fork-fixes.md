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
