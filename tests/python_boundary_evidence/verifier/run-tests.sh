#!/bin/sh
# Run the complete comparable-evidence v1 verifier corpus.
#
# The corpus is one pytest module (test_evidence_contract.py) plus the
# verifier-owned probe harness (evidence_probe.cpp) it compiles from the
# repository root, so a plain pytest run of this directory covers every case.
set -u
cd "$(dirname "$0")/../../.." || exit 2
exec /usr/bin/python3.13 -B -m pytest -p no:cacheprovider --maxfail=0 --tb=short \
    -- tests/python_boundary_evidence/verifier
