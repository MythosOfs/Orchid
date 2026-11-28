# 0019. GPU page-table writer serialisation

Status: accepted 2026-11-26, amended 2026-11-27 for texture writeback and sparse backing,
amended 2026-11-28 for registered extents of every image and ioctl rejections.
Symbols: `MemoryManager::notify_guard`, `MemoryManager::pte_guard`,
`PageTableOp`, `BigPageTableOp`, `Unmap`, `GetSubmappedRangeImpl`,
`FlushCaching`.

## Context

Service threads (nx2:gpu job mappings, guest unmaps) run `Map`/`Unmap` concurrently
with GPU-thread walks. Entry writes were unsynchronised: `SetEntry` does a
read-modify-write on a packed u64 shared by 32 entries, so two writers touching
neighbouring pages could lose each other's update; readers walking
`GetSubmappedRangeImpl` could observe `entry == Mapped` while `page_table[index]`
still held a stale value (torn segment with dev address 0 + offset). The batch 4
DMA rework widened this from single-address translation to whole-range walks.
Frizti authored 460425c13b in Amnesia1000/Fritchii. Batch 4 ports its writer
serialisation and local Unmap stash. The fork also has a different mutex name,
MapSerial/BeginMapRead, asynchronous translation workers and the EXP63 hit-check.

## Decision

- `pte_guard` (`std::shared_mutex`) covers `entries`, `big_entries`, `page_table`,
  `big_page_table_dev` and `big_page_continuous`.
- `PageTableOp`/`BigPageTableOp` hold it exclusively for the whole entry-write
  loop and buffer the changed runs into a local `modified_runs` vector;
  `rasterizer->ModifyGPUMemory` is called only after the lock is released.
- `GetSubmappedRange`, `GetSubmappedDeviceRange`, `GetSubmappedCopyPieces`
  (one shared hold across all four walks, so source and destination views cannot
  straddle a remap), `Unmap`'s pre-walk and `FlushCaching`'s per-range walk hold
  it shared.
- `Unmap`/`FlushCaching` use local stash vectors; the shared `page_stash`/
  `page_stash2` members are gone.
- Writers publish `kind_map.Map` and advance `kind_generation` inside the
  exclusive `pte_guard` section, before a rasterizer callback can block.
  Both the new entries and their kind are visible when the callback starts.
  Kind publication acquires `guard` under `pte_guard`. Readers of the kind
  alone acquire only `guard`.
- `notify_guard` (`std::mutex`) is acquired in `PageTableOp`,
  `BigPageTableOp` and `Unmap` *before* `pte_guard` and held through the
  buffered rasterizer callbacks (`ModifyGPUMemory`, `UnmapMemory`). The whole
  update+notify sequence is one serialised epoch: a second op cannot commit
  its PTEs while a first op's notifications are still running, so a stale
  callback can never invalidate a mapping a later commit already published
  (the Unmap(A)-after-Map(B) ABA case). Checking `mapping_updates` before a
  callback is not a substitute — the generation can still move between the
  check and the cache mutex, and a disjoint op's legitimately needed
  invalidation must not be skipped.
- The ioctl bookkeeping mutex can be held across a mapping commit and its cache
  notification. A concurrent texture readback holds the texture mutex while a
  write to an empty NX2 sparse block calls the registry's backing listener.
  Sharing the ioctl mutex with that listener therefore formed a cycle.
  The NX2 listeners now share a separate mutex for their backing and view maps.
  The GMMU and VM limits are initialized before listener registration. The
  listeners queue GPU PTE updates in their command scope and the scope publishes
  them after the listener returns.
- Texture readback obtains the PTE lock shared, checks every GPU and device
  extent against the image's registered backing, and retains the lock through
  swizzling. Every image records its GPU and device extents at registration, so
  a normal image on several device runs writes back as long as none of them
  moved. The recorded extents survive retirement of a queued image.
  A remap that already published different extents causes writeback to skip that
  address space even while the remap's cache notification is pending. A remap
  arriving during the copy waits until the last guest write completes.
- Writers release the exclusive PTE lock before requesting either cache mutex.
  The writeback path can acquire the sparse registry and listener mutex while
  holding the texture mutex and the shared PTE lock. The listener installs SMMU
  backing without acquiring the ioctl mutex or modifying GPU PTEs.
- A big PTE holds one device address for the whole big page. A `MapBufferEx`
  remap that is not aligned to the big page inside a big-page mapping would
  move the translation of the untouched rest of the page, so the ioctl rejects
  it with `BadValue` and logs a warning. Splitting the page into small PTEs was
  not chosen: `Unmap` clears small entries only for the exact mapping size and
  would leave the split tail of an unaligned big mapping mapped. No logged game
  issued such a remap.
- A failed GMMU reservation is never published. `AllocateSpace` releases its VA
  range when `MapSparse` rejects the range, and the linear VA allocator takes its
  fast path only from a free block, so cancelling a rejected reservation cannot
  release a fixed reservation that starts at the cursor. `MapSparse` of zero
  bytes changes nothing, as `Map` and `Unmap` already did.
- Single-address readers (`MemoryOperation` in `ReadBlock`/`WriteBlock`/
  `GpuToCpuAddress`, `IsFullyMappedRange`, `GetMemoryLayoutSize`) stay lock-free
  as before: per-PTE granularity and the `StableMappingGeneration` seqlock cover
  their binding-reuse needs; serialising every translation would cost the hot
  path.

## Consequences

- `GetSubmapped*` results are an atomic snapshot of one writer-op boundary; two
  separate wrapper calls may still straddle an op (callers needing one snapshot
  hold `pte_guard` across the `Impl` calls, as `GetSubmappedCopyPieces` does).
- Notifications now observe a fully written op instead of interleaved mid-op
  state; run coalescing per contiguous change is preserved.
- The CPU-address-space race window (`Core::Memory` PageEntryData, be573e405)
  is a different table but is reached transitively: `SynchronizeBuffer` drains
  CPU-dirty device ranges via `ForEachUploadRange` → `UpdatePagesCachedBatch`
  → `Memory::RasterizerMarkRegionCached`, which runs the
  `CommitRegion`+entry-write sequence that races `ZeroRegion` decommits. That
  window is closed separately by `entry_writes_mutex` (ADR 0020).
