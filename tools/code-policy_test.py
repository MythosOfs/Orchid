#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright 2026 Orchid Project
# SPDX-License-Identifier: GPL-3.0-or-later

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


# Snapshot from gh pr list --repo MythosOfs/Orchid --state all -L 300.
# Each row contains the PR number, expected status and original title.
ORCHID_PR_TITLES = (
    (1, 0, "core: detect Switch 2 titles launched from containers"),
    (24, 0, "vulkan: preserve GPU crash diagnostics after timeline wait device loss"),
    (25, 0, "kernel: reject wrapping 64-bit address arbiter reads"),
    (29, 0, "qt: restore frame generation toggle"),
    (32, 0, "buffer cache: size native compute buffers from mappings"),
    (33, 0, "video_core: bound live texture descriptor reads"),
    (35, 0, "ci: include AV1 decoding in Windows PGO builds"),
    (37, 0, "common: saturate non-Windows event wait deadlines"),
    (41, 0, "tests: compare workaround counts using size_t"),
    (42, 0, "shader_recompiler: lower dual carry inputs in the primary path"),
    (46, 0, "shader: lower wrapped constant-buffer high shifts"),
    (49, 0, "tests: cover nested returns during demote reordering"),
    (50, 0, "ui: clarify Ocarina 30 FPS preset patch support"),
    (51, 0, "tests: make wide multiply reference portable to MSVC"),
    (54, 1, "Add opt-in unmapped device read attribution"),
    (56, 0, "tests: cover two-source F2IP lowering"),
    (60, 0, "vulkan: diagnose failed image allocations"),
    (65, 0, "video: add opt-in bounded host stall diagnostics"),
    (66, 1, "Fix readback across separate cached buffers"),
    (68, 0, "shader: support UP0-guarded uniform right shift"),
    (70, 0, "shader: allow constant-buffer input in two-carry add"),
    (73, 0, "shader: lower captured uniform LEA carry pair"),
    (74, 0, "shader: preserve uniform carry state for captured UIADD3 pair"),
    (105, 0, "vulkan: expand dynamic shuffle on AMD graphics stages"),
    (108, 1, "android"),
    (120, 0, "loader: show embedded NUP add-ons in both UI views"),
    (121, 0, "audio: forward six-channel sysmix PCM to the host sink"),
    (142, 0, "loader: resolve consolidated program1 loose dumps"),
    (146, 0, "buffer_cache: release multi-range buffers that are no longer bound"),
    (148, 1, "Fix Switch 2 Edition launches from loose folders and NUP archives"),
    (157, 0, "common/fs: use \"orchid\" user directories, keep existing \"eden\" ones"),
    (158, 0, "Windows: start from folders with non-ASCII characters, open host files read-only until written"),
    (159, 0, "texture_cache: more room under the driver budget for Wonder, collect at once when memory runs out"),
    (160, 0, "hid: vibration queries never fail for a bad handle; no reconnect loop for fallback controllers; rumble rate limit"),
    (161, 0, "Fork scan after v0.10.0: seven ports, skip list, credits"),
    (169, 0, "Kirby Switch 2 Edition: skip fog paths of one shader on NVIDIA/Vulkan (#164)"),
    (172, 0, "hid: stop the endless controller reconnect when Star Fox resets its style set (#55)"),
    (179, 0, "Kirby Switch 2 Edition: restore fog on NVIDIA Turing and newer"),
    (180, 0, "game_settings, game_presets: keep Normal CPU clock for Donkey Kong Bananza and Star Fox"),
    (182, 0, "buffer_cache: reuse storage bindings while GPU mappings are stable"),
    (184, 0, "core: give a stopped game's guest RAM back to the host"),
    (185, 0, "Fork scan #170: XDG paths, loose-NUP RomFS dump, parser and key hardening (replaces #196), time zone, rescale guard and further ports"),
    (186, 0, "filesystem: reject a missing rename source before the cross-directory move"),
    (193, 1, "Ban code comments in src/ with a ratchet; move nx2 decisions into ADRs"),
    (194, 0, "video_core, nx2: native HDR output (HDR10/scRGB, Off/Auto/On)"),
    (195, 0, "Yoshi: keep reactive flushing on so saves load (#181)"),
    (196, 0, "Fork scan #170 batch 2: harden cheat, keys, tz, NPDM and NCZBLOCK parsing"),
    (197, 0, "Fork scan #141 batch 2: portable IPSwitch \\e escape"),
    (199, 0, "Fork scan #175: GPU front ring wait, Vulkan device enumeration, Tab binding"),
    (200, 0, "Fork scan #149: header key diagnostics, settings dialog fit, GameCube adapter libusb exit"),
    (202, 0, "Port fork fixes: utilities, settings, kernel shutdown, host memory, sampler, present, profile/input, container parsing"),
    (203, 0, "Yoshi: all nine fixed-resolution patch variants as a built-in add-on"),
    (204, 1, "Port shader compiler and NX2 HLE correctness fixes"),
    (205, 0, "ampere: end geometry exit envelope capture at the handler EXIT (Kirby Air Riders HUD, #111)"),
    (206, 0, "Boot inputs: port the NUP program selection, update control and rescan fixes"),
    (207, 0, "vulkan: retire dropped builds and prioritize pipelines on first use"),
    (208, 0, "nx2: identify Switch 2 commands from the SDK and reply like the console (#187, #188)"),
    (209, 1, "Port texture lifetime, layout/clear and guest memory span fork fixes"),
    (210, 0, "nx2: GPU session jobs need no GPU-order wait; drop the write-only semaphore page table (#189, #191)"),
    (211, 0, "core_timing: keep the Switch 2 guest counter at 31.25 MHz under CPU Boost/Overclock"),
    (212, 0, "Pokopia: drop the per-title full buffer download policy (#190, part 1)"),
    (213, 1, "Port presentation, audio and texture upload fork fixes"),
    (217, 0, "docs: route community ideas to GitHub Discussions"),
)


