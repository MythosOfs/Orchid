#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright 2026 Orchid Project
# SPDX-License-Identifier: GPL-3.0-or-later

from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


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
            ": Fix build",
            "core : Fix build",
            "core: ",
            "core:Fix build",
            "core:\nFix build",
            "cmake, core, ui, nx2: Fix build",
            "[cmake, ] Fix build",
            "[cmake]",
            "[cmake, core, ui, nx2] Fix build",
        ):
            run(1, str(agent_check), "--pr-title", title)
        for title in (
            "core: Fix build",
            "tools/nx2: Fix cache_bench",
            "nx2:vi2: Pace buffer releases",
            "New design: Keep window sizes",
            "qt_common, lichii: Share translations",
            "cmake, core, ui: Fix host build",
            "[cmake, core] Fix host build",
            "[cmake, core, ui] Fix host build",
            "[cmake] refactor: CPM",
        ):
            run(0, str(agent_check), "--pr-title", title)

        legacy_title = "Cap room ENet datagrams at 1200 bytes"
        run(0, str(agent_check), "--pr-title", legacy_title, "--pr-number", "2850")
        run(1, str(agent_check), "--pr-title", legacy_title, "--pr-number", "2901")
        run(1, str(agent_check), "--pr-title", legacy_title + "!", "--pr-number", "2850")
        run(1, str(agent_check), "--pr-title", legacy_title)
        print("code-policy: grandfathering requires the original PR number and unchanged title")
    print("code-policy: malformed PR titles exit 1, valid titles exit 0")
    print("code-policy: clean and legacy C++ fixtures exit 0")


if __name__ == "__main__":
    main()
