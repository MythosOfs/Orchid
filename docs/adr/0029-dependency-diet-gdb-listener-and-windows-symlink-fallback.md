# 0029. Dependency diet: GDB listener lifetime, loopback test seam, Windows reparse fallback, FFmpeg prefix check

Status: accepted, 2026-12-04. Symbols: `Core::Debugger` (constructor `loopback_only`,
`InitializeServer`, `Port`), `Common::FS::IsSymlink` (Windows branch, `src/common/fs/symlink.cpp`),
test `find_ffmpeg_component` (`src/tests/cmake/find_ffmpeg_component/CMakeLists.txt`).

Evidence: reviews R1-R4 of item 180 (`dep-diet/review-r4.md`, probes under `review-r4-claude/`).

## 1. GDB acceptor is closed before `listening_port` is cleared

### Context

`Debugger::Port()` tells a caller which port the stub listens on; `0` means "not listening".
The server thread used to leave the acceptor alive until the thread lambda was destroyed, after
`listening_port = 0`. When the thread ended on its own (an `accept` error such as `EMFILE`), `Port()`
read `0` while the port was still bound, so the same port could not be bound again (R3: 3/3
`EADDRINUSE`).

### Decision

The thread lambda owns the acceptor. It moves it into a `listener` local in an inner block and
leaves the block before `listening_port = 0`. Observing `Port() == 0` therefore guarantees the port
is free. `ShutdownServer` (`request_stop`, `io_context.stop`, `join`) ends the same path.

### Rejected alternatives

- Clearing `listening_port` first and closing at lambda end: the test is red only for the few
  microseconds between the two, so it cannot guard the order. The first mutation run
  (`20261204-051259`) let "drop the close" survive; with the block the mutation is killed
  (`20261204-052545-1398296`, line 159, 100 %).
- Keeping the acceptor as a `Debugger` member: it would have to be closed from the server thread
  and from the destructor, with a race on both.

### Evidence

Test "The debugger listens on loopback and releases its port when its server thread ends"
(`src/tests/core/debugger_stop_reply.cpp`): `RLIMIT_NOFILE` = 0 forces `accept` to fail, the test
waits for `Port() == 0` and binds the port again. R4: probe against both revisions (f9ad: 3/3
`EADDRINUSE`; 25a0: 3/3 bind succeeds, `Port()` = 0); repo test 20/20 serial, 20/20 in four
parallel processes.

Known limit: an accept error while a client is connected leaves the listener open (pre-existing).

## 2. `loopback_only` exists for tests only

### Context

Production binds the stub to `address_v4::any()` (users attach a remote GDB). A test that does the
same listens on every interface of the CI host and collides with other jobs.

### Decision

`Debugger(system, port, loopback_only = false)`. Only tests pass `true`. The default and the
production call keep `0.0.0.0`; behaviour for users is unchanged.

### Rejected alternatives

- Binding to loopback in production: breaks remote debugging.
- A global setting or environment variable: a user-visible knob for a test need.

### Evidence

R4: constructor of the repo test binds `127.0.0.1`, a bind to `127.0.0.2:<port>` succeeds 3/3
(f9ad: 3/3 errno 98 with the listener on `0.0.0.0`); `strace` of the test shows only `127.0.0.1`
listener binds; the default constructor still listens on `0.0.0.0`.
Same kind of seam as [0023](0023-cubeb-recovery-clock-and-watchdog-test-seam.md).

## 3. Windows: reparse tag fallback and stack buffer

### Context

`IsSymlink` replaced Boost.Filesystem and reads the reparse tag via
`GetFileInformationByHandleEx(FileAttributeTagInfo)`. Some filesystems and drivers (FAT/exFAT,
network and virtual filesystems) reject that class with `ERROR_INVALID_PARAMETER` (87) or
`ERROR_NOT_SUPPORTED` (50). Without that fact the fallback looks like dead code.

### Decision

On 87 or 50 only: `GetFileInformationByHandle` for the attributes and, when the reparse bit is
set, `FSCTL_GET_REPARSE_POINT`; the tag is the first `DWORD` of the returned buffer. Any other error
is reported through `ec`. The reparse buffer is a `std::array<BYTE, MAXIMUM_REPARSE_DATA_BUFFER_SIZE>`
(16 KiB) on the stack, and `CloseHandle` runs directly after the last query. Nothing between
`CreateFileW` and `CloseHandle` allocates or throws.

### Rejected alternatives

- `std::vector` buffer: under memory pressure `bad_alloc` leaked the handle (R3: `opens=4 closes=1`).
  Fixed state: `opens=4 closes=4`.
- A RAII handle wrapper: more code than removing the throwing allocation.
- Treating 87/50 as "not a symlink": would hide real junctions on those volumes.

### Evidence

MinGW binaries under Wine (R4, not native Windows): allocation probe red on f9ad, green on 25a0;
errors 0/87/50/5 close all handles; `fs_symlink` repo test passes normally and with injected 87 and
50 (6/6, 15 assertions each). Not covered: native Windows, FAT/exFAT, hosted Windows CI.

## 4. FFmpeg prefix check compares normalized paths, case-sensitively

### Context

The `find_ffmpeg_component` test asserts that the found library lies under `FFMPEG_DIR`, so a
system FFmpeg cannot satisfy the test unnoticed. `FFMPEG_DIR` often carries a trailing separator,
`//` or `./`; a plain string prefix test then failed on valid prefixes (R3).

### Decision

`cmake_path(IS_PREFIX FFMPEG_DIR <library> NORMALIZE ...)`. Normalization removes trailing and
double separators and dot segments. It does not fold case and does not resolve symlinks: Linux paths
are case-sensitive, and resolving symlinks would accept a library outside the prefix that only
links into it.

### Rejected alternatives

- `STRPREFIX`: fails the separator forms.
- `REALPATH` on both sides: accepts out-of-prefix libraries reached through symlinks, which weakens the check.
- Case-insensitive compare: would accept a different path on case-sensitive filesystems.

### Evidence

CTest `find_ffmpeg_dir_trailing_separator`. R4 matrix with five valid forms (`plain`, `slash`,
`double`, `dotted`, symlink path with trailing separator): f9ad only `plain` green, 25a0 all five;
negative cases (foreign path in cache) stay red on both.
Limit: only the `FFMPEG_DIR` variable is checked, not `ENV{FFMPEG_DIR}`.
