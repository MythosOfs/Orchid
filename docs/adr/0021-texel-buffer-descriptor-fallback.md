# 0021. Texel buffer bindings fall back to a legal descriptor instead of skipping the draw

Status: accepted, 2026-11-29.

## Context

The texel-buffer clamp port (zortos293/Eglantine 5dbd2a787) validates guest texture-buffer
bindings and skips the whole draw or dispatch when a binding fails. Two gaps remained in Orchid:

- An unmapped guest binding or an empty view resolves to `NULL_BUFFER_ID` with size zero. Without
  `nullDescriptor`, that buffer was a 4-byte dummy without texel usage bits, and `Buffer::View`
  forced offset and range to zero. Descriptor-set mode created a zero-range view (VUIDs
  `VkBufferViewCreateInfo` 00928/00932), and descriptor-buffer mode described the dummy address
  with range zero. A failed view creation put `VK_NULL_HANDLE` into a set that has no
  `nullDescriptor`.
- The buffer cache marks written storage and texture buffers (`MarkWrittenBuffer`) while it binds,
  before the Vulkan side knew whether a texel binding is legal. A skipped draw therefore left
  GPU-written marks, queued downloads, Switch 2 write tracking, storage image modification ticks
  and render-target layout transitions for a draw that never ran.
- Unmapped bindings lost their format in `GetTextureBufferBinding` (`Invalid`, then `R8_UNORM` in
  the runtime), so a typed storage binding such as `R32ui` got an `R8_UNORM` dummy view the shader
  does not declare, and every texel binding was checked for both uniform and storage texel
  features regardless of how the shader used it.

## Decision

`ChooseTexelBufferDescriptor` (`vk_texel_buffer_range.h`) picks the descriptor for every texel
binding, in this order:

1. The guest range, when the binding is mapped, the format has the features the shader's accesses
   need, the clamped range is non-zero and (descriptor-buffer mode) the address is aligned.
2. A null descriptor when `nullDescriptor` is enabled (both modes).
3. One texel block at offset 0 of a runtime-owned 16-byte dummy buffer that has uniform and
   storage texel usage, viewed with the replacement format. 16 bytes holds the largest texel block
   (RGBA32). Its address is checked against the same alignment rule in descriptor-buffer mode.
4. Otherwise none: only then does the draw or dispatch get skipped (`RejectTexelBuffer`).

A guest view whose `vkCreateBufferView` fails takes the same fallback. The dummy starts zeroed but
is shared and writable: every fallback binding of every draw uses it, so a shader that stores into
its fallback leaves those texels for the next fallback read. Reads from a fallback are therefore
undefined values, not guaranteed zeros; with `nullDescriptor` they are zeros and stores are
discarded.

Format and features (`WriteTexelBufferDescriptor`, `TexelBufferUseOf` in `pipeline_helper.h`):

- The binding keeps the format the pipeline resolved (TIC format, or the shader's declared image
  format) through `GetTextureBufferBinding`, also when it is unmapped.
- The replacement format comes from the shader declaration: a typed image buffer uses its declared
  format, a typeless one `R32_UINT` or `R32_FLOAT` by `is_integer`, a texture buffer `R32_FLOAT`
  (SPIR-V declares it as a float sampled buffer). An unmapped binding without a format uses it, and
  the dummy view always does, so the dummy view matches the shader's numeric type.
- Required features follow the accesses: texture buffers need uniform texel, image buffers storage
  texel, and `R32_UINT` image buffers that read and write (image atomics lower to that) storage texel
  atomic as well. `R32_UINT`, `R32_SINT` and `R32_SFLOAT` have these as mandatory features, so the
  replacement is always describable for typeless and atomic bindings.
- A `VkBufferView` must have the format features of every texel usage bit it carries (VUIDs
  `VkBufferViewCreateInfo` 08778/08779). Guest buffers and the dummy carry both texel usages, and a
  view inherits them. With `VK_KHR_maintenance5`, `Buffer::View` chains
  `VkBufferUsageFlags2CreateInfoKHR` with only the usage of the descriptor (uniform texel for texture
  buffers, storage texel for image buffers), and the usage is part of the view key, so a sampled and
  a stored view of one range are separate views. Without it, descriptor-set mode requires the
  features of both usages for the guest format and the replacement: a format with uniform-only
  support (e.g. `E5B9G9R9_UFLOAT_PACK32` on some drivers) falls back to the dummy with `R32_SFLOAT`,
  which has both as mandatory features. Descriptor-buffer mode has no view and keeps the
  per-access check. A driver may accept an invalid view without an error, so the check happens
  before creation instead of relying on the creation result.

