# 0022. Service registration closes with `CloseServices`

Status: accepted, 2026-11-30.

## Context

`Services` starts the host-core service processes (audio, FS, ldn, nvservices, bsdsocket, vi,
nx2:gsv) on detached host threads. Each builds a `ServerManager`, registers its named services
through `System::ServiceManager()` and then hands the manager to `KernelCore::RunServer`.
`ShutdownMainProcess` can start before a slow thread got that far: it calls
`kernel.CloseServices()`, `ShutdownCores()`, then resets `services` and `service_manager`. A thread
that registered after that dereferenced the reset `service_manager` (null, the crash at offset
0x28 is the `ServiceManager` lock). A cold start followed by an immediate shutdown hits this; in the
tests it was `[system-load]` "NX: a cold start publishes the native extras to the frontend slot",
which crashed (SIGSEGV after its assertions passed) in the seed 756319405 order of review R4
whenever earlier tests changed the timing.

Joining the host threads instead does not work: a thread waiting in
`ServiceManager::GetService(name, true)` sleeps through `Svc::SleepThread`, and after
`SuspendEmulation` and `ShutdownCores` nothing wakes it, so the join hangs (audio waiting for
`set:sys`, vi for `dispdrv` when no guest core ever ran).

## Decision

`KernelCore::RegisterWhileServicesOpen` runs a registration under its own mutex unless
`CloseServices` has marked the services closed; `ServerManager::RegisterNamedService` registers
through it and skips the port when the services are closed. `CloseServices` sets the mark under the
same mutex before it clears the server managers, so a registration either finishes before the
close or does not touch the service manager at all. `KernelCore::Initialize` reopens registration
for the next load. A late manager still reaches `RunServer`, which keeps it until
`kernel.Shutdown()` closes the services again, as before.

## Consequences

- The threads stay detached. A thread parked in a blocking `GetService` at shutdown never wakes and
  leaks as before; a thread that runs service code other than registration after the reset (for
  example a constructor that calls `System::ServiceManager()` late) is not covered.
- Test: `[service_registration]` registers through a `ServerManager` after `CloseServices` with no
  service manager (a null dereference without the gate) and checks that the next
  `KernelCore::Initialize` reopens registration. The timing-dependent check is the full suite in the
  seed 756319405 order, which crashed at `nx_archive.cpp:400` without the gate.
