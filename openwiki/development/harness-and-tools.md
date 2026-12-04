---
type: workflow
title: Orchid harness and development tools
description: Private-display MCP contract, test evidence and repository utilities.
tags: [orchid, development]
verified:
  - by: openwiki/0.9.0
    at: 2026-12-04T06:49:38.659Z
sources:
  - id: openwiki-source-8037e2358a2c4f9b2c722a11
    resource: repo://AGENTS.md
  - id: openwiki-source-dcfeb5a3cc6eff6fc88eabf5
    resource: repo://docs/agents/emulator-tests.md
  - id: openwiki-source-3e4be3ba3cb1c320fd084347
    resource: repo://src/tests/expect.cpp
  - id: openwiki-source-6beb56f71e8be126fb014149
    resource: repo://tools/README.md
generated: { by: "codex", at: "2026-12-04T06:49:38.659Z" }
---

# Orchid harness and development tools

## Choose the verification path

Production and test changes require the external mutation runner before push. [Mutation gate](../../AGENTS.md#L9)

CMake enables the offline Maxwell disassembler, IR dumper and SPIR-V translator with `-DENABLE_DEBUG_TOOLS=ON`. The option defaults to off. [CMake targets](../../CMakeLists.txt#L727).

## Orchid MCP session contract

The harness is external to the emulator tree. The checked-in contract requires a private display and virtual input for automated runs. A test brief identifies the build, settings, route and snapshot. Pass the build under test as bin, and boot the route's recorded snapshot before route_play. Screen checkpoints make route playback wait for the expected UI state through varying load times. [Private display and virtual input](../../AGENTS.md#L11) [Harness contract](../../docs/agents/emulator-tests.md#harness-facts-every-test-brief-relies-on-orchid-mcp)

Use health to distinguish a stall, device loss or exit from a live session. The summary compares current errors against a baseline for the game and route, and frame CSVs report per-guest-frame timings. Use stop to collect the final evidence and end the session. For longer operations, job_status queries the job returned by operations such as gate_start or benchmark_start. [Harness results](../../docs/agents/emulator-tests.md#L38)

The gameplay gate replays registered routes to produce per-game results and a contact sheet. Inspect the images and new errors before accepting the gate as a baseline. [Gameplay gate](../../docs/agents/emulator-tests.md#gameplay-gate-only-before-a-release)

## Related pages

[Qt and SDL frontends](../architecture/frontends.md) · [Build, PGO and release](../development/build-and-test.md)
