# 0029. Low-VRAM staging and ASTC decode fixes from the fork scan

Status: accepted, 2026-12-03. Fork-scan item 24, batch A5.

## Context

On small-VRAM and integrated GPUs (Super Mario Bros. Wonder, Donkey Kong Bananza) a staging buffer
the device had no memory for threw from the GPU thread and ended the emulator. Two callers asked
for far more staging memory than one upload needs: `UploadLayers` staged every written layer of
an array in one buffer, and `TranscodeAstcToBcn` decoded every layer of an ASTC array into one
RGBA8 image (a 1365x1365 array of 90 layers with 11 levels: 853 MiB). Forks fixed both; the ports
below adapt them to Orchid. Deferred rows of the batch are in the item 24 report, not in
`.github/fork-scan-skip`.

## Decision

- **Staging buffers recover from OOM** (`vk_staging_buffer_pool.cpp` `CreateStagingBuffer`,
  `ReleaseIdleBuffers`; `MemoryAllocator::TryCreateBuffer`). A failed allocation:
  1. frees every cached staging buffer the GPU is done with and retries;
  2. waits for the GPU (`Scheduler::Finish`), frees again and retries. Buffers and stream regions
     handed out in the tick before the wait are moved to the tick after it: their caller has not
     recorded its copy yet, so freeing or reusing them would hand out memory still in use;
  3. serves a non-deferred upload from the stream buffer's idle end, when it fits there and its
     regions are idle. The fork took the stream space unchecked; after a wrap in the same tick that
     space still holds data handed out before the wait (now marked busy for the next tick), so the
     unchecked fallback overwrote it;
  4. throws otherwise. Downloads and deferred uploads (held across ticks) cannot use the stream
     buffer, so they still throw.

  intellq/Lichii `61c51d3094`, `a4d4b07622`, `ac87f0adab` (Zortos), ported in the final form of the
  last one. Reductions: the fork moved every non-deferred tick at or after the waited tick; ticks
  are never ahead of the current one and deferred buffers carry the maximum tick, so the move
  compares for equality. The fallback does not advance the stream's checked mark: the next stream
  request checks those regions again (they are idle, the fallback verified them) and stamps them.
  `Scheduler::EndPendingOperations` skips the query-cache close when the scheduler has no query
  cache; that only happens in the lavapipe tests, which drive the real pool and scheduler.
- **Written layers upload in chunks of at most 32 MiB** (`texture_cache.h` `UploadLayers`), as
  `UploadInChunks` does for whole images. Four written 16 MiB layers took one 64 MiB buffer before.
  intellq/Lichii `61c51d3094`, UploadLayers part.
- **ASTC arrays decode in batches** (`astc_decode_scratch.h`, `TranscodeAstcToBcn`). A batch holds
  as many layers as fit in 64 MiB of RGBA8 (at least one); each batch is decoded and BC-encoded
  into its layers of one output buffer. Free decode images are reused only at the same batch size.
  - No submit between batches: the output staging buffer is requested after the first decode and
    must stay in the tick it was requested in (a mid-batch flush would let the pool hand it out
    again). A single batch keeps main's order: decode, flush, request, encode.
  - Before an upload that will transcode, `PrepareImageUpload` (called from `RefreshContents`
    before the staging buffer is taken) recycles finished decode images and waits for the oldest
    pending one while pending plus next decode memory exceeds 512 MiB.

  zortos293/Eglantine `068cf489f3` (marcochiusso-lgtm), marArcz/Lichii `9876e4c2f2` (marArcz),
  myshadowww/Lichii `fbac202848` (zortos293). Reductions:
  - The integrated-GPU 256 MiB batch bound of `fbac202848` is not ported: the 64 MiB bound of
    `9876e4c2f2` holds on every device and is tighter.
  - `068cf489f3` halves the batch when the decode image fails to allocate. Orchid's
    `MemoryAllocator::CreateImage` spills to host memory instead of failing, so there is no
    failure to react to; the fixed 64 MiB batch bounds the image up front.
- **`EDEN_NX2_NO_NATIVE_ASTC`** (`vulkan_device.cpp`) reports no native ASTC support. Lavapipe
  samples ASTC natively, so without it the transcode path never runs there; the tests set it
  around device creation.

## Not ported

- The batch's texel-buffer view cleanup row: the fork needed eight follow-ups for view lifetime
  (stamps across ticks, shared ownership, a delayed ring). Main's `Buffer::View` logs and returns a
  null view when the driver refuses one instead of throwing, and the trigger (NVIDIA's view table)
  cannot be checked on the test host's RDNA4. A safe sweep needs a stamp at descriptor record.
- The Mario Kart World BC6H mip-tail row moves to item 170, which owns that game's runs.

## Verification

- `[staging_oom]` (lavapipe heap capped at 192 MiB with `EDEN_NX2_VRAM_LIMIT_MIB`): main throws on
  both recovery cases; without the tick move the current-tick buffer is freed. A stream region
  handed out before the recovery is still busy when the stream wraps onto it afterwards; after a
  wrap in the waited tick the fallback throws instead of reusing the stream (the fork's unchecked
  fallback returned the busy stream space). The fallback also checks region 0 when a wrap left
  `free_iterator` at 0, and the busy regions right past `free_iterator` after a wrap onto a free
  region 0.
- `[texture_cache]` lifetime harness: four 16 MiB layers stage in 32 MiB buffers; a whole-image
  upload calls `PrepareImageUpload` before taking its staging buffer.
- `[astc_batches]` (lavapipe, `EDEN_NX2_NO_NATIVE_ASTC`): a 14-layer 1024x1024 array with two
  levels decodes in batches of 12, and layers 0, 11, 12 and 13 match single-layer transcodes. The
  test's input map starts behind zeroed bytes, as stream-buffer maps do, so a wrong batch input
  offset decodes the wrong layers instead of reading past the buffer and crashing lavapipe.
  Without the batch the decode image has 14 layers; without the wait an upload past the 512 MiB
  pending budget does not wait. A free decode image is reused only for the same width, height,
  levels and batch. With the validation layer (synchronization validation on) the batched decode
  reports no error: it catches a wrong first-batch layout, a missing barrier between batches and a
  batch input range past the staging buffer, none of which change lavapipe's output.
- Not covered by a test: the `host_level_offset` path (native tiling above 2048) of the batch
  input stride.
