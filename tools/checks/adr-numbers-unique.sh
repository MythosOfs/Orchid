#!/bin/sh
# Rule: every ADR number in docs/adr is used by exactly one file.
dup=$(git ls-files docs/adr | sed -n 's|^docs/adr/\([0-9]\{4\}\)-.*|\1|p' | sort | uniq -d)
if [ -n "$dup" ]; then
    echo "adr-numbers-unique: duplicate ADR number(s) in docs/adr: $dup" >&2
    exit 1
fi
