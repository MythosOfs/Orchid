# 0029. Dependency diet: GDB listener lifetime, loopback test seam, Windows reparse fallback, FFmpeg prefix check

Status: accepted, 2026-12-04. Symbols: `Core::Debugger` (constructor `loopback_only`,
`InitializeServer`, `Port`), `Common::FS::IsSymlink` (Windows branch, `src/common/fs/symlink.cpp`),
test `find_ffmpeg_component` (`src/tests/cmake/find_ffmpeg_component/CMakeLists.txt`).

Evidence: reviews R1-R4 of item 180 (`dep-diet/review-r4.md`, probes under `review-r4-claude/`).


## 1. GDB acceptor is closed before `listening_port` is cleared

### Context

`Debugger::Port()` tells a caller which port the stub listens on; `0` means "not listening".
On `f9ad9157dd` the acceptor was a member (`std::optional<tcp::acceptor> acceptor`) and `Port()`
returned `acceptor->local_endpoint().port()`. When the server thread ended on its own (an `accept`
error such as `EMFILE`), `Port()` kept reporting the port and the port stayed bound (R3: `Port()`
nonzero and 3/3 `EADDRINUSE` on a new bind).

### Decision

The thread lambda owns the acceptor. It moves it into a `listener` local in an inner block and
leaves the block before `listening_port = 0`; `listening_port` is a `std::atomic`. `Port() == 0`
therefore means the listener is closed. `ShutdownServer` (`request_stop`, `io_context.stop`,
`join`) ends the same path.

The order is enforced by block scope, not by a test: no test can tell the acceptor closed before
or after `listening_port = 0`. That is why it is recorded here. Mutation run
`20261204-052545-1398296` (line 159) covers only the reset of `listening_port` (`listening_port = 5`
killed, `listening_port == 0` invalid); it has no mutant for the close.

### Rejected alternatives

- Member acceptor (state of `f9ad9157dd`): `Port()` reads `local_endpoint()` on the caller thread
  while the server thread would close the acceptor, a race between those two threads. The
  destructor is not involved: it calls `ShutdownServer` (`join`) before members are destroyed.
- Draft with an explicit `acceptor.close()` before `listening_port = 0` (never committed; run
  `20261204-051259-1318296`, source hash `05252148…`): removing the call (line 156) survived,
  because the lambda's destructor then closes the acceptor microseconds after the reset. The block
  scope removes that call, so the close cannot be dropped.

### Evidence

Test "The debugger listens on loopback and releases its port when its server thread ends"
(`src/tests/core/debugger_stop_reply.cpp`): `RLIMIT_NOFILE` = 0 forces `accept` to fail, the test
waits for `Port() == 0` and binds the port again. R4: probe against both revisions (f9ad: `Port()`
nonzero, 3/3 `EADDRINUSE`; 25a0: 3/3 bind succeeds, `Port()` = 0); repo test 20/20 serial, 20/20
in four parallel processes.

Known limit: an accept error while a client is connected leaves the listener open (pre-existing).

## 2. `loopback_only` exists for tests only

### Context

Production binds the stub to `address_v4::any()` and keeps doing so (R3-4: keep the bind address of
the regular GDB server). A test that used the same constructor listened on all IPv4 interfaces
(R2-6, R3-4); R4: a bind to `127.0.0.2:<port>` failed with errno 98 on f9ad.

### Decision

`Debugger(system, port, loopback_only = false)`. Only tests pass `true`, so the test listener is
not reachable from other interfaces. The default and the production call keep `0.0.0.0`.

### Rejected alternatives

- Binding to loopback in production: changes the bind address that R3-4 asks to keep.

### Evidence

R4: the constructor of the repo test binds `127.0.0.1`, a bind to `127.0.0.2:<port>` succeeds 3/3
(f9ad: 3/3 errno 98 with the listener on `0.0.0.0`); `strace` of the test shows only `127.0.0.1`
listener binds; the default constructor still listens on `0.0.0.0`.
Same kind of seam as [0023](0023-cubeb-recovery-clock-and-watchdog-test-seam.md).

## 3. Windows: reparse tag fallback and stack buffer

### Context

`IsSymlink` replaced `boost::filesystem::is_symlink` (`origin/main:src/common/fs/symlink.cpp:53`)
and reads the reparse tag via `GetFileInformationByHandleEx(FileAttributeTagInfo)`. Boost 1.92
(`libs/filesystem/src/operations.cpp:1699-1705`) documents: on FAT/exFAT that request returns
`ERROR_INVALID_PARAMETER` (87), "presumably" because these filesystems do not support reparse
points; `ERROR_NOT_SUPPORTED` (50) is checked "for good measure"; both fall back to the legacy
handle query. Without the fallback R2 reported 87 as an unknown status and the unlink dialog
discarded it (R2-2). Without this fact the fallback looks like dead code.

### Decision

On 87 or 50 only: `GetFileInformationByHandle` for the attributes and, when the reparse bit is
set, `FSCTL_GET_REPARSE_POINT`; the tag is the first `DWORD` of the returned buffer. Any other error
is reported through `ec`. The reparse buffer is a `std::array<BYTE, MAXIMUM_REPARSE_DATA_BUFFER_SIZE>`
(16 KiB) on the stack, and `CloseHandle` runs directly after the last query. Nothing between
`CreateFileW` and `CloseHandle` allocates or throws.

### Rejected alternatives

- `std::vector` buffer: under memory pressure `bad_alloc` leaked the handle (R3: `opens=4 closes=1`).
  Fixed state: `opens=4 closes=4`.
- Reporting 87/50 as an error without the fallback: differs from the replaced Boost call, which
  falls back, and R2 showed the caller then treats the path as unknown. For 50 and for drivers
  not covered by the Boost comment, reparse points are not ruled out.

### Evidence

MinGW binaries under Wine (R4, not native Windows): allocation probe red on f9ad, green on 25a0;
errors 0/87/50/5 close all handles; `fs_symlink` repo test passes normally and with injected 87 and
50 (6/6, 15 assertions each). Not covered: native Windows, FAT/exFAT, hosted Windows CI.

## 4. FFmpeg prefix check compares normalized paths, case-sensitively

### Context

The `find_ffmpeg_component` test asserts that the found library lies under `FFMPEG_DIR`. R3/R4: valid
prefixes with a trailing separator, `//` or `/../` failed with "is not under".

### Decision

`cmake_path(IS_PREFIX FFMPEG_DIR <library> NORMALIZE ...)`. `NORMAL_PATH` collapses duplicate
separators and `.`/`..` segments; it keeps a trailing separator (`/a/b/` stays `/a/b/`), which
`IS_PREFIX` accepts (`/a/b/` is a prefix of `/a/b/lib/x.so`, not of `/a/bc/...`). It does not fold
case and does not resolve symlinks.

### Rejected alternatives

- `REALPATH` on both sides: a valid prefix made of symlinks, like `ffroot` of the R4 matrix, would
  fail: `file(REAL_PATH)` resolves `ffroot/lib/libavcodec.so` to
  `/usr/lib/libavcodec.so.63.24.100` and `IS_PREFIX` gives OFF.

### Evidence

CTest `find_ffmpeg_dir_trailing_separator`. R4 matrix with five valid forms (`plain`, `slash`,
`double`, `dotted`, symlink path with trailing separator): f9ad only `plain` green, 25a0 all five;
negative cases (foreign path in cache) stay red on both.
Limit: only the `FFMPEG_DIR` variable is checked, not `ENV{FFMPEG_DIR}`.
