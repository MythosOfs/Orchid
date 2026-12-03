# 0028. Hyrule Warriors and Xenoblade performance fixes from the fork scan

Status: accepted, 2026-12-02. Fork-scan item 24, batch A4.

## Context

Hyrule Warriors: Age of Imprisonment (#143), Mario Kart World and the Xenoblade Switch 2 Editions
spend frame time in the present's fence wait, in texture-cache evictions that wait for the GPU and
in shaders the Ampere lowering rejects. Forks fixed these; the ports below adapt them to Orchid.
Rows main already covers or that would do harm are in `.github/fork-scan-skip`. Rows deferred to
later items are in the item 24 report, not in the skip list.

## Decision

- **Present wait per title** (`nx2_present.h`, `ChooseNx2PresentWait` and `WaitForNx2Present`;
  called from `PresentClientBuffer` in `nx2_gsv.h`). Four policies:
  - `ThisFrameUnlessGpuWaits` (default, unchanged): wait for this frame's fence unless a channel is
    suspended on a CPU-released semaphore, then for the previous frame's.
  - `ThisFrame` (`EDEN_NX2_FRAMES_AHEAD=0`): this frame's fence.
  - `PreviousFrame` (`EDEN_NX2_FRAMES_AHEAD=1`, Xenoblade Chronicles 2 S2E `0x0400E95004038001`):
    the previous frame's fence, and this frame's too when the previous one was still on the GPU at
    entry (the Splatoon Raiders guard, ADR 0003).
  - `PreviousFrameOnly` (Mario Kart World, Hyrule Warriors, Xenoblade Chronicles DE S2E
    `0x0400FF500E34A001`): the previous frame's fence only, also with the GPU behind.

  An explicit `EDEN_NX2_FRAMES_AHEAD` wins over the title. Mario Kart World cycles three present
  images and Hyrule Warriors waits for its images on the GPU (`nvnQueueWaitSync` after acquire),
  so waiting here for the frame just submitted made CPU and GPU take turns (Hyrule Warriors: 12-14 ms
  CPU, then 5-19 ms fence wait). Xenoblade DE's render thread waited 8-10 ms a frame in busy areas;
  with the strict wait one spot went from 32 to 53 fps in the fork. Xenoblade 2's fork measurement:
  40.7 -> 59.9 fps average, 33.9 -> 55.8 1 % low (Torigoth, RX 9070 XT). The XC2 fork kept the
  GPU-behind guard and the XC DE fork dropped it; the port keeps each fork's choice. Takoroka/Eglantine
  `0ad89df7dd`, MasonAlexandre/Lichii `01060f7163`, Mcm190's Eglantine `7fbe911614`.
  Reduction: the fork's three `if` chains became one policy function, so the title table and the wait
  order are tested without a running System (`[nx2_video]`, "Nx2 present wait …"), and a source guard pins the call site.
  `EDEN_NX2_FRAMES_AHEAD` is parsed once into a policy (`ParseNx2FramesAhead`); the title's program ID
  is read through a callback only when no override is set, and the per-wait debug log is gone (one
  string format per present on the hot path).
- **Texture-cache evictions without a GPU wait** (`memory_budget.h` `CollectorDownloadsDeletedImages`,
  `CollectorDeleteOrder`; `texture_cache.h` `RunGarbageCollector`). Deleting an image the GPU wrote
  first copies it back, which waits for the GPU. From the expected-memory threshold on, each such
  deletion was a hitch (Ocarina of Time in the fork: 304 of 408 deletions in 40 waits on a camera
  turn). They now happen only in aggressive mode or while `out_of_memory_collect_frames` runs.
  Aggressive mode is the second `Configure(true)` pass, which a collection runs only when memory
  is still at or past `critical_memory` after its first pass (`texture_cache.h` `RunGarbageCollector`);
  and the block-fill order puts them after every image that needs no copy-back (+2.0 to their fill,
  which lies in [0, 1]). Between the two thresholds the cache keeps more GPU-written images, so a
  title on an 8 GB card reaches `critical_memory` sooner. conongnang/Lichii `d7b86404f2`
  (CheezerWheezer), itself from CheezerWheezer/Lichii `132cc46c9e`.
- **Hyrule Warriors' gloom decal shader** (`lower_to_maxwell.h`). Its pixel shader
  `fed969f5c41bb131` was rejected, so every gloom decal draw was skipped. Lowered now:
  - `0xf55`/`0xf56` (convergence-state save, set and restore around each quad shuffle): no-ops like
    BSSY/BSYNC. They write no register: listed in `no_destination`, skipped in the per-tap offset
    backward scan, allowed in the per-tap gather's control-flow proof.
  - FSWZADD `.NDV` (bit 77): copied to Maxwell FSWZADD bit 38, the NDV bit that
    `floating_point_swizzled_add.cpp` decodes. The Maxwell translator does not implement NDV yet (it
    logs it as stubbed), so the bit changes nothing today, but the lowered word stays faithful.
  - TEX `.NDV` (bit 77): copied to Maxwell TEX bit 35, which `texture_fetch.cpp` decodes as `ndv` and
    `FoldImageSampleImplicitLod` needs to rebuild the 3D sample's gradients. The array depth-compare
    TEX special path still requires NDV clear.
  - MOV with a one-lane quad mask (1, 2, 4, 8): `P6 = (laneid & 3) == k AND guest predicate`, then
    `@P6 MOV` from scratch registers R250/R251, P6 saved and restored around it. Masks with two or
    three lanes are still rejected. Not under a uniform guard (`guarded_uniform`): that guard already
    saves P6 into R253, and a second save would overwrite it.

  Rhys Denno's kelvenlaw/Eglantine `fca82eb4d6`, ported to Eglantine as zortos293/Eglantine
  `168924ad52`. The fork's width-function and bounded-control hunks have no counterpart here: main's
  control list at the `0x95f` cut-off already skips both markers.
- **Samples query past a bank keeps its count** (`query_cache/samples_streamer.h`, the
  backend-neutral `SamplesStreamer<Backend>`; `vk_query_cache.cpp` keeps the Vulkan calls in
  `SamplesBackend`). A samples query that grows past `BANK_SIZE` slots without a reset or report was
  reset, dropping its count. A title that reads the counter as a running total sees it fall and the
  unsigned difference wraps to a huge count for a frame (suspected cause of Mario Kart World's
  one-frame white haze). EISA-IO/Lichii `1f10218dbb` (`FoldCurrentQuery`, behind
  `EDEN_NX2_QUERY_FOLD=1`, four banks) carries the count only into the CPU amend value: a replica
  goes to `pending_flush_queries` and its sync operation sets `amend_value`. The GPU-written report
  (the prefix scan into `accumulation_buffer`) never sees the folded slots, so after 257 slots, a
  fold and one more slot the guest reads 1 from the GPU write and 258 from the CPU report. Eden
  (`vk_query_cache.cpp` at XERJ `1cd2ecd`) has no fold: `CloseCounter` (:212) only pauses, and the
  only carry is at the end of `PresyncWrites` (:333-334, `ReplicateCurrentQueryIfNeeded` at :517
  plus `amend_value = accumulation_value`), with the GPU accumulator cleared or scanned over the
  whole sync window at once.

  Orchid's model, on by default with the one-bank threshold: a *segment* is the life of one current
  query, ended by a reset or a carry (the fold in `CloseCounter`, or the carry at the end of
  `PresyncWrites`). Every report is `base + sum of its span`, where base is 0 after a reset and
  otherwise the running total carried so far. The CPU side already works that way (report:
  `value += amend; accumulation = value`; carry: `amend = accumulation`; reset: both 0). The GPU
  side now matches: `pending_sync` holds reports and fold markers with the reset state at the time
  they were made; `PresyncWrites` plans one segment per span start, copies each span into its own
  aligned region and prefix-scans it on top of the GPU accumulator, which therefore holds the same
  total as the CPU amend. The accumulator is cleared lazily when a segment after a reset comes up and
  it is not already zero; a single-slot report from zero skips the scan. A report without a current
  query copies the accumulator. Drivers that do not take GPU-written values (Qualcomm, ARM, Turnip)
  keep the CPU-only path.

  Every device now runs the shared-memory scan (`queries_prefix_scan_sum_nosubgroups.comp`). The fold
  makes segments longer than one subgroup common, which exposed older scan defects, all present in
  Eden (XERJ index of 2026-11-29). Both variants loaded and stored all 2048 slots although
  `QueriesPrefixScanPass::Run` binds only the segment (Eden `queries_prefix_scan_sum.comp:123`/`:92`,
  nosubgroups `:83`/`:125`, `vk_compute_pass.cpp:467-468`); loads and stores past `accumulation_limit`
  are now skipped. The shared-memory variant's up-sweep gave each of its 512 invocations one of the
  1024 additions per step (Eden nosubgroups `:101-109`; 2048 slots gave 1); each invocation now loops
  over its share. The subgroup variant, which Eden picks whenever the device has the subgroup
  operations (`vk_compute_pass.cpp:446-457`), is removed. It compared `accumulation_limit`, the last
  active index, with a count (Eden `:145`; 65 slots with 8 lanes gave 1), its cross-subgroup
  `subgroupShuffle` (`:167`) reached only `gl_SubgroupSize` subgroups, and with both fixed it still
  took its slots by local invocation ID (Eden `:85`/`:118`) while it scanned in lane order and
  combined in subgroup ID order. Vulkan does not tie local IDs to lanes: with adjacent local IDs
  swapped, 65 ones gave 9 at the first slot and a correct total. Its 128 shared totals (Eden `:60`)
  did not cover a subgroup size of 1 either. A correct subgroup scan needs full subgroups
  (`computeFullSubgroups` and the pipeline flag) and slots taken from subgroup and lane IDs; the
  shared-memory scan needs neither, and it is one workgroup per 2048 reports. On the RX 9070 XT
(RADV, which picked the subgroup variant before) #143's 60 s combat window ran the same with either
shader: 59.0 / 59.9 / 52.8 fps mean / median / p5 against 59.4 / 59.9 / 53.3, frames over 1 s left
out, low host load (item 24 A4 fix round 3b, runs 32 and 31). `[lavapipe]` dispatches
  it on lavapipe, skipped without a CPU Vulkan device, against a prefix oracle, with guard slots
  around the segment, once with the guard space bound and once with adjacent local IDs swapped.
  Two gaps predate this change and stay: a report synced on the fence path is freed in
  `CounterReport` while still listed in `pending_sync`, and `ResetCounter` clears the GPU accumulator
  only when the next segment needs it. Tests (`[query_cache]`) drive the streamer with a fake backend
  that models bank copies, the scan and the accumulator, and compare the CPU and the GPU report with
  the number of samples counted since the last reset: the reviewer's counterexample, reports right
  after a fold, after several folds, across a synced fold and after resets, 80 random sequences, and
  that single-slot reports from zero share the resolve buffer without scan alignment padding.

## Consequences

- Titles in the present table can run a frame ahead with the GPU behind. A title that reuses command
  memory like Splatoon Raiders must not be added to `PreviousFrameOnly`.
- The texture cache holds more GPU-written images between the expected and critical thresholds.
- The one-lane MOV uses R250/R251 and P6 as scratch, like the lowering's other expansions
  (R249-R253); it relies on the same assumption that guest programs leave those registers free.
