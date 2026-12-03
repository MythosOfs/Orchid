#!/bin/sh
# Rule: relative links in tracked Markdown files resolve to a tracked file or directory.
# Skipped: openwiki/ (generated), src/android, externals/, and links with a scheme or only a #anchor.
git ls-files -z '*.md' ':!openwiki' ':!src/android' ':!externals' | python3 -c '
import os, re, subprocess, sys
files = [f for f in sys.stdin.buffer.read().decode().split("\0") if f]
tracked = set(subprocess.check_output(["git", "ls-files"], text=True).splitlines())
dirs = {os.path.dirname(f) for f in tracked}
for f in list(dirs):
    while f:
        f = os.path.dirname(f)
        dirs.add(f)
link = re.compile(r"\]\(([^)\s]+)")
bad = 0
for f in files:
    if not os.path.exists(f):
        continue
    fence = False
    for n, line in enumerate(open(f, encoding="utf-8", errors="replace"), 1):
        if line.lstrip().startswith("```"):
            fence = not fence
        if fence:
            continue
        for m in link.finditer(re.sub(r"`[^`]*`", "", line)):
            t = m.group(1).split("#")[0]
            if not t or re.match(r"[a-zA-Z][a-zA-Z0-9+.-]*:", t) or t.startswith("//"):
                continue
            base = "" if t.startswith("/") else os.path.dirname(f)
            p = os.path.normpath(os.path.join(base, t.lstrip("/"))).rstrip("/")
            if p not in tracked and p not in dirs:
                print("markdown-links: %s:%d: broken link %s" % (f, n, m.group(1)), file=sys.stderr)
                bad = 1
sys.exit(bad)
'
