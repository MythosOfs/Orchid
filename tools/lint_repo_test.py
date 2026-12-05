#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright 2026 Orchid Project
# SPDX-License-Identifier: GPL-3.0-or-later
"""Self-check for tools/lint_repo.py: python3 tools/lint_repo_test.py

Each rule is fed the real pre-fix source of the bug it guards and must fire (red); the same
code as it stands now must be clean (green). The pre-fix sources are the blobs the fix landed
on, read straight from git so the fixture cannot drift from the commit MISTAKES.md cites.
"""

import os
import subprocess
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lint_repo as l

ROOT = l.ROOT

FIXTURES = [
    ("read_all_bytes_size", "a2377c53c7", "src/core/hle/service/set/system_settings_server.cpp"),
    ("empty_path_join", "298413c009", "src/core/file_sys/nup_writer.cpp"),
    ("env_path_without_absolute", "93c57a1770", "src/common/fs/path_util.cpp"),
]


def blob(commit, path):
    return subprocess.run(["git", "-C", ROOT, "show", f"{commit}^:{path}"],
                          capture_output=True, text=True, check=True).stdout


def rules_hit(path, text):
    return {name for name, _, _ in l.scan(path, text)}


def main():
    for name, commit, path in FIXTURES:
        old = blob(commit, path)
        hit = rules_hit(path, old)
        assert name in hit, f"{name} did not fire on the pre-fix {path} at {commit}^ (hit {hit})"
        now = subprocess.run(["git", "-C", ROOT, "show", f"HEAD:{path}"],
                             capture_output=True, text=True, check=True).stdout
        left = rules_hit(path, now)
        assert name not in left, f"{name} still fires on the fixed {path} at HEAD ({left})"
        print(f"{name}: red on {commit}^, green on HEAD ({path})")
    print("lint_repo_test ok")


if __name__ == "__main__":
    main()
