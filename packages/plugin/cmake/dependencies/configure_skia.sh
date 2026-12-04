#!/bin/bash
set -euo pipefail

GN_EXECUTABLE=$1
SKIA_ROOT=$2
SKIA_BUILD_DIR=$3
SKIA_ARGS=$4
BUILD_TYPE=$5
TARGET_CPU=$6

PATCH_X86_64H=0

if [ "$TARGET_CPU" = "arm64" ]; then
    SKIA_ARGS="$SKIA_ARGS target_cpu=\"arm64\""
else
    # GN does not know the x86_64h CPU. We generate a normal x86_64 build and
    # retarget its ninja files below so the slice is compiled for Haswell.
    SKIA_ARGS="$SKIA_ARGS target_cpu=\"x86_64\""
    if [ "$TARGET_CPU" = "x86_64h" ]; then
        PATCH_X86_64H=1
    fi
fi

echo "Running GN gen for $SKIA_ROOT..."
echo "Target CPU: $TARGET_CPU"

"$GN_EXECUTABLE" gen "$SKIA_BUILD_DIR" --root="$SKIA_ROOT" --args="$SKIA_ARGS"

if [ "$PATCH_X86_64H" -eq 1 ]; then
    echo "Retargeting generated Ninja files to x86_64h: $SKIA_BUILD_DIR"

    PATCHED_FILES=0
    while IFS= read -r -d '' ninja_file; do
        if grep -q -- '-target x86_64-apple-macos' "$ninja_file"; then
            perl -pi -e 's/-target x86_64-apple-macos/-target x86_64h-apple-macos/g' "$ninja_file"
            PATCHED_FILES=$((PATCHED_FILES + 1))
        fi
    done < <(find "$SKIA_BUILD_DIR" -name '*.ninja' -type f -print0)

    if [ "$PATCHED_FILES" -eq 0 ]; then
        echo "Failed to find any x86_64 target flags in $SKIA_BUILD_DIR" >&2
        exit 1
    fi

    if grep -rq --include='*.ninja' -- '-target x86_64-apple-macos' "$SKIA_BUILD_DIR"; then
        echo "x86_64 target flags are still present in $SKIA_BUILD_DIR" >&2
        exit 1
    fi

    if ! grep -rq --include='*.ninja' -- '-target x86_64h-apple-macos' "$SKIA_BUILD_DIR"; then
        echo "No x86_64h target flags were produced in $SKIA_BUILD_DIR" >&2
        exit 1
    fi

    echo "Retargeted $PATCHED_FILES Ninja files to x86_64h."
fi
