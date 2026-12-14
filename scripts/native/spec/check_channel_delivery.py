"""Verify the generated channel delivery claim relation and settlement guards."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "channel"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    expected = json.loads((SPEC.parents[1] / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match the approved project pin")
    tool = jacquard / "tools/tla.py"

    def run(*command):
        subprocess.run([str(item) for item in command], check=True)

    phase = SPEC / "ChannelDeliveryClaimPhase.tla"
    safety = SPEC / "ChannelDeliveryClaimSafety.tla"

    def check(module, name, support=False, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "256m", "--timeout", "60"]
        if support:
            command += ["--support-module", phase]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-channel-claim-tlc-") as directory:
        work = Path(directory)
        emitter = work / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="delivery_claim_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", "{}")
        check(phase, "phase")
        check(safety, "safety", True)
        source = safety.read_text()
        retry_guard = source[source.index("RetryHead =="):source.index("Stale ==")]
        stale_retry = retry_guard.replace("/\\ pin=ticket /\\ attempted'=pin", "/\\ attempted'=pin")
        assert stale_retry != retry_guard
        for name, old, new, invariant in (
            ("merge_claimed", '/\\ (state="Idle" \\/ Len(queue)>1)', "", "ExactClaim"),
            ("discard_claimed", '/\\ (state="Idle" \\/ i>1)', "", "ExactClaim"),
            ("stale_accept", "/\\ pin=ticket /\\ attempted'=pin", "/\\ attempted'=pin", "AcceptExact"),
            ("retain_removes", "UNCHANGED <<queue,serial,fresh>>",
             "queue'=Tail(queue) /\\ UNCHANGED <<serial,fresh>>", "RetainExact"),
            ("retry_duplicates", "queue'=Append(Tail(queue),fresh+1)",
             "queue'=Append(queue,fresh+1)", "RetryExact"),
            ("stale_retry", retry_guard, stale_retry, "RetryExact"),
        ):
            assert old in source
            path = work / name
            path.mkdir()
            module = path / safety.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
