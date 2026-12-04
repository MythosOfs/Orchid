#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright 2026 Orchid Project
# SPDX-License-Identifier: GPL-3.0-or-later

import os
from pathlib import Path
import subprocess
import tempfile


root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(prefix="orchid-build-local-") as tmp:
    directory = Path(tmp)
    bindir = directory / "bin"
    bindir.mkdir()
    for tool in ("cmake", "ninja", "ccache"):
        executable = bindir / tool
        executable.write_text('#!/bin/sh\nprintf "%s\\n" "$0 $*" >> "$CALLS"\n')
        executable.chmod(0o755)
    cache = directory / "CMakeCache.txt"
    calls = directory / "calls"
    env = dict(os.environ, PATH=f"{bindir}:{os.environ['PATH']}", CALLS=str(calls),
               ORCHID_BUILD_DIR=tmp, CMAKE_BUILD_PARALLEL_LEVEL="1")

    cache.write_text(f"CMAKE_HOME_DIRECTORY:INTERNAL={directory}\n")
    foreign = subprocess.run([root / "tools/build-local.sh"], env=env, capture_output=True, text=True)
    if foreign.returncode != 1 or "Choose a separate ORCHID_BUILD_DIR" not in foreign.stderr or calls.exists():
        raise SystemExit(f"Foreign cache should be rejected before invoking CMake. Got {foreign}")

    alias = directory / "source alias"
    alias.symlink_to(root, target_is_directory=True)
    cache.write_text(f"CMAKE_HOME_DIRECTORY:INTERNAL={alias}\n")
    subprocess.run([root / "tools/build-local.sh"], env=env, check=True, capture_output=True)
    if calls.read_text().splitlines() != [f"{bindir}/cmake --build {directory} --target yuzu --parallel 1"]:
        raise SystemExit(f"Own cache should be reused. Got {calls.read_text()}")

print("build-local: foreign cache rejected, own cache reused")
