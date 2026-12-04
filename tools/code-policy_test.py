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

        for violation in ("if (true) [[likely]] {}",
                          "std /* gap */ :: recursive_mutex m;",
                          'Setting<bool> trace{linkage, true, "trace", Category::Debugging};'):
            source.write_text(violation + "\n")
            run(1, *lint)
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

        run(1, *lint, "--pr-title", "Fix build")
        run(1, *lint, "--pr-title", "[cmake, ] Fix build")
        run(1, *lint, "--pr-title", "[cmake]")
        run(0, *lint, "--pr-title", "[cmake, core] Fix host build")
        run(0, *lint, "--pr-title", "[cmake] refactor: CPM")
    print("code-policy: red fixtures rejected, clean and legacy fixtures accepted")


if __name__ == "__main__":
    main()