Step 4 needs a host without `nullDescriptor` whose driver lacks the required features for the
declared format, a failed view on the 16-byte dummy, or a misaligned dummy address. The memory
requirements of a texel-usage buffer are aligned to `minTexelBufferOffsetAlignment`, so a misaligned
dummy address should not happen.

Ordering: a rejected draw or dispatch must not commit write-side state. Both pipelines finish
descriptor validation before any of it:

- Descriptor-buffer mode checks `DescriptorBufferRing::CanAllocate` first; `Allocate` fails only when
  that check fails, so the late "failed to reserve descriptor memory" skip is gone.
- Graphics: `UpdateGraphicsBuffers` (resolves buffer ids, no marks), `Acquire` (the probe needs the
  descriptor mode), then `CanBindStageTextureBuffers` for every enabled stage, and only then
  `BindHostGeometryBuffers`, `BindHostStageBuffers` (write ticks, readback coverage, queued downloads,
  Switch 2 write tracking), `PushImageDescriptors` (storage image modification ticks) and
  `UpdateRenderTargets` (render-target preparation and layout transitions).
- Compute: `UpdateComputeBuffers`, then `CanBindComputeTextureBuffers`, then `BindHostComputeBuffers`
  and `PushImageDescriptors`.
- The probe runs the same writer with a no-op queue (`TexelBufferProbe`), so it cannot disagree with
  the bind. `HasRejectedTexelBuffer` stays as a safety net after the bind.
- The image views are split in two. `FillImageViews` runs before validation and only looks views
  up: table refresh, view and image creation, and the read-coherence work of `PrepareImageView`
  (guest uploads of CPU-modified images, alias sync). Two sparse write marks stay on this side:
  alias sync (`SynchronizeAliases` → `CopyImage` → `PrepareSparseTilesForWrite` of the destination,
  which calls `Nx2SparseMarkWritten`) and `JoinImages` → `Nx2SparseMarkWritten`. Both record GPU
  writes that already happened to the aliases or the joined images, and they run whether or not the
  draw is accepted, so they are read coherence, not the draw's writes. It also deletes a memoryless sparse image that
  something else wrote since it was made (`UnwrittenSparse` with `Remapped`: a CPU write or an alias
  the GPU wrote) and looks the views up again, so they get a backed image; that write already
  happened, so dropping the image is read coherence. The texel bindings come from these views.
  `CommitImageViews` runs after the last validation return (graphics after
  `CanBindStageTextureBuffers`, compute after `CanBindComputeTextureBuffers`) and does the write-side
  preparation of written views: `PrepareSparseTilesForWrite` (tile binds, pending uploads, sparse
  write mark, dirty ranges), `ReplaceUnwrittenSparse` (sparse write mark, replacement of the
  memoryless image), `ScaleDown` and the scale rating, and for graphics `ReplaceColorFeedbackViews`
  (shadow image and copy). When one of them changed an image it looks the views up again and
  repeats the preparation on the new images until nothing changes. `ScaleDown` erases the image's
  views (`InvalidateScale`), so the pass stops at the first change and the next pass works on the
  views looked up again instead of reading the erased slots.
- Graphics also requests the outside-render-pass context for transform feedback only after
  validation.

## Consequences

- Draws with an unmapped or empty texture buffer run with a fallback instead of being dropped, which
  differs from the fork. `Invalid texel buffer binding` still logs for mapped bindings that fall
  back.
- The runtime null buffer (vertex, index, transform-feedback fallbacks) grows from 4 to 16 bytes and
  gains texel usage bits.
- Tests: `[vk_texel_buffer_range]` covers both descriptor modes with and without
  `nullDescriptor`, the format and features each writer receives, the probe, the shader-derived
  replacement and the pipeline ordering (a source-order check: the pipelines need a device).
  `[texel_reject]` checks that the buffer cache keeps the format of an unmapped binding and that a
  rejected graphics draw or compute dispatch leaves no write tick, queued download, GPU-modified
  range or Switch 2 write bit. Its combined case drives the real texture cache and buffer cache in
  pipeline order with a memoryless sparse storage image, a tiled sparse storage image and a sampled
  render target: a rejection leaves the sparse write tracker, image flags, tile binds, dirty
  ranges, scale ratings, modification ticks, copies, uploads and buffer marks unchanged, and an
  accepted draw or dispatch commits them, prepares the image that replaces the memoryless one and
  leaves the sampled target's scale rating alone.
