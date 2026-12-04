#!/usr/bin/env python3
# SPDX-FileCopyrightText: Copyright 2026 Orchid Project
# SPDX-License-Identifier: GPL-3.0-or-later

"""Check C++ policies. Use --ratchet to lower grandfathered counts."""

import argparse
from collections import Counter
from pathlib import Path
import re
import sys

import comments

BASELINE = Path(comments.ROOT) / "tools/code-policy-baseline.txt"
CPP = {".cpp", ".cc", ".h", ".hpp", ".inc", ".mm"}
RULES = {
    "branch hint": re.compile(r"\[\[\s*(?:[^,\[\];]+,\s*)*(?:un)?likely\s*(?=[,\]])"),
    "recursive mutex": re.compile(r"\bstd\s*::\s*recursive_mutex\b"),
    "enabled debug default": re.compile(
        r"\b(?:Switchable)?Setting\s*<\s*bool\s*(?:,\s*(?:true|false)\s*)?>"
        r"\s+\w+\s*\{\s*linkage\s*,(?!\s*false\s*,)[^;]+?"
        r"\bCategory\s*::\s*(?:RendererDebug|DebuggingGraphics|Debugging)\b"
    ),
}
NAMESPACE = r"[\w./:-]+"
PR_TITLE = re.compile(rf"\[{NAMESPACE}(?:, *{NAMESPACE}){{0,2}}\] +[^\x00-\x20][^\x00-\x1f]*")


def violations(path):
    code = comments.TOKENS.sub(
        lambda match: re.sub(r"[^\n]", " ", match.group()), comments.read(path)
    )
    return Counter({name: len(pattern.findall(code)) for name, pattern in RULES.items()})


def check(ratchet):
    allowed = {}
    if BASELINE.is_file():
        for line in BASELINE.read_text().splitlines():
            if line and not line.startswith("#"):
                count, rule, path = line.split("\t")
                allowed[path, rule] = int(count)

    failures = False
    lowered = {}
    for path in comments.tracked():
        if Path(path).suffix not in CPP:
            continue
        for rule, count in violations(path).items():
            limit = allowed.get((path, rule), 0)
            if count > limit:
                print(f"{path}: {count} violations of {rule}, {limit} allowed")
                failures = True
            if count and limit:
                lowered[path, rule] = min(count, limit)
    if ratchet and not failures:
        lines = ["# Allowed C++ legacy uses per file. Use tools/code-policy.py --ratchet to lower."]
        lines.extend(f"{count}\t{rule}\t{path}" for (path, rule), count in sorted(lowered.items()))
        BASELINE.write_text("\n".join(lines) + "\n")
    return int(failures)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--ratchet", action="store_true")
    mode.add_argument("--pr-title", metavar="TITLE")
    args = parser.parse_args()
    if args.pr_title is None:
        return check(args.ratchet)
    if not PR_TITLE.fullmatch(args.pr_title):
        print("PR title must start with one to three namespaces in brackets and a description.")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
