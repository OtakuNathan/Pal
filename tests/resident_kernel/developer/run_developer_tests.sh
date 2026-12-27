#!/bin/sh
# Build and run the resident kernel's developer corpus.
#
# The kernel reduces on the pinned Flux Foundry bounded libuv executor, so this build
# needs the pinned Flux Foundry include tree and libuv. Both are inputs, never
# downloads: an unset or missing PAL_NATIVE_FF_INCLUDE_DIR is an input blocker.
#
#   PAL_NATIVE_LEASE_INCLUDE_DIR  pinned include tree providing lease/lease.hpp
#   PAL_NATIVE_FF_INCLUDE_DIR  pinned Flux Foundry tree (fb44a2a...), either the
#                              source root or an installed include directory
#   PAL_NATIVE_JACQUARD_INCLUDE_DIR  pinned Jacquard include tree (1a51764...) that
#                              provides jacquard/machine.hpp
set -eu

workspace=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
cxx=${CXX:-g++}
out=${TMPDIR:-/tmp}/pal_native_resident_developer_test
ff=${PAL_NATIVE_FF_INCLUDE_DIR:-}
jj=${PAL_NATIVE_JACQUARD_INCLUDE_DIR:-}

lease=${PAL_NATIVE_LEASE_INCLUDE_DIR:-}
if [ -z "$lease" ]; then
    printf '%s\n' 'input blocker: PAL_NATIVE_LEASE_INCLUDE_DIR is empty.' >&2
    exit 2
fi
if [ -z "$ff" ]; then
    printf '%s\n' \
        'input blocker: PAL_NATIVE_FF_INCLUDE_DIR is empty.' \
        'The resident kernel runs its reduction on the pinned Flux Foundry uv_executor' \
        '(08300b3fc7240a810651549ecfa4fa898b99f027). Point this at that pinned tree;' \
        'this corpus never substitutes another executor.' >&2
    exit 2
fi

if [ -z "$jj" ]; then
    printf '%s\n' \
        'input blocker: PAL_NATIVE_JACQUARD_INCLUDE_DIR is empty.' \
        'The phase relation is rendered from the Jacquard DSL (1a51764...). Point' \
        'this at that pinned include tree; the kernel never falls back to a hand table.' >&2
    exit 2
fi

"$cxx" -std=c++20 -Wall -Wextra -Wpedantic -pthread \
    -I "$workspace/src/include" \
    -I "$workspace/src/kernel" \
    -I "$ff" -I "$lease" -I "$workspace/src/detail/atomic" \
    -I "$jj" \
    "$workspace/src/kernel/resident.cpp" \
    "$workspace/tests/resident_kernel/developer/resident_developer_test.cpp" \
    -luv \
    -o "$out"

# The phase relation corpus reads the generated table only; it needs no executor.
"$cxx" -std=c++20 -Wall -Wextra -Wpedantic \
    -I "$workspace/src/kernel" \
    -I "$jj" \
    "$workspace/tests/resident_kernel/developer/resident_phase_table_test.cpp" \
    -o "$out.phase"

"$out"
exec "$out.phase"
