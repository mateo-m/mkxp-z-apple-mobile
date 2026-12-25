#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

# Build and run the file lookup tests in tests/filesystem on this Mac.
#
# The tests compile src/filesystem/filesystem.cpp and link the static
# PhysFS of a macosx dependency tree, so the mounts, the folder listings
# and the file types are real.
#
# Usage:
#   tools/run-filesystem-tests.sh [--deps DIR]
#
#   --deps DIR  the dependency tree (default deps/build-macosx-arm64)
#
# Exit status: 0 all checks passed, 1 a check failed, 2 build error.
set -eu

ENGINE="$(cd "$(dirname "$0")/.." && pwd)"
DEPS="$ENGINE/deps/build-macosx-arm64"
BUILD="$(mktemp -d "${TMPDIR:-/tmp}/mkxp-filesystem-tests.XXXXXX")"
trap 'rm -rf "$BUILD"' EXIT

while [ $# -gt 0 ]
do
    case "$1" in
        --deps)
            DEPS="$2"
            shift 2
            ;;
        -h|--help)
            sed -n '2,15p' "$0"
            exit 0
            ;;
        *)
            echo "error: unknown option $1" >&2
            exit 2
            ;;
    esac
done

c++ -std=c++17 -g -O0 \
    -DMKXPZ_MOBILE=0 -DTEST_SUITE='"filesystem"' \
    "-DTEST_ARCHIVE=\"$ENGINE/tests/engine/Game.rgssad\"" \
    -I"$ENGINE/src" -I"$ENGINE/src/util" -I"$ENGINE/src/audio" \
    -I"$ENGINE/src/display" -I"$ENGINE/src/etc" -I"$ENGINE/src/filesystem" \
    -I"$ENGINE/src/input" \
    -I"$ENGINE/tests/cpp" \
    -I"$DEPS/include" -I"$DEPS/include/AL" -I"$DEPS/include/SDL2" \
    -o "$BUILD/filesystem-tests" \
    "$ENGINE/tests/cpp/harness.cpp" \
    "$ENGINE"/tests/filesystem/*.cpp \
    "$ENGINE/src/filesystem/filesystem.cpp" \
    "$ENGINE/src/crypto/rgssad.cpp" \
    "$DEPS/lib/libphysfs.a" \
    "$DEPS/lib/libSDL2.a" \
    -liconv \
    -framework AudioToolbox -framework AVFoundation -framework Carbon \
    -framework Cocoa -framework CoreAudio \
    -framework CoreHaptics -framework CoreVideo -framework ForceFeedback \
    -framework GameController -framework IOKit -framework Metal \
    -framework QuartzCore ||
    {
        echo "error: the tests did not build." >&2
        exit 2
    }

"$BUILD/filesystem-tests"
