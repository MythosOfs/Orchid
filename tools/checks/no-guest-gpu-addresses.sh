#!/bin/sh
# No hard-coded 40-bit guest GPU address literals (0x + 10 hex digits, e.g. 0x11471c9a00) in video_core or shader_recompiler.
# astc.cpp is excluded: its REVERSE_BYTE bit-trick constant is not an address.
hits=$(git grep -nE '\b0x[0-9a-fA-F]{10}([uUlL]*)\b' -- src/video_core src/shader_recompiler ':!src/video_core/textures/astc.cpp')
if [ -n "$hits" ]; then
    echo "no-guest-gpu-addresses: game-specific GPU addresses belong in a harness or an ADR, not in code:"
    echo "$hits"
    exit 1
fi
