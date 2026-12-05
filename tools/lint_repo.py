#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright 2026 Orchid Project
# SPDX-License-Identifier: GPL-3.0-or-later
"""Structural lint for mistakes agents and people have repeated in this repo.

Each rule names the mistake it prevents and the fix, so the message itself is the
instruction. Rules run over C/C++ lines with comments and string literals blanked out, so
a hit is real code and not prose. See MISTAKES.md for the commits behind each rule.

check [--staged]   fail on every rule hit in changed (or all tracked) source files
list PATH...       print every hit in the named files
rules              print the rule table

The rules are structural guards against a regression of a fix that already landed; they do
not try to prove the fix is present, only that its anti-pattern is gone.
"""

import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCOPE = "src/"
EXTS = {".c", ".cc", ".cpp", ".h", ".hpp", ".inc", ".mm"}

_C = r"""(?P<line>//[^\n]*)|(?P<block>/\*.*?\*/)|"(?:\\.|[^"\\\n])*"|(?<![\w'])'(?:\\.|[^'\\\n])*'"""
TOKENS = re.compile(_C, re.S)


def strip(path, text):
    """Blank comments and string literals, keep line structure and offsets."""
    def blank(m):
        return " " if m.group("line") or m.group("block") else m.group(0)
    return TOKENS.sub(blank, text)


def in_scope(path):
    return path.startswith(SCOPE) and os.path.splitext(path)[1] in EXTS


def _line_no(text, offset):
    return text.count("\n", 0, offset) + 1


def _function_body(lines, start):
    """Lines from `start` to the end of the enclosing brace block (heuristic)."""
    depth = 0
    opened = False
    for i in range(start, len(lines)):
        depth += lines[i].count("{") - lines[i].count("}")
        if "{" in lines[i]:
            opened = True
        if opened and depth <= 0:
            return i + 1
    return len(lines)


def rule_read_all_bytes_size(path, code):
    """Trusting ReadAllBytes() as a size check: it allocates the advertised size first, so a
    huge advertised size throws std::length_error before any size comparison runs."""
    for m in re.finditer(r"ReadAllBytes\s*\(\s*\)\s*\.\s*size\s*\(", code):
        yield (_line_no(code, m.start()),
               "ReadAllBytes() allocates before you compare .size(); a damaged advertised size "
               "throws std::length_error first. Read into a fixed buffer with ReadObject and "
               "check the returned byte count.")


def rule_empty_path_join(path, code):
    """Joining a path onto a FindDirectory() result without an .empty() guard: an empty result
    makes the join relative to the working directory, so an unrelated file in the cwd is read."""
    lines = code.split("\n")
    for i, line in enumerate(lines):
        m = re.search(r"\b(\w+)\s*=\s*[^;]*\bFindDirectory\s*\(", line)
        if not m:
            continue
        name = m.group(1)
        end = _function_body(lines, i)
        guarded = False
        for j in range(i + 1, end):
            body = lines[j]
            if re.search(r"\b" + re.escape(name) + r"\.empty\s*\(", body):
                guarded = True
            use = re.search(r"\b" + re.escape(name) + r"\s*/\s*[\w\"]", body)
            if use and not guarded:
                yield (j + 1,
                       f"'{name}' may be an empty FindDirectory() result; joining a path onto it "
                       "reads relative to the working directory. Guard with '!" + name +
                       ".empty() &&' before the join.")
    return


BASE_DIR_ENV = re.compile(r"XDG_[A-Z]+_HOME|\bHOME\b")
_PATH_CONV = r"(?:fs::path|std::filesystem::path)\s*\{?\s*"


def rule_env_path_without_absolute(path, code):
    """Turning a getenv() base directory into a filesystem path without validating it first: an
    empty or relative XDG base directory or HOME resolves data, config and cache against the
    working directory (commit 93c57a1770). Only getenv() of HOME, an XDG_*_HOME name, or a
    variable env name (the resolver passes the name through) is in scope."""
    lines = code.split("\n")
    for i, line in enumerate(lines):
        m = re.search(r"\b(\w+)\s*=\s*(?:std::)?getenv\s*\((.*)\)", line)
        if not m:
            continue
        name, arg = m.group(1), m.group(2)
        if not (BASE_DIR_ENV.search(arg) or ".c_str()" in arg):
            continue
        end = _function_body(lines, i)
        for j in range(i, end):
            if not re.search(_PATH_CONV + re.escape(name) + r"\b", lines[j]):
                continue
            guarded = any(
                re.search(r"is_absolute|\.empty\s*\(|\[\s*0\s*\]|!=\s*'\\0'|==\s*'\\0'",
                          lines[k])
                for k in range(i, j + 1) if re.search(r"\b" + re.escape(name) + r"\b", lines[k]))
            if guarded:
                continue
            yield (j + 1,
                   f"'{name}' from getenv() becomes a filesystem path with no absolute/empty "
                   "guard; an empty or relative value resolves against the working directory. "
                   "Require is_absolute() (XDG_*_HOME) or a nonempty value (HOME) first.")


RULES = [
    ("read_all_bytes_size", rule_read_all_bytes_size),
    ("empty_path_join", rule_empty_path_join),
    ("env_path_without_absolute", rule_env_path_without_absolute),
]


def tracked():
    out = subprocess.run(["git", "-C", ROOT, "ls-files", "--", SCOPE],
                         capture_output=True, text=True, check=True).stdout.split("\n")
    return [p for p in out if p and in_scope(p)]


def changed(staged):
    if staged:
        args = ["git", "-C", ROOT, "diff", "--cached", "--name-only", "--diff-filter=ACMR"]
    else:
        args = ["git", "-C", ROOT, "diff", "--name-only", "--diff-filter=ACMR"]
    out = subprocess.run(args, capture_output=True, text=True, check=True).stdout.split()
    return [p for p in out if in_scope(p)]


def read(path, staged=False):
    if staged:
        return subprocess.run(["git", "-C", ROOT, "show", ":" + path], capture_output=True,
                              text=True, errors="replace", check=True).stdout
    with open(os.path.join(ROOT, path), encoding="utf-8", errors="replace") as f:
        return f.read()


def scan(path, text):
    code = strip(path, text)
    for name, rule in RULES:
        for line, message in rule(path, code):
            yield name, line, message


def check(staged):
    paths = changed(staged) if staged else tracked()
    failed = False
    for path in paths:
        for name, line, message in scan(path, read(path, staged)):
            failed = True
            print(f"{path}:{line}: [{name}] {message}")
    return 1 if failed else 0


def main(argv):
    if not argv:
        print(__doc__)
        return 2
    command = argv[0]
    if command == "check":
        return check("--staged" in argv[1:])
    if command == "list":
        rc = 0
        for path in argv[1:]:
            for name, line, message in scan(path, read(path)):
                rc = 1
                print(f"{path}:{line}: [{name}] {message}")
        return rc
    if command == "rules":
        for name, rule in RULES:
            print(f"{name}: {(rule.__doc__ or '').strip().splitlines()[0]}")
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
