"""Check the cross-thread WebSocket bridge reservation, detachment and wake receipt."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "transport"


def run(*args):
    subprocess.run([str(arg) for arg in args], check=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    tool = jacquard / "tools/tla.py"
    expected = json.loads((SPEC.parents[1] / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match the approved project pin")

    def emit(source: Path, definition: str, executable: Path):
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{source}",
            f'-DSM_DEF="{definition}"', jacquard / "tools/emit_tla.cpp", "-o", executable)

    def check(module: Path, name: str, support: Path | None = None, invariant: str | None = None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support is not None:
            command += ["--support-module", support]
        if invariant is not None:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    def replace_one(source: str, before: str, after: str) -> str:
        if source.count(before) != 1:
            raise ValueError(f"expected exactly one mutant target: {before}")
        return source.replace(before, after)

    specs = [
        ("operation", "WebSocketBridgeOperation", None, [
            ("borrow_without_lower_state", "ON(Queued, Borrow, Lower)", "ON(Queued, Borrow, Ready)", "PayloadCoherence"),
            ("lower_completion_loses_credit", "ON(Lower, CompleteLower, Ready)", "ON(Lower, CompleteLower, Idle)", "CreditCoherence"),
            ("take_keeps_lower_credit", "ON(Ready, Take, Idle)", "ON(Ready, Take, Lower)", "CreditCoherence"),
        ], [
            ("borrow_after_cancel", "/\\ ~cancelled /\\ Next /\\ event' = \"Borrow\"",
             "/\\ Next /\\ event' = \"Borrow\"", "NoBorrowAfterCancel"),
            ("erase_before_lower_join", "/\\ detached /\\ ~erased /\\ ~lower",
             "/\\ detached /\\ ~erased", "EraseAfterLower"),
            ("queue_after_cancel", "/\\ ~cancelled /\\ ~erased /\\ issued < MaxOperations",
             "/\\ ~erased /\\ issued < MaxOperations", "NoQueueAfterCancel"),
        ]),
        ("entry", "WebSocketBridgeEntry", "Detached", [
            ("cancel_fakes_detach", "ON(Open, Cancel, CancelRequested)", "ON(Open, Cancel, Detached)", "DetachCoherence"),
            ("detach_reopens_entry", "ON(CancelRequested, Detach, Detached)", "ON(CancelRequested, Detach, Open)", "CancelAuthority"),
        ], [
            ("detach_keeps_transport", "/\\ transport' = FALSE /\\ config' = FALSE /\\ detached' = TRUE",
             "/\\ transport' = TRUE /\\ config' = FALSE /\\ detached' = TRUE", "DetachedNoTransport"),
        ]),
        ("phase", "TransportBridgePhase", "Joined", [
            ("attach_not_open", "ON(Fresh, Attach, Open)", "ON(Fresh, Attach, Closing)", "AdmissionCoherence"),
            ("stop_fakes_handle_join", "ON(Open, Stop, Closing)", "ON(Open, Stop, Joined)", "WakeCoherence"),
            ("close_reopens_admission", "ON(Closing, Closed, Joined)", "ON(Closing, Closed, Open)", "AdmissionCoherence"),
        ], []),
    ]
    with tempfile.TemporaryDirectory(prefix="pal-websocket-bridge-") as temp:
        work = Path(temp)
        for kind, name, terminal, topology_mutants, guard_mutants in specs:
            definition = "transport_bridge_phase.inc" if kind == "phase" else f"websocket_bridge_{kind}.inc"
            emitter = work / name
            emit(DSL, definition, emitter)
            terminals = "{}" if terminal is None else "{" + json.dumps(terminal) + "}"
            run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
                "--check", "--terminals", terminals)
            phase, safety = SPEC / f"{name}.tla", SPEC / f"{name}Safety.tla"
            check(phase, f"{kind}_phase")
            check(safety, f"{kind}_safety", phase)
            for label, before, after, invariant in topology_mutants:
                mutant = work / label
                mutant.mkdir()
                (mutant / definition).write_text(replace_one((DSL / definition).read_text(), before, after))
                image = mutant / "emitter"
                emit(mutant, definition, image)
                run(sys.executable, tool, "generate", "--emitter", image, "--output", mutant,
                    "--terminals", terminals)
                check(safety, label, mutant / phase.name, invariant)
            for label, before, after, invariant in guard_mutants:
                mutant = work / label
                mutant.mkdir()
                (mutant / safety.name).write_text(replace_one(safety.read_text(), before, after))
                cfg = safety.with_suffix(".cfg")
                (mutant / cfg.name).write_text(cfg.read_text())
                check(mutant / safety.name, label, phase, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
