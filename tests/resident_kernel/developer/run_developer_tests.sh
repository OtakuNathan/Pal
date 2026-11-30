#!/bin/sh
# Build and run the resident kernel's developer corpus.
#
# The kernel has no third-party dependency in its public contract, so the focused
# corpus is a direct compiler invocation. Dependencies wired by the demo project
# (Flux Foundry, Jacquard, Portal, libuv) are linked there, not here.
set -eu

workspace=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
cxx=${CXX:-g++}
out=${TMPDIR:-/tmp}/pal_native_resident_developer_test

"$cxx" -std=c++20 -Wall -Wextra -Wpedantic -pthread \
    -I "$workspace/experiments/native_core/include" \
    "$workspace/experiments/native_core/kernel/resident.cpp" \
    "$workspace/tests/resident_kernel/developer/resident_developer_test.cpp" \
    -o "$out"
exec "$out"
