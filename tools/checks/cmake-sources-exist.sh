#!/bin/sh
# Every plain relative .cpp/.h/.c/.hpp/.inc token in src/**/CMakeLists.txt must exist next to that file.
# Skipped: src/android, tokens built from ${...} or generator expressions, generated outputs.
status=0
for cm in $(git ls-files 'src/CMakeLists.txt' 'src/**/CMakeLists.txt' | grep -v '^src/android/'); do
    dir=$(dirname "$cm")
    tokens=$(sed 's/#.*//' "$cm" | grep -vE 'configure_file|create_resource|add_test' |
        grep -oE '(^|[^A-Za-z0-9_./+${}<>:-])[A-Za-z0-9_./+-]+\.(cpp|h|c|hpp|inc)([^A-Za-z0-9_.]|$)' |
        sed -E 's/^[^A-Za-z0-9_.\/+-]//; s/[^A-Za-z0-9_]$//' | sort -u)
    for token in $tokens; do
        case $token in /*|*..*) continue ;; esac
        if [ ! -e "$dir/$token" ]; then
            echo "cmake-sources-exist: $cm lists missing file $token"
            status=1
        fi
    done
done
exit $status
