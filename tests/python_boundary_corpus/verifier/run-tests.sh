#!/bin/sh
# Entry point for the python_boundary_corpus verifier corpus.
#
# Runs every case in this directory from the repository root (the pytest corpus
# includes the C++ probe build of experiments/native_core/corpus/fixture_corpus.cpp),
# reports all failures together and exits nonzero if any case fails.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
cd "$root"

python=/usr/bin/python3.13
if [ ! -x "$python" ]; then
    python=$(command -v python3)
fi

exec "$python" -B -m pytest -p no:cacheprovider --maxfail=0 --tb=short -q -- \
    tests/python_boundary_corpus/verifier
