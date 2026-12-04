#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright 2026 Orchid Project
# SPDX-License-Identifier: GPL-3.0-or-later

from pathlib import Path
import subprocess
import tempfile


root = Path(__file__).resolve().parents[1]
module = root / "CMakeModules/InstallPreCommitHook.cmake"
stock = root / "hooks/pre-commit"
stub = '#!/bin/sh\nexec "$(git rev-parse --show-toplevel)/hooks/pre-commit" "$@"\n'


def git(cwd, *args):
    subprocess.run(["git", *args], cwd=cwd, check=True, capture_output=True)


def install(checkout):
    subprocess.run(["cmake", f"-DHOOK_SOURCE_DIR={checkout}", "-P", module], check=True,
                   capture_output=True)


def checkout(directory, name):
    repo = directory / name
    (repo / "hooks").mkdir(parents=True)
    (repo / "hooks/pre-commit").write_text(stock.read_text())
    git(repo, "init", "-q")
    return repo


def expect(path, content, case):
    got = path.read_text() if path.exists() else None
    if got != content:
        raise SystemExit(f"{case}: {path} holds {got!r}, expected {content!r}")


with tempfile.TemporaryDirectory(prefix="orchid-hook-install-") as tmp:
    directory = Path(tmp)

    missing = checkout(directory, "missing")
    install(missing)
    expect(missing / ".git/hooks/pre-commit", stub, "missing hook")

    copied = checkout(directory, "copied")
    (copied / ".git/hooks/pre-commit").write_text(stock.read_text())
    install(copied)
    expect(copied / ".git/hooks/pre-commit", stub, "copied stock hook")

    custom = checkout(directory, "custom")
    (custom / ".git/hooks/pre-commit").write_text("#!/bin/sh\nexit 0\n")
    install(custom)
    expect(custom / ".git/hooks/pre-commit", "#!/bin/sh\nexit 0\n", "custom hook")

    main = checkout(directory, "main")
    git(main, "add", ".")
    git(main, "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "init")
    (main / ".git/hooks/pre-commit").write_text(stock.read_text())
    linked = directory / "linked"
    git(main, "worktree", "add", "-q", linked)
    install(linked)
    expect(main / ".git/hooks/pre-commit", stub, "copied stock hook seen from a linked worktree")

    subdir = custom / "sub"
    (subdir / "hooks").mkdir(parents=True)
    (subdir / "hooks/pre-commit").write_text(stock.read_text())
    (custom / ".git/hooks/pre-commit").unlink()
    install(subdir)
    expect(custom / ".git/hooks/pre-commit", None, "source tree nested in another repository")

    hooks_path = checkout(directory, "hooks-path")
    git(hooks_path, "config", "core.hooksPath", "hooks")
    install(hooks_path)
    expect(hooks_path / "hooks/pre-commit", stock.read_text(), "core.hooksPath on the tracked hooks")

    linked_hook = checkout(directory, "linked-hook")
    (linked_hook / ".git/hooks/pre-commit").symlink_to("../../hooks/pre-commit")
    install(linked_hook)
    expect(linked_hook / "hooks/pre-commit", stock.read_text(), "hook symlinked to the tracked hook")
    if not (linked_hook / ".git/hooks/pre-commit").is_symlink():
        raise SystemExit("hook symlinked to the tracked hook: the link was replaced")

    plain = directory / "plain"
    (plain / "hooks").mkdir(parents=True)
    (plain / "hooks/pre-commit").write_text(stock.read_text())
    install(plain)
    expect(plain / ".git/hooks/pre-commit", None, "source tree outside git")
