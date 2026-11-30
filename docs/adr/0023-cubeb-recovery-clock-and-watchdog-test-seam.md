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
  `wait_for(lock, stop, poll_interval)`; `poll_interval` defaults to 1 s, so
  production keeps its 1 s poll and the same `streams_mutex` it always held while
  iterating. A test may shorten `poll_interval` for its own run; production
  keeps 1 s.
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
- A dedicated test exercises the production default: a shortened `poll_interval`,
  the empty default `wait`, and the real loop. It checks that a regular poll
  reaches the stream (a lost device is reopened), that a stop during the wait
  ends the thread, and that an immediate stop ends it. A join that would block is
  run in a helper thread under `future::wait_for`, so a hang becomes a failure.
- The fixture's `wait` must release the caller's lock while parked (the loop's
  `unique_lock` is unlocked, the gate lock taken, both restored on return), just
  as the default timed wait releases it.

## Consequences

- Both recovery tests run in well under a second of wall time, with the real
  watchdog thread, the real stream loop and the real recovery. The default-path
  test costs at most a few polls (its shortened interval), still under a second.
- Removing the `Watch()` call from the thread loop now fails both tests; a
  `stalled_checks` reset to a non-zero value fails the delayed-first-check
  section (start, advance 6 s, one tick still keeps one open, the second tick
  opens). The boundary at exactly 5 s stays a separate section.
- The production clock is still `steady_clock` and the poll still 1 s because the
  defaults are unchanged; only the way a test reaches them differs.
- The data-callback timestamp path (`CubebSinkStream::DataCallback` ->
  `recovery_clock.now()`) is unchanged apart from the source of the time point;
  the default clock is the same steady clock as before.
