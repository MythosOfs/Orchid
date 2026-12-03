#!/bin/sh
# Rule: every file in tools/ has a caller elsewhere in the tracked tree (CMake, CI, hooks, docs, other tools).
# A file counts as called when its basename (or, for a file in a tool directory such as
# tools/maxwell-ir/, the directory path) appears in another tracked file. Not checked:
# tools/README.md, tools/checks, tools/cpm (third-party, own README) and *_test.* files.
# ALLOW: tools that nothing else calls on purpose. The two Android helpers lost their only caller
# (.forgejo) and go away with the Android removal; cpm-fetch-all.sh belongs to the dependency audit.
ALLOW="tools/stale-translations.sh tools/unused-strings.sh tools/cpm-fetch-all.sh"
tools=$(git ls-files tools ':!tools/README.md' ':!tools/checks' ':!tools/cpm' ':!tools/*_test.*')
names=$(mktemp)
hits=$(mktemp)
trap 'rm -f "$names" "$hits"' EXIT
for f in $tools; do
    basename "$f"
    case "$f" in tools/*/*) echo "$f" | cut -d/ -f1-2 ;; esac
done | sort -u > "$names"
git grep -I -o -F -f "$names" -- . ':!tools/README.md' ':!tools/checks' ':!openwiki' ':!dist/languages' \
    ':!src/android' ':!.github/fork-scan-skip' | sort -u > "$hits"
fail=0
for f in $tools; do
    case " $ALLOW " in *" $f "*) continue ;; esac
    base=$(basename "$f")
    dir=$(echo "$f" | cut -d/ -f1-2)
    called=$(awk -F: -v f="$f" -v b="$base" -v d="$dir" '
        { path = $1; sub(/^[^:]*:/, ""); hit = $0
          if (path == f) next
          if (hit == b && b != "main.cpp" && b != "CMakeLists.txt" && b != ".gitignore") { print 1; exit }
          if (f ~ "^tools/[^/]+/" && hit == d && index(path, d "/") != 1) { print 1; exit } }' "$hits")
    if [ -z "$called" ]; then
        echo "tools-have-callers: $f has no caller outside tools/README.md; delete it or call it" >&2
        fail=1
    fi
done
exit $fail
