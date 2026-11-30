#!/bin/sh
# Verifier suite for python_boundary_edge. Run from the repository root:
#   sh tests/python_boundary_edge/verifier/run-tests.sh
#
# The C++ cases are compiled into a throwaway directory (never into the worktree); set
# PAL_EDGE_VERIFIER_BUILD to an explicit directory to keep the executable. Every case
# runs even when an earlier one fails, and the script exits nonzero if any fail.
set -u

root=$(cd "$(dirname "$0")/../../.." && pwd)
cd "$root" || exit 1

build=${PAL_EDGE_VERIFIER_BUILD:-}
cleanup=""
if [ -z "$build" ]; then
    build=$(mktemp -d "${TMPDIR:-/tmp}/pal-edge-verifier.XXXXXX") || exit 1
    cleanup=$build
fi
status=0

echo "== python_boundary_edge: port contract checks (C++) =="
${CXX:-g++} -std=c++20 -Wall -Wextra -Wpedantic -pthread \
    -I experiments/native_core/include \
    -I experiments/native_core \
    -I tests/python_boundary_edge/verifier \
    -o "$build/edge_port_contract_test" \
    experiments/native_core/edge/edge_session.cpp \
    experiments/native_core/edge/sha256.cpp \
    experiments/native_core/edge/portal_owner.cpp \
    tests/python_boundary_edge/verifier/edge_port_contract_test.cpp || status=1
if [ -x "$build/edge_port_contract_test" ]; then
    "$build/edge_port_contract_test" || status=1
fi

echo "== python_boundary_edge: session contract checks (Python) =="
python_bin=${PAL_NATIVE_PYTHON_EXECUTABLE:-/usr/bin/python3.13}
if [ ! -x "$python_bin" ] && [ -z "${PAL_NATIVE_PYTHON_EXECUTABLE:-}" ]; then
    python_bin=python3
fi
# A separately editable-installed Pal must not replace this worktree's code.
PYTHONPATH="$root/src:$root${PYTHONPATH:+:$PYTHONPATH}" "$python_bin" -B -m pytest -p no:cacheprovider --maxfail=0 --tb=short -q \
    -- tests/python_boundary_edge/verifier || status=1

if [ -n "$cleanup" ]; then
    rm -rf "$cleanup"
fi
exit "$status"
