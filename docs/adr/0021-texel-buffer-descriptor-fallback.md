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
  before the Vulkan side knows whether a texel binding is legal. A skipped draw therefore left
  GPU-written marks and queued downloads for a draw that never ran.

## Decision

`ChooseTexelBufferDescriptor` (`vk_texel_buffer_range.h`) picks the descriptor for every texel
binding, in this order:

1. The guest range, when the binding is mapped, the format has both texel-buffer features, the
   clamped range is non-zero and (descriptor-buffer mode) the address is aligned.
2. A null descriptor when `nullDescriptor` is enabled (both modes).
3. One texel block at offset 0 of a runtime-owned 16-byte zeroed dummy buffer that has uniform and
   storage texel usage. 16 bytes holds the largest texel block (RGBA32). Its address is checked
   against the same alignment rule in descriptor-buffer mode.
4. Otherwise none: only then does the draw or dispatch get skipped (`RejectTexelBuffer`).

A guest view whose `vkCreateBufferView` fails takes the same fallback. The shader reads zeros and
its texel stores land in the dummy, so the draw still runs. That keeps the buffer cache's write
marks consistent with the work that actually executed.

Step 4 needs a host without `nullDescriptor` whose driver lacks texel support for a format that
`GetSupportedFormat` could not replace, a failed view on the 16-byte dummy, or a misaligned dummy
address. The memory requirements of a texel-usage buffer are aligned to
`minTexelBufferOffsetAlignment`, so a misaligned dummy address should not happen. For a skipped
draw, the marks it leaves behave like a draw that writes nothing. `SynchronizeBuffer` ran first, so
the host range holds the guest bytes plus earlier GPU writes, and the queued download writes those
same bytes back.

## Consequences

- Draws with an unmapped or empty texture buffer run with zeros instead of being dropped, which
  differs from the fork. `Invalid texel buffer binding` still logs for mapped bindings that fall
  back.
- The runtime null buffer (vertex, index, transform-feedback fallbacks) grows from 4 to 16 bytes and
  gains texel usage bits.
- Tests: `[vk_texel_buffer_range]` covers both descriptor modes with and without
  `nullDescriptor`.
