# 0019. GPU page-table writer serialisation

Status: accepted, 2026-11-26; amended same day for `notify_guard`.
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
Ledger port 460425c13b (Amnesia1000/Fritchii), reduced scope: writer serialisation
plus a local Unmap stash; the fork's shared_mutex name, MapSerial/BeginMapRead,
async translate workers and the EXP63 hit-check were not ported.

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
- `kind_map.Map` and the `kind_generation` bump moved inside the exclusive
  `pte_guard` section: the buffered `ModifyGPUMemory` notifications run after
  the lock is dropped, so a second `Map` can commit while a first op's
  notification is still blocked. Publishing the kind under `guard` *after*
  release let that stale publish overwrite the newer kind; inside `pte_guard`
  the entry commit and the kind publish are one atomic step. `guard` is now
  nested below `pte_guard`; `guard`-only readers never take `pte_guard`, so
  the order stays acyclic.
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
- Lock graph: `notify_guard` → `pte_guard` → `guard`. The GPU PTE lock is
  released before every rasterizer callback, so the cache locks
  (`texture_cache.mutex`, `buffer_cache.mutex`) are only ever taken *under*
  `notify_guard`, never under `pte_guard`. Read-only audit: no production
  `MemoryManager::Map`/`Unmap`/`MapSparse` caller sits under a cache mutex —
  callers are SVC/nvdrv/host1x service paths; inside the callbacks the caches
  only run read walks (`ReadBlockUnsafe`, `GetPointer`,
  `IsFullyMappedRange`, `GpuToCpuAddress`) that are lock-free or take
  `pte_guard` shared. The graph stays acyclic.
- Lock order rule: `pte_guard` is a leaf. Nothing inside the exclusive section
  calls the rasterizer or the caches (those take `buffer_cache.mutex`/
  `texture_cache.mutex`), while readers legitimately hold those cache locks when
  they take `pte_guard` shared (`AccelerateDMA::BufferCopy`). A writer that
  notified inside the lock would invert the order and deadlock against such a
  reader.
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
