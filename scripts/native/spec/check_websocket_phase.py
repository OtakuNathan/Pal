"""Check the generated WebSocket phase and its lifecycle invariants.

Requires the pinned local Jacquard source tree and the approved TLC jar.
No dependencies are fetched; all negative mutations are in temporary files.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "transport" / "websocket_phase.inc"


def run(*args: str | Path) -> None:
    subprocess.run([str(arg) for arg in args], check=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True, help="pinned Jacquard source root")
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    tool = jacquard / "tools/tla.py"
    expected = json.loads((SPEC.parents[1] / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match the approved project pin")
    output.mkdir(parents=True, exist_ok=True)

    def emit(source_dir: Path, executable: Path) -> None:
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{source_dir}",
            '-DSM_DEF="websocket_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", executable)

    def check(module: Path, name: str, support: Path | None = None,
              invariant: str | None = None) -> None:
        command = [sys.executable, str(tool), "check", "--module", str(module),
                   "--jar", str(jar), "--output", str(output / name),
                   "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support is not None:
            command.extend(("--support-module", str(support)))
        if invariant is not None:
            command.extend(("--kind", "mutant", "--expect-invariant", invariant))
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-ws-phase-") as temp:
        work = Path(temp)
        emitter = work / "emitter"
        emit(DSL.parent, emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", '{"Closed", "Stopping"}')
        check(SPEC / "WebSocketPhase.tla", "phase")
        check(SPEC / "WebSocketLifecycle.tla", "lifecycle", SPEC / "WebSocketPhase.tla")

        # Mutate the exact generated DSL, not a hand-written duplicate TLA
        # relation. All faulty topologies must be rejected by TLC.
        for name, edge, invariant in [
            ("early_upgrade", "ON(Fresh, UpgradeVerified, Open)", "OpenAfterVerified"),
            ("reopen_closed", "ON(Closed, Begin, Upgrading)", "DetachedNoReopen"),
            ("reopen_stopped_admission", "ON(Stopping, Begin, Closed)", "StoppedAbsorbing"),
        ]:
            mutant = work / name
            mutant.mkdir()
            (mutant / DSL.name).write_text(DSL.read_text().replace("END_MACHINE", f"  {edge}\nEND_MACHINE"))
            image = mutant / "emitter"
            emit(mutant, image)
            run(sys.executable, tool, "generate", "--emitter", image, "--output", mutant,
                "--terminals", '{"Closed", "Stopping"}')
            check(SPEC / "WebSocketLifecycle.tla", name, mutant / "WebSocketPhase.tla", invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
