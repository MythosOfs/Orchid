# 0022. `Services` owns and joins its host service threads

Status: accepted, 2026-11-30. Replaces the registration gate from review round R4.

## Context

`Services` starts the host-core service processes (audio, FS, ldn, nvservices, bsdsocket, vi,
nx2:gsv) on host threads. Each builds a `ServerManager`, constructs its service objects, registers
named services through `System::ServiceManager()` and hands the manager to `KernelCore::RunServer`.
Some constructors look up other services with a blocking `GetService` (audctl waits for `set:sys`,
the vi container for `dispdrv` and `nvdrv:s`).

Until R5 these threads were detached. `ShutdownMainProcess` could reset `service_manager`, shut the
kernel down and even start the next kernel while a slow thread was still on its way to `RunServer`.
Review R5 reproduced every variant with a timing probe (now the `[service_lifetime]` tests):

- audio held before audctl, vi held before its container: after `service_manager.reset()` the
  constructor's `GetService` dereferences the null service manager (SIGSEGV at 0x28,
  `sm.h:72`).
- nvservices held past `kernel.Shutdown()`: its manager lands in `server_managers` of a kernel that
  has already freed its objects; `~KernelCore` then destroys it and `~ServerManager` signals a freed
  `KEvent` (`server_manager.cpp:118`).
- nvservices held into the next `kernel.Initialize()`: the reopened registration lets the stale
  thread register into a service manager that does not exist yet (`sm.cpp:68`).

The R4 gate (`RegisterWhileServicesOpen`) covered only the registration call itself, so every other
access of a late thread stayed open. Joining the threads failed in R4 because a thread waiting in a
blocking `GetService` slept in `Svc::SleepThread`, which nothing wakes after `SuspendEmulation`.
Eden has the same detached threads and the same sleep loop, so there was nothing to port.

## Decision

`Services` owns the host threads as `std::jthread`s and joins them in its destructor, so no host
service thread outlives `Services`. `ShutdownMainProcess` destroys `services` right after
`SuspendEmulation` and before `ShutdownCores`, `service_manager.reset()` and `kernel.Shutdown()`.
`~Services` makes every thread finish:

1. `ServiceManager::Close()` marks the service manager closed and wakes every blocked lookup.
   A blocking `GetService` on a host (dummy) thread waits on a condition variable that
   `RegisterService` and `Close` notify, and throws `ServiceManagerClosed` once the manager is
   closed. The host thread wrapper in `Services` catches it and ends the thread. Guest threads keep
   the `SleepThread` loop: they are stopped with their cores and never joined.
2. `KernelCore::CloseServices()` marks the services closed and destroys the running server
   managers, which stops their loops. From then on `KernelCore::RunServer` refuses new managers,
   under the same `server_lock`, until the next `KernelCore::Initialize`.
3. The threads are joined. A thread that was still constructing services finishes against a live
   but closed service manager and a live kernel; its `RunServer` is refused and it returns.

`~ServerManager` waits for its loop to end, as before: tests run `LoopProcess` directly on their
own thread and destroy the manager while the loop may still be starting, so the destructor cannot
tell "never loops" from "loops soon" by itself. Only the two cases that are known never to loop skip
the wait: a manager refused by `KernelCore::RunServer` (`ServerManager::RunServer` sets `m_stopped`,
because the kernel moves from the pointer only when it accepts the manager), and a manager destroyed
by an exception unwind before its loop started (a host thread whose constructor threw
`ServiceManagerClosed`). A first version set `m_stopped` in the constructor instead; the destructor
then returned while a directly started loop was still running and the loop thread used the freed
manager (the spec-A hang in `cmif_out_buffer.cpp`).

Because no host service thread survives `~Services`, `KernelCore::Initialize` can reopen
`RunServer` for the next load without a race.

## Consequences

- `Services` must be destroyed through `ShutdownMainProcess` (after `SuspendEmulation`, with the
  kernel still running). The join waits for every host service thread; a service handler that
  blocks on something other than a service lookup or its server loop would hang the shutdown.
- A blocking `GetService` from any other host thread (frontend, applet threads) after `Close`
  throws `ServiceManagerClosed` instead of sleeping forever. Only the `Services` host threads catch
  it.
- Guest-core service processes and host threads that are not started by `Services` are not
  joined; they end with the kernel as before.
- `g_nx2_gsv_server` (nx2:gsv) is cleared in `~ServerManager` as before; a manager refused by
  `RunServer` clears it the same way.
- Tests: `[service_lifetime]` (`nx_archive.cpp`) holds one host thread through the test seam
  (`core/test_seam.h`, compiled only with `YUZU_TESTS`) until a shutdown stage and requires the
  thread to exit before `service_manager.reset()`; all four cases crash without this decision.
  `[service_registration]` checks that a refused or unwound manager is destroyed without waiting,
  that a blocking host-thread lookup wakes on registration and on `Close`, and that the destructor
  waits for a directly started loop in three cases: a loop already running at scope end, a loop
  that starts while the destructor runs, and a loop already running when an exception unwind
  destroys the manager. The seam `server-manager:destroying` marks the destructor start and
  `server-loop:return` holds the returning loop until the destructor would have finished, so a
  missing wait fails deterministically.
- Both test groups run under `HangWatchdog` (`tests/core/system_test_context.h`): a join or wait
  that hangs for 5 s fails the test binary with a message instead of stalling the run. 5 s stays
  below the mutation runner's per-test limit, so a mutant that hangs counts as detected.
- `host_resources.cpp` (`[host_resources]`) measures RSS growth on a block from `mmap`
  (`VirtualAlloc` on Windows) instead of a `std::vector`. With the host threads now joined, glibc
  can serve the 64 MiB vector from freed, still-resident heap pages, so RSS did not grow and the
  48 MiB check failed on some seeds (spec-A 3029471885, full 1186427319). Fresh pages make the
  growth real again; the test still fails when the block is not touched.
