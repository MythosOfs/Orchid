---
type: workflow
title: Build, PGO and release
description: Profile-guided builds and release verification.
tags: [orchid, development]
verified:
  - by: openwiki/0.9.0
    at: 2026-12-04T06:49:38.659Z
sources:
  - id: openwiki-source-1b3b02a24e2ae5673ef8671c
    resource: repo://.github/workflows/release-binaries.yml
  - id: openwiki-source-d44494ef3e497fea81240ef8
    resource: repo://CMakeLists.txt
  - id: openwiki-source-dcfeb5a3cc6eff6fc88eabf5
    resource: repo://docs/agents/emulator-tests.md
generated: { by: "codex", at: "2026-12-04T06:49:38.659Z" }
---

# Build, PGO and release

## Offline shader tools

CMake enables the offline Maxwell disassembler, IR dumper and SPIR-V translator with `-DENABLE_DEBUG_TOOLS=ON`. The option defaults to off. See [the CMake targets](../../CMakeLists.txt#L727) and [their roles](harness-and-tools.md).

## Release configuration and PGO

The existing release-binaries workflow is manually dispatched and exposes a publication toggle. Its PGO jobs verify that the tracked orchid.profdata is nonempty. Linux PGO uses a matching LLVM compiler and LLD and passes the profile to both C and C++ compilation. The non-PGO Linux branch retains Release optimization and chooses mold for linking. [`release-binaries.yml`](../../.github/workflows/release-binaries.yml#L7) [`release-binaries.yml`](../../.github/workflows/release-binaries.yml#L297) [`release-binaries.yml`](../../.github/workflows/release-binaries.yml#L429)

The release workflow consumes the checked-in PGO profile through `-fprofile-use`. Linux PGO downloads the LLVM release selected by `PGO_LLVM_VERSION`. Windows/MinGW installs unversioned MSYS2 Clang and LLD packages and selects `clang` and `clang++` from that toolchain. [`release-binaries.yml`](../../.github/workflows/release-binaries.yml#L18) [`release-binaries.yml`](../../.github/workflows/release-binaries.yml#L282) [MSYS2 packages](../../.github/workflows/release-binaries.yml#L345) [`release-binaries.yml`](../../.github/workflows/release-binaries.yml#L495) [GitHub-hosted builds](../../docs/Build.md#github-hosted-builds)

## Verification before packaging

The release gate is a gameplay check performed before release builds. It exercises registered routes against a selected binary and produces a contact sheet and per-game status. Rendering judgments and reported regressions still require inspection. [Gameplay gate](../../docs/agents/emulator-tests.md#gameplay-gate-only-before-a-release)

## Related pages

[Orchid harness and development tools](../development/harness-and-tools.md) · [Qt and SDL frontends](../architecture/frontends.md)
