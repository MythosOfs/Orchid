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

  The recovery covers only the pool's own allocations. Its callers get a buffer or, as on main,
  `vk::Exception`: `RefreshContents` catches only `std::bad_alloc` around whole-image uploads,
  and written-layer uploads (whose dirty marks are cleared before the upload), async uploads and
  query readbacks catch nothing, so a staging OOM the pool cannot recover still ends emulation
  there. `TranscodeAstcToBcn` converts the one it requests itself (below).

  intellq/Lichii `61c51d3094`, `a4d4b07622`, `ac87f0adab` (Zortos), ported in the final form of the
  last one; the free-and-retry step of `61c51d3094` comes from Frizti/Fritchii `464fbb45bb`.
  Reductions: the fork moved every non-deferred tick at or after the waited tick; ticks
  are never ahead of the current one and deferred buffers carry the maximum tick, so the move
  compares for equality. The fallback does not advance the stream's checked mark: the next stream
  request checks those regions again (they are idle, the fallback verified them) and stamps them.
  `Scheduler::EndPendingOperations` skips the query-cache close when the scheduler has no query
  cache; that only happens in the lavapipe tests, which drive the real pool and scheduler.
- **Written layers upload in chunks of 32 MiB of guest layers** (`texture_cache.h` `UploadLayers`),
  as `UploadInChunks` does for whole images. Four written 16 MiB layers took one 64 MiB buffer
  before. The chunk counts guest layer strides: a layer larger than 32 MiB still stages whole (as
  in the fork), plain formats stage their unswizzled size, which can differ from the guest stride,
  and the pool rounds each request up to its size class. intellq/Lichii `61c51d3094`, UploadLayers
  part.
- **ASTC arrays decode in batches** (`astc_decode_scratch.h`, `TranscodeAstcToBcn`). A batch holds
  as many layers as fit in 64 MiB of RGBA8 (at least one); each batch is decoded and BC-encoded
  into its layers of one output buffer. Free decode images are reused only at the same batch size.
  - No submit between batches: the output staging buffer is requested after the first decode and
    must stay in the tick it was requested in (a mid-batch flush would let the pool hand it out
    again). A single batch keeps main's order: decode, flush, request, encode.
  - Before an upload that will transcode, `PrepareImageUpload` (called from `RefreshContents`
    before the staging buffer is taken) recycles finished decode images and waits for the oldest
    pending one while pending plus next decode memory exceeds 512 MiB. `TranscodeAstcToBcn` does
    not recycle again: `UploadInChunks` never takes accelerated images, so every transcode follows
    a `PrepareImageUpload`. Recycling returns at once while the oldest pending image is busy. The
    remaining per-transcode cost on ample VRAM is that recycle, the pending-budget sum and the
    free-image search.
  - The decode image is allocated backed only (`MemoryAllocator::TryCreateImage`: budget, over
    budget, host memory; never the unbacked sparse image `CreateImage` falls back to, which the
    decoder would write into nothing). When it does not fit, as in `068cf489f3`: a free image of
    the same shape with half, a quarter, ... of the batch is used; otherwise every free decode
    image is dropped and the full batch (again, also when there was no free image), then half of
    it and so on down to one layer, is allocated. Halving rounds down (the fork rounds up), so an
    odd batch may take more, smaller dispatches. If one layer does not fit either, the transcode
    throws `std::bad_alloc`, which `RefreshContents` handles like any scratch failure: the image
    stays CPU-modified and uploads again after 60 frames (the fork transitioned the image and
    returned, leaving it empty for good). The 60 frames are kept per image
    (`ImageBase::scratch_retry_frame`): main kept one deadline for the whole cache and honoured it
    only for images of 64 MiB guest size or more, so a small ASTC array with a large decode image
    (1024x1024, two levels, 14 layers: 17.5 MiB guest, 70 MiB decoded) retried on every use, and
    each failure held back every unrelated large upload. The recovery covers the decode image and
    the output staging buffer; the decode image's storage view can still throw a driver error.
  - The output buffer is requested after the first batch is recorded. If the pool cannot recover
    it (`vk::Exception` with `VK_ERROR_OUT_OF_DEVICE_MEMORY`), the decode image goes to the
    pending list with the current tick, since the recorded batch still uses it, and the transcode
    throws `std::bad_alloc` the same way. Main threw `vk::Exception` from the GPU thread there.

  zortos293/Eglantine `068cf489f3` (marcochiusso-lgtm), marArcz/Lichii `9876e4c2f2` (marArcz),
  myshadowww/Lichii `fbac202848` (zortos293). Reductions:
  - The integrated-GPU 256 MiB batch bound of `fbac202848` is not ported: the 64 MiB bound of
    `9876e4c2f2` holds on every device and is tighter.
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
- `[astc_batches]` trimmed layout: a native-tiled 4096x2048 array with three levels and nine
  layers keeps two levels from guest level 1 on (`host_level_offset` 1) and decodes in batches of
  six and three. Its input is staged as `UploadImageContents` does (each layer's tail at the
  compact stride, behind a zeroed prefix, distinct blocks per layer and level); layers 5, 6 and 8
  match single-layer transcodes.
- `[astc_batches]` decode image OOM (lavapipe heap capped at 512 MiB, the rest of it taken by one
  buffer): with 10 MiB left and a free decode image of another shape, that image is dropped and
  the full batch of 12 is allocated; with 45 MiB left the batch halves to 6, and the next upload
  reuses that free 6-layer image; with 20 MiB left it halves to 3, and the next upload reuses that
  free 3-layer image while keeping a free image of another shape; with 2 MiB left the upload throws `std::bad_alloc` and leaves
  nothing pending. Every successful case matches the unconstrained transcode. Before the change
  `CreateImage` fell back to an unbacked sparse image: the batch stayed 12, the free image of
  another shape was kept and the 2 MiB case threw nothing.
- `[texture_cache]` lifetime harness: an upload whose preparation throws `std::bad_alloc` is not
  tried again for 59 frames, while an unrelated 80 MiB image uploads in that window; at 60 frames
  it uploads. Before the change the failed image retried at once and the large image waited.
- `[astc_batches]` allocation results: a try-allocation returns empty for device and host OOM and
  throws on any other error (device lost); an ordinary `CreateImage` that fits is backed, and only
  out of device memory it returns an unbacked sparse image, where `TryCreateImage` returns none.
- `[astc_batches]` output OOM, under the validation layer: the heap is filled to the cap including
  the free space inside VMA's blocks, and the earlier output and readback buffers are requested
  again so that releasing idle buffers frees nothing. The output buffer of a multi-batch transcode
  then only fits once the pool's wait frees those submitted buffers, for an input from a pooled
  buffer (4x4, 14 layers) and from the stream buffer (12x12, 12 layers). Exactly one tick passes
  during the upload (multi-batch uploads never submit otherwise, so the wait ran), the later
  batches are encoded, the readback matches the unconstrained transcode and the layer reports no
  error. With the pool's wait removed the upload throws `VK_ERROR_OUT_OF_DEVICE_MEMORY` in both
  cases. When the output does not fit even after the wait (the requested buffers stay in the
  current tick), the upload throws `std::bad_alloc` and keeps its decode image pending; before the
  change it threw `vk::Exception`.
- The `[astc_batches]` tests passed 20 of 20 runs in random order.
