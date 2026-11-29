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
- `FillImageViews` still runs before validation: the texel bindings come from its views. It prepares
  sparse backing and feedback copies, but marks no image modified.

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
  range or Switch 2 write bit.
