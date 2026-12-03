#!/bin/sh
# Rule R4: layer includes may only go down. Ratchet: counts of upward includes never rise.
status=0
check() {
    count=$(git grep -h "#include \"$2" -- "$3" | wc -l)
    if [ "$count" -gt "$1" ]; then
        echo "layer-includes: $count '#include \"$2' in $3, allowed $1" >&2
        status=1
    fi
}
check 1 frontend_common/ src/core
check 66 core/ src/video_core
check 54 video_core/ src/core
check 0 web_service/ src/common
exit $status
