#!/bin/sh
# Rule R1: every EDEN_*/ORCHID_* environment switch read in src/ has a row in docs/EnvSwitches.md,
# and every row names a switch src/ still reads. Names are taken from string literals, so
# switches read through wrappers (tuned(), EnvSeconds(), _wgetenv, name tables) count too.
registry=docs/EnvSwitches.md
used=$(mktemp)
listed=$(mktemp)
trap 'for f in "$used" "$listed"; do [ ! -e "$f" ] || rm -- "$f"; done' EXIT
git grep -h -o -E 'L?"(EDEN|ORCHID)_[A-Z0-9_]+' -- src | sed -E 's/^L?"//' | sort -u > "$used"
sed -n 's/^| `\([A-Z0-9_]*\)`.*/\1/p' "$registry" | sort -u > "$listed"
missing=$(comm -23 "$used" "$listed")
stale=$(comm -13 "$used" "$listed")
if [ -n "$missing" ] || [ -n "$stale" ]; then
    [ -n "$missing" ] && echo "env-switches-registered: read in src/ but missing from $registry:" $missing >&2
    [ -n "$stale" ] && echo "env-switches-registered: listed in $registry but no longer read in src/:" $stale >&2
    exit 1
fi