def run(expected, *command):
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode != expected:
        raise SystemExit(f"{command}: expected exit {expected}, got {result.returncode}\n"
                         f"{result.stdout}{result.stderr}")
    return (result.stdout + result.stderr).strip()


def main():
    tools = Path(__file__).resolve().parent
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        run(0, "git", "init", "-q", temporary)
        (root / "tools").mkdir()
        for name in ("code-policy.py", "comments.py"):
            shutil.copyfile(tools / name, root / "tools" / name)
        lint = (sys.executable, "-B", str(root / "tools/code-policy.py"))
        baseline = root / "tools/code-policy-baseline.txt"
        (root / "src").mkdir()
        source = root / "src/test.cpp"
        source.touch()
        run(0, "git", "-C", temporary, "add", "src")
        run(0, *lint)

        for rule, advice, violation in (
            ("branch hint", "profile-guided optimization", "if (true) [[likely]] {}"),
            ("recursive mutex", "recursive lock overhead", "std /* gap */ :: recursive_mutex m;"),
            ("recursive mutex", "recursive lock overhead", "std::recursive_timed_mutex m;"),
            ("enabled debug default", "Set the default to false",
             'Setting<bool> trace{linkage, true, "trace", Category::Debugging};'),
            ("enabled debug default", "Set the default to false",
             'SwitchableSetting<bool> trace(linkage, true, "trace", Category::RendererDebug);'),
        ):
            source.write_text(violation + "\n")
            diagnostic = run(1, *lint)
            if rule not in diagnostic or advice not in diagnostic:
                raise SystemExit(f"Expected {rule} diagnostic with advice, got {diagnostic}")
            print(f"code-policy: exit 1, {diagnostic}")
            run(1, *lint, "--ratchet")

        baseline.write_text("1\tbranch hint\tsrc/test.cpp\n")
        source.write_text("if (true) [[unlikely]] {}\n")
        run(0, *lint)
        source.write_text(
            'Setting<bool> trace{linkage, false, "trace", Category::Debugging};\n'
            'auto text = R"([[unlikely]] std::recursive_mutex)"; // std::recursive_mutex\n'
        )
        run(0, *lint, "--ratchet")
        source.write_text("if (true) [[unlikely]] {}\n")
        run(1, *lint)

        source.write_text("")
        alternate = root / "src/policy.cxx"
        alternate.write_text("std::recursive_mutex m;\n")
        add = ("git", "-C", temporary, "add", "src")
        run(0, *add)
        diagnostic = run(1, *lint)
        if "src/policy.cxx: 1 violations of recursive mutex" not in diagnostic:
            raise SystemExit(diagnostic)
        print(f"code-policy: exit 1, {diagnostic}")

        hook = root / "pre-commit"
        shutil.copyfile(tools.parent / "hooks/pre-commit", hook)
        (root / "tools/checks").mkdir()
        shutil.copyfile(tools / "checks/code-policy.sh", root / "tools/checks/code-policy.sh")
        (root / "tools/comment-baseline.txt").touch()
        staged_hook = ("git", "-C", temporary, "-c", f"core.hooksPath={root}", "hook", "run", "pre-commit")
        hook.chmod(0o755)
        alternate.write_text("")
        run(0, *lint)
        diagnostic = run(1, *staged_hook)
        if "src/policy.cxx: 1 violations of recursive mutex" not in diagnostic:
            raise SystemExit(diagnostic)
        run(0, *add)
        alternate.write_text("std::recursive_timed_mutex m;\n")
        run(0, *staged_hook)
        print("code-policy: pre-commit rejects the staged violation and accepts an unstaged one")

        alternate.write_text("")
        source.write_text("\tint value;\n")
        agent_check = root / "tools/check-agent.sh"
        shutil.copy2(tools / agent_check.name, agent_check)
        diagnostic = run(2, str(agent_check))
        if "tab in indent" not in diagnostic:
            raise SystemExit(diagnostic)
        run(0, *add)
        diagnostic = run(1, *staged_hook)
        if "tab in indent" not in diagnostic or (
            "git -c core.whitespace=tab-in-indent,trailing-space diff --cached --check" not in diagnostic
        ):
            raise SystemExit(diagnostic)
        run(1, "git", "-C", temporary, "config", "--local", "--get", "core.whitespace")
        source.write_text("    int value;\n")
        run(0, *add)
        run(0, *staged_hook)
        print("code-policy: local and staged checks reject tab indentation without changing Git config")

        for title in (
            "Fix build",
            "Fix the crash: in Kirby",
            "Fork scan #oops: Port GPU queue fixes",
            ": Fix build",
            "core : Fix build",
            "core: ",
            "core:Fix build",
            "core:\nFix build",
            "cmake, core, ui, nx2: Fix build",
            "[cmake, ] Fix build",
            "[cmake]",
            "[cmake, core, ui, nx2] Fix build",
            "[#1] Fix build",
        ):
            run(1, str(agent_check), "--pr-title", title)
        for title in (
            "core: Fix build",
            "tools/nx2: Fix cache_bench",
            "nx2:vi2: Pace buffer releases",
            "Fork scan #175: Port GPU queue fixes",
            "qt_common, lichii: Share translations",
            "cmake, core, ui: Fix host build",
            "[cmake, core] Fix host build",
            "[cmake, core, ui] Fix host build",
            "[cmake] refactor: CPM",
        ):
            run(0, str(agent_check), "--pr-title", title)

        for number, expected, title in ORCHID_PR_TITLES:
            try:
                run(expected, str(agent_check), f"--pr-title={title}")
            except SystemExit as error:
                raise SystemExit(f"MythosOfs/Orchid PR #{number}: {error}") from error
        print(f"code-policy: checked {len(ORCHID_PR_TITLES)} MythosOfs/Orchid PR titles")
    print("code-policy: malformed PR titles exit 1, valid titles exit 0")
    print("code-policy: clean and legacy C++ fixtures exit 0")


if __name__ == "__main__":
    main()
