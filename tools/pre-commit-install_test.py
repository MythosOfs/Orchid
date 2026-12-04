#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright 2026 Orchid Project
# SPDX-License-Identifier: GPL-3.0-or-later

from pathlib import Path
import os
import signal
import subprocess
import tempfile


root = Path(__file__).resolve().parents[1]
module = root / "CMakeModules/InstallPreCommitHook.cmake"
stock = root / "hooks/pre-commit"
failures = []


def git(cwd, *args):
    subprocess.run(["git", *args], cwd=cwd, check=True, capture_output=True)


def commit(repo):
    git(repo, "add", ".")
    git(repo, "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "init", "--no-verify")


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
        failures.append(f"{case}: {path} holds {got!r:.80}, expected {content!r:.80}")


with tempfile.TemporaryDirectory(prefix="orchid-hook-install-") as tmp:
    directory = Path(tmp)

    missing = checkout(directory, "missing")
    install(missing)
    stub = (missing / ".git/hooks/pre-commit").read_text()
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
    commit(main)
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
        failures.append("hook symlinked to the tracked hook: the link was replaced")

    shared = checkout(directory, "shared")
    commit(shared)
    git(shared, "config", "core.hooksPath", str(shared / "hooks"))
    git(shared, "worktree", "add", "-q", directory / "shared-wt")
    install(directory / "shared-wt")
    expect(shared / "hooks/pre-commit", stock.read_text(),
           "absolute core.hooksPath on the main checkout's tracked hooks, configured from a linked worktree")

    pointed = checkout(directory, "pointed")
    commit(pointed)
    (pointed / ".git/hooks/pre-commit").symlink_to(pointed / "hooks/pre-commit")
    git(pointed, "worktree", "add", "-q", directory / "pointed-wt")
    install(directory / "pointed-wt")
    expect(pointed / "hooks/pre-commit", stock.read_text(),
           "absolute symlink on the main checkout's tracked hook, configured from a linked worktree")

    looped = checkout(directory, "looped")
    (looped / "hooks/pre-commit").write_text(stub)
    (looped / "hooks/pre-commit").chmod(0o755)
    git(looped, "config", "core.hooksPath", "hooks")
    git(looped, "add", ".")
    looping = subprocess.Popen(["git", "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "loop"],
                               cwd=looped, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, start_new_session=True)
    try:
        if looping.wait(timeout=5) == 0:
            failures.append("stub installed as the tracked hook: commit succeeded instead of failing")
    except subprocess.TimeoutExpired:
        os.killpg(looping.pid, signal.SIGKILL)
        looping.wait()
        failures.append("stub installed as the tracked hook: commit hangs (the stub execs itself)")

    plain = directory / "plain"
    (plain / "hooks").mkdir(parents=True)
    (plain / "hooks/pre-commit").write_text(stock.read_text())
    install(plain)
    expect(plain / ".git/hooks/pre-commit", None, "source tree outside git")

if failures:
    raise SystemExit("\n".join(failures))
