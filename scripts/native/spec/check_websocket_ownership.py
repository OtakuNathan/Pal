"""Check the generated one-credit WebSocket operation and libuv handle ownership."""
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
        ("operation", "WebSocketOperation", "Retired", [
            ("start_without_receipt", "ON(Idle, Reserve, Reserved)", "ON(Idle, Reserve, Active)", "StartBeforeActive"),
            ("finish_loses_receipt", "ON(Reserved, Finish, Ready)", "ON(Reserved, Finish, Idle)", "CreditCoherence"),
            ("deliver_reuses_receipt", "ON(Ready, Deliver, Idle)", "ON(Ready, Deliver, Reserved)", "CreditCoherence"),
        ], [
            ("reserve_after_stop", '/\\ ~stopping /\\ issued < MaxOperations',
             '/\\ issued < MaxOperations', "NoReserveAfterStop"),
        ]),
        ("handle", "WebSocketHandle", "Joined", [
            ("lose_first_handle", "ON(Fresh, Acquire, Initializing)", "ON(Fresh, Acquire, Joined)", "AnchorCoherence"),
            ("close_live_handle_as_join", "ON(Live, CloseHandle, Live)", "ON(Live, CloseHandle, Joined)", "AnchorCoherence"),
            ("last_close_retains_anchor", "ON(Draining, LastClose, Joined)", "ON(Draining, LastClose, Live)", "AnchorCoherence"),
        ], [
            ("join_before_last_handle", '/\\ handles = 1 /\\ Next /\\ event\' = "LastClose"',
             '/\\ handles > 0 /\\ Next /\\ event\' = "LastClose"', "HandleCoherence"),
            ("close_without_retired_operation", '/\\ (state = "Initializing" \\/ permission) /\\ Next /\\ event\' = "BeginClose"',
             '/\\ Next /\\ event\' = "BeginClose"', "CloseAfterPermission"),
        ]),
    ]
    with tempfile.TemporaryDirectory(prefix="pal-websocket-ownership-") as temp:
        work = Path(temp)
        for kind, name, terminal, topology_mutants, guard_mutants in specs:
            definition = f"websocket_{kind}_phase.inc"
            emitter = work / name
            emit(DSL, definition, emitter)
            terminals = "{" + json.dumps(terminal) + "}"
            run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
                "--check", "--terminals", terminals)
            phase, safety = SPEC / f"{name}Phase.tla", SPEC / f"{name}Safety.tla"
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
        chunks = SPEC / "WebSocketChunkSendSafety.tla"
        phase = SPEC / "WebSocketOperationPhase.tla"
        check(chunks, "chunk_send_safety", phase)
        for label, before, after, invariant in (
            ("chunk_release_early", r"/\ index \in Ids /\ offset = Bytes", r"/\ index \in Ids", "ReleasedConsumed"),
            ("chunk_skip_pin", "index' = index+1", "index' = index+2", "ExactPrefix"),
            ("chunk_early_success", r"/\ index = Chunks+1", r"/\ TRUE", "SuccessExact"),
            ("chunk_failure_success", "success' = FALSE", "success' = TRUE", "SuccessExact"),
        ):
            mutant = work / label
            mutant.mkdir()
            module = mutant / chunks.name
            module.write_text(replace_one(chunks.read_text(), before, after))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nCONSTANTS Chunks = 3 Bytes = 2\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, label, phase, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
