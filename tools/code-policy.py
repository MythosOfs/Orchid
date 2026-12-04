#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright 2026 Orchid Project
# SPDX-License-Identifier: GPL-3.0-or-later

"""Check C++ policies. Use --ratchet to lower grandfathered counts."""

import argparse
from collections import Counter
from pathlib import Path
import re
import subprocess
import sys

import comments

BASELINE = "tools/code-policy-baseline.txt"
CPP = {".cpp", ".cc", ".cxx", ".h", ".hpp", ".inc", ".mm"}
RULES = {
    "branch hint": (
        re.compile(r"\[\[\s*(?:[^,\[\];]+,\s*)*(?:un)?likely\s*(?=[,\]])"),
        "Remove the hint and let profile-guided optimization use measured branch frequencies.",
    ),
    "recursive mutex": (
        re.compile(r"\bstd\s*::\s*recursive_(?:timed_)?mutex\b"),
        "Avoid nested acquisition of the same lock to eliminate recursive lock overhead "
        "(docs/policies/Coding.md).",
    ),
    "enabled debug default": (
        re.compile(
            r"\b(?:Switchable)?Setting\s*<\s*bool\s*(?:,\s*(?:true|false)\s*)?>"
            r"\s+\w+\s*[{(]\s*linkage\s*,(?!\s*false\s*,)[^;]+?"
            r"\bCategory\s*::\s*(?:RendererDebug|DebuggingGraphics|Debugging)\b"
        ),
        "Set the default to false so debugging is opt-in.",
    ),
}
NAMESPACE_WORD = r"(?:\w[\w./#-]*|#[0-9]+)"
FORK_SCAN_NAMESPACE = (
    r"Fork scan (?:#[0-9]+(?: batch [0-9]+)?|after v[0-9]+\.[0-9]+\.[0-9]+)"
)
NAMESPACE = (
    rf"(?:{NAMESPACE_WORD}(?::{NAMESPACE_WORD})*|{FORK_SCAN_NAMESPACE}"
    r"|Boot inputs|Kirby Switch 2 Edition|Port fork fixes|buffer cache)"
)
BRACKET_NAMESPACE = r"[\w./:-]+"
PR_TITLE = re.compile(
    rf"(?:{NAMESPACE}(?:, *{NAMESPACE}){{0,2}}: +"
    rf"|\[{BRACKET_NAMESPACE}(?:, *{BRACKET_NAMESPACE}){{0,2}}\] +)"
    r"[^\x00-\x20][^\x00-\x1f]*"
)


def violations(path, staged):
    code = comments.TOKENS.sub(
        lambda match: re.sub(r"[^\n]", " ", match.group()), comments.read(path, staged)
    )
    return Counter({name: len(pattern.findall(code)) for name, (pattern, _) in RULES.items()})


def check(ratchet, staged):
    tracked = subprocess.check_output(
        ["git", "-C", comments.ROOT, "ls-files", "-z", "--", comments.SCOPE, BASELINE],
        text=True,
    ).split("\0")
    baseline_path = Path(comments.ROOT) / BASELINE
    baseline_present = BASELINE in tracked if staged else baseline_path.is_file()
    allowed = {}
    if baseline_present:
        for line in comments.read(BASELINE, staged).splitlines():
            if line and not line.startswith("#"):
                count, rule, path = line.split("\t")
                allowed[path, rule] = int(count)

    failures = False
    lowered = {}
    for path in tracked:
        if Path(path).suffix not in CPP:
            continue
        if not staged and not (Path(comments.ROOT) / path).is_file():
            continue
        for rule, count in violations(path, staged).items():
            limit = allowed.get((path, rule), 0)
            if count > limit:
                _, advice = RULES[rule]
                print(f"{path}: {count} violations of {rule}, {limit} allowed. {advice}")
                failures = True
            if count and limit:
                lowered[path, rule] = min(count, limit)
    if ratchet and not failures:
        lines = ["# Allowed C++ legacy uses per file. Use tools/code-policy.py --ratchet to lower."]
        lines.extend(f"{count}\t{rule}\t{path}" for (path, rule), count in sorted(lowered.items()))
        baseline_path.write_text("\n".join(lines) + "\n")
    return int(failures)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--ratchet", action="store_true")
    mode.add_argument("--staged", action="store_true", help="check the Git index")
    mode.add_argument("--pr-title", metavar="TITLE")
    args = parser.parse_args()
    if args.pr_title is None:
        return check(args.ratchet, args.staged)
    if not PR_TITLE.fullmatch(args.pr_title):
        print("Start the PR title with a namespace and a description, e.g. 'core: Fix build'.")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
