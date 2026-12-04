# 0023. Cubeb recovery clock and the watchdog test seam

Status: accepted, 2026-11-30. Symbols: `AudioCore::Sink::CubebRecoveryClock`,
`CubebSink` (constructor, `watchdog`), `CubebSinkStream::Watch`.

## Context

The Cubeb sink reopens a lost stream from its own watchdog thread: it polls about
once a second and, when a stream's data callback has been silent for more than
five seconds on two consecutive checks, it closes and reopens the backend. Two
recovery tests (lost sink, stalled callbacks) used to sleep in real time for the
1 s poll and the 5 s timeout, about 2 s and 6 s per run.

The clock was already a seam (`CubebRecoveryClock::now`, default
`std::chrono::steady_clock::now`), but the poll interval was a fixed value in the
watchdog thread. A first version let tests set the interval to zero and pump a
public `WatchStreams()` by hand. That bypassed the production thread, so a bug
that dropped the `Watch()` call inside the thread loop (a device would stay mute
forever) could no longer turn a test red, and it duplicated the loop body.

## Decision

- `CubebRecoveryClock` carries one more seam: `wait`, called by the watchdog with
  the `streams_mutex`-owned `unique_lock` and the thread's `stop_token`. It
  returns nothing; the loop owns the stop decision: it checks
  `stop.stop_requested()` before every sweep and only then iterates the streams.
  The default `wait` is empty, so the loop takes a `condition_variable_any`
  `wait_for(lock, stop, poll_interval)`; that `condition_variable_any` is created
  once before the loop, as on the base, not per poll. `poll_interval` defaults to
  1 s, so production keeps its 1 s poll and the same `streams_mutex` it always
  held while iterating. A test may shorten `poll_interval` for its own run;
  production keeps 1 s. `on_wait`, if set, is called just before the default timed
  wait so a test can observe entry without sleeping.
- The watchdog thread stays the only driver. The stream loop, `Watch()` and the
  recovery run on the production path in both tests; there is no second copy of
  the loop and no public method that reaches it.
- A test injects a `wait` that parks until the fixture releases a tick, advancing
  the fake clock first. Releasing a tick lets exactly one loop iteration run, so
  the number of checks and the simulated time at each check are exact. Both the
  fixture's parking handshake and the "thread entered the wait" handshake are
  checked fatally (`REQUIRE` on `wait_for`'s return) with a 2 s bound, never an
  unbounded sleep; a thread that fails to park or to acknowledge a tick fails the
  run instead of hanging.
- The production default is exercised by four test cases, each with its own
  `Fixture` and `CubebSink`, destroyed synchronously like every other test:
  (a) a regular poll reaches the stream and reopens a lost device, (b) the poll
  interval spaces failed reopen attempts apart, (c) a stop during the wait ends
  the thread well before the interval, (d) an immediate stop ends it. A separate
  case checks the 1 s default of `poll_interval`.
- (b) measures only failed reopens: the fake `cubeb_stream_init` timestamps an
  open only while the device is unavailable, so the initial open never enters a
  measurement. The spacing between the first two failed reopens, each behind a
  full wait, must be at least ~15 ms for a 20 ms interval; a busy-spin that
  sweeps without waiting fails.
- (c) uses a 10 s interval and `on_wait` to signal entry into the default wait
  (no sleep), then destroys the sink and requires the join to take under 1 s.
- A hanging join cannot be bounded inside the test process: a helper thread that
  outlives its stack frame or fixture writes into freed state. So the bound
  belongs to the parent: (a)–(d) carry hidden Catch2 tags
  (`[.][cubeb_watchdog_poll]` etc.), each has its own CTest entry that runs the
  test binary filtered on that tag with `TIMEOUT 5`, and CTest kills and reaps a
  process whose join hangs, also after an early fatal assertion. The hidden tag
  keeps them out of the unbounded whole-binary `tests` entry; the
  `[cubeb_recovery]` and `[audio_core]` filters still select them.
- The fixture's `wait` must release the caller's lock while parked (the loop's
  `unique_lock` is unlocked, the gate lock taken, both restored on return), just
  as the default timed wait releases it.

## Consequences

- Both recovery tests run in well under a second of wall time, with the real
  watchdog thread, the real stream loop and the real recovery. The default-path
  cases cost at most a few polls (their shortened interval), still under a second.
  A direct run of the test binary has no per-case bound; only `ctest` does.
- Removing the `Watch()` call from the thread loop now fails both tests; a
  `stalled_checks` reset to a non-zero value fails the delayed-first-check
  section (start, advance 6 s, one tick still keeps one open, the second tick
  opens). The boundary at exactly 5 s stays a separate section.
- The production clock is still `steady_clock` and the poll still 1 s because the
  defaults are unchanged; only the way a test reaches them differs.
- The data-callback timestamp path (`CubebSinkStream::DataCallback` ->
  `recovery_clock.now()`) is unchanged apart from the source of the time point;
  the default clock is the same steady clock as before.
