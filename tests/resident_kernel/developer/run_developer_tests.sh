#!/bin/sh
# Build and run the resident kernel's developer corpus.
#
# The kernel reduces on the pinned Flux Foundry bounded libuv executor, so this build
# needs the pinned Flux Foundry include tree and libuv. Both are inputs, never
# downloads: an unset or missing PAL_NATIVE_FF_INCLUDE_DIR is an input blocker.
#
#   PAL_NATIVE_FF_INCLUDE_DIR  pinned Flux Foundry tree (af454029...), either the
#                              source root or an installed include directory
#   PAL_NATIVE_JACQUARD_INCLUDE_DIR  pinned Jacquard include tree (d5296bb...) that
#                              provides jacquard/machine.hpp
set -eu

workspace=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
cxx=${CXX:-g++}
out=${TMPDIR:-/tmp}/pal_native_resident_developer_test
ff=${PAL_NATIVE_FF_INCLUDE_DIR:-}
jj=${PAL_NATIVE_JACQUARD_INCLUDE_DIR:-}

if [ -z "$ff" ]; then
    printf '%s\n' \
        'input blocker: PAL_NATIVE_FF_INCLUDE_DIR is empty.' \
        'The resident kernel runs its reduction on the pinned Flux Foundry uv_executor' \
        '(af454029d77a6d641652cd74674b91b0e5cfc326). Point this at that pinned tree;' \
        'this corpus never substitutes another executor.' >&2
    exit 2
fi

if [ -z "$jj" ]; then
    printf '%s\n' \
        'input blocker: PAL_NATIVE_JACQUARD_INCLUDE_DIR is empty.' \
        'The phase relation is rendered from the Jacquard DSL (d5296bb0dff2...). Point' \
        'this at that pinned include tree; the kernel never falls back to a hand table.' >&2
    exit 2
fi

"$cxx" -std=c++20 -Wall -Wextra -Wpedantic -pthread \
    -I "$workspace/experiments/native_core/include" \
    -I "$workspace/experiments/native_core/kernel" \
    -I "$ff" \
    -I "$jj" \
    "$workspace/experiments/native_core/kernel/resident.cpp" \
    "$workspace/tests/resident_kernel/developer/resident_developer_test.cpp" \
    -luv \
    -o "$out"

# The phase relation corpus reads the generated table only; it needs no executor.
"$cxx" -std=c++20 -Wall -Wextra -Wpedantic \
    -I "$workspace/experiments/native_core/kernel" \
    -I "$jj" \
    "$workspace/tests/resident_kernel/developer/resident_phase_table_test.cpp" \
    -o "$out.phase"

"$out"
exec "$out.phase"
