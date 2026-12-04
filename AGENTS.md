# Orchid repository instructions

Commit and push requested changes to `origin/main` when the required checks pass and the task permits it. Fetch and integrate the latest main before pushing. Limit commits to the task, preserve others' work and report branch protection or permission failures.

Run `./tools/check-agent.sh` for local repository checks. Keep non-obvious decisions and reverse-engineered facts in the matching [ADR](docs/adr/).

Use `./tools/build-local.sh` for incremental development. See [Build.md](docs/Build.md) for shared dependencies and debug/performance configurations. Keep Release/PGO flags and packaging targets unless the task changes them. Compare hosted runner timings and cache statistics for CI performance claims. Let active release runs finish before applying build optimizations.

For C++ symbols and call sites, use clangd after `orchid-lsp-setup`. Build and test structural rewrites.

Production and test changes require a passing `orchid-agent-test` run before push. Use its help to select the build directory, Catch2 filter, diff base and relevant production lines. If the automatic pick misses exercised code, target the relevant lines explicitly. Add coverage or demonstrate equivalence for surviving mutants. Report the checked files and line budget. Keep mutation builds private and serialize access to each Ninja build directory.

Read [ExpectTests.md](docs/ExpectTests.md) for golden tests. Explain intentional reference changes in the commit. If a review repeats a class of findings, turn earlier cases into fixtures, add an independent oracle and a parity check, prove each case fails before its fix, and record its origin and the evidence for each behavior change.

## Emulator tests on the RDNA4 test host

Before any run or test brief, read [emulator-tests.md](docs/agents/emulator-tests.md). Use `agent-run` with private display and virtual input. Keep runs short and stop the emulator afterwards. The maintainer tests the final build before release. Using the active desktop requires permission for the individual run.

Every emulator run goes to a Codex test subagent (`gpt-6.2-sol`, effort `medium`) via T3's `delegate_task`. If unavailable, report it and obtain the maintainer's go-ahead before running yourself. Give each experiment its build, game, snapshot, settings, steps, wait condition and evidence format. The main agent verifies decisive screenshots and logs and makes the decision.

Prefer the idle laptop for compilation, with one full build per host. Use the test host when the laptop is busy. Copy finished builds to the test host and check dependencies with `ldd`.

Use [housekeeping.md](docs/agents/housekeeping.md) for disk checks at task start and end and before creating worktrees, and for shortcuts and cleanup.

<!-- OPENWIKI:START -->

## OpenWiki

Use OpenWiki when requested or to resolve a concrete architecture question. Retrieve just the relevant pages with the OpenWiki tools or [quickstart.md](openwiki/quickstart.md). Source and tests are authoritative. Refresh generated pages through the documented update process.

<!-- OPENWIKI:END -->
