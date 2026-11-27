# 0020. CPU page-entry write ordering vs decommit

Status: accepted, 2026-11-26. Symbols: `Memory::Impl::entry_writes_mutex`,
`MapPages`, `MarkRegionDebug`, `RasterizerMarkRegionCached`,
`SparseLargeVector::ZeroRegion`.

## Context

`Common::PageTable::entries` is a `SparseLargeVector<PageEntryData>`: entry
storage is committed/decommitted at host-page granularity (4 KiB = 512 entries =
2 MiB of guest space). `ZeroRegion` zeroes partial ends and `madvise`s
(`MADV_DONTNEED` on Linux) or frees fully covered host pages; `CommitRegion`
re-mprotects pages and sets the committed bit.

Entry writes were never ordered against decommit: a GPU-thread
`RasterizerMarkRegionCached` (reached via `UpdatePagesCachedBatch` from DMA and
texture paths) or `MarkRegionDebug` ran `CommitRegion` then a per-entry write
loop, while a guest `UnmapRegion` ran `ZeroRegion` on an overlapping range. The
unmap could decommit storage between the mark's commit and its stores; on Linux
the store then silently re-faults the host page and re-marks an entry that was
just unmapped (a decommitted entry reappears as mapped; on Windows the store
faults). Upstream observed this as a crash 20 s into Kirby Air Riders
(11-07 note in the original change). Batch 4 widened reachability: the reworked
`DMACopy` synchronizes previously skipped disjoint DMA backings, so
`SynchronizeBuffer` -> `ForEachUploadRange` -> `UpdatePagesCachedBatch` ->
`RasterizerMarkRegionCached` now marks pages the old code never reached.
Port of be573e405 by Takoroka in Takoroka/Eglantine, plus the `MapPages` store scope the coordinator
asked to verify.

## Decision

- `entry_writes_mutex` (`std::mutex`, member of `Memory::Impl`) serializes all
  commit+entry-write sequences and `ZeroRegion`:
  - `MarkRegionDebug`: lock before `CommitRegion`.
  - `RasterizerMarkRegionCached`: lock before `CommitRegion` (the fastmem block
    above may already hold `read_trap_mutex`; order is read_trap_mutex then
    entry_writes_mutex).
  - `MapPages`: one lock covering both branches - the `!target` `ZeroRegion`
    (original fix) and the `target` `CommitRegion`+`Store` loop, which is the
    same commit+write pattern and would otherwise interleave identically with
    a concurrent decommit (map vs unmap of an overlapping span resurrecting
    `Memory` entries).
- `entry_writes_mutex` is a leaf: the locked sections only touch `entries.*`
  (mprotect/madvise/memset, atomic u64 entry stores) and
  `system.DeviceMemory().GetPointer`. Consistent order below
  `read_trap_mutex`, which `MapMemoryRegion`/`UnmapRegion`/
  `RasterizerMarkRegionCached` may hold on entry in fastmem builds.
- Readers (`WalkBlock`, `ProtectRegion`, `DisarmReadTraps`, single-entry
  `entries[i]` accesses) stay unlocked: `PageEntryData` reads/writes are atomic
  u64, so readers observe old or new values - a decommit mid-read yields a
  zeroed `Unmapped` entry on Linux, which the readers already handle. Making
  every translation read take the lock would tax the hot path for no semantic
  gain; the remaining reader-vs-decommit window on Windows
  (`VirtualFree`+`GetUnchecked`) is pre-existing and unchanged by this port.

## Consequences

- After an `UnmapRegion` completes, all entries in its span are `Unmapped`;
  a later `RasterizerMarkRegionCached`/`MarkRegionDebug`/`MapPages` sees the
  zeroed state and either skips (mark on `Unmapped`) or repopulates (map).
  Resurrected `RasterizerCachedMemory`/`Memory` entries inside an unmapped
  span are impossible.
- `MapMemoryRegion` vs `UnmapRegion` on overlapping vaddr spans now serialize
  at the entry store too (guest-API-level map/unmap overlap remains a guest
  program error, but the emulator's entry storage can no longer be left
  corrupt).
- `block_count` CAS inside `MapPages` now runs under the lock; harmless.
