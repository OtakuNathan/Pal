"""Verify HTTP pool setup/drain and SSE framing generated lifecycles."""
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

    def run(*command):
        subprocess.run([str(arg) for arg in command], check=True)

    def check(module, name, *, support=None, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support is not None:
            command += ["--support-module", support]
        if invariant is not None:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    cases = (
        ("http_pool_phase.inc", "HttpPoolPhase", "Closed", "HttpPoolSafety", (
            ("retired_submit", r'/\ state="Open" /\ transfers<Cap', r'/\ state \in {"Open","Retired"} /\ transfers<Cap', "SubmitOnlyOpen"),
            ("close_active_transfer", r'/\ state \in {"Retired","Stopping"} /\ transfers=0', r'/\ state \in {"Retired","Stopping"}', "CloseNoTransfers"),
            ("premature_handle_join", r'/\ state="Closing" /\ handles<=1', r'/\ state="Closing"', "JoinedOnlyAfterHandles"),
            ("early_anchor_release", r""" /\ last'="handle_join" /\ UNCHANGED <<state,event,transfers,anchor>> """.strip(),
             r""" /\ last'="handle_join" /\ anchor'=FALSE /\ UNCHANGED <<state,event,transfers>> """.strip(), "AnchorUntilHandleJoin"),
            ("incomplete_ready", r'/\ state="Creating" /\ handles=3 /\ Next', r'/\ state="Creating" /\ Next', "OpenHasBaseHandles"),
        )),
        ("sse_line_phase.inc", "SseLinePhase", "Failed", "SseLineSafety", (
            ("double_crlf", r""" /\ lines'=lines /\ last'="ignored_lf" """.strip(), r""" /\ lines'=lines+1 /\ last'="ignored_lf" """.strip(), "CRLFSingleLine"),
        )),
    )
    with tempfile.TemporaryDirectory(prefix="pal-http-pool-tlc-") as temp:
        work = Path(temp)
        for definition, topology_name, terminal, safety_name, mutants in cases:
            executable = work / topology_name
            run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
                f'-DSM_DEF="{definition}"', jacquard / "tools/emit_tla.cpp", "-o", executable)
            run(sys.executable, tool, "generate", "--emitter", executable, "--output", SPEC,
                "--check", "--terminals", "{" + json.dumps(terminal) + "}")
            topology = SPEC / f"{topology_name}.tla"
            safety = SPEC / f"{safety_name}.tla"
            check(topology, topology_name)
            check(safety, safety_name, support=topology)
            original = safety.read_text()
            for name, before, after, invariant in mutants:
                path = work / name
                path.mkdir()
                if before not in original:
                    raise AssertionError(f"mutant {name} did not match the model")
                module = path / safety.name
                module.write_text(original.replace(before, after, 1))
                (path / f"{safety_name}.cfg").write_text(
                    f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
                check(module, name, support=topology, invariant=invariant)
        idle = SPEC / "HttpIdleSafety.tla"
        check(idle, idle.stem)
        for name, before, after, invariant in (
            ("idle_while_paused", r'Expire == /\ terminal="open" /\ ~paused /\ now-last>=Budget',
             r'Expire == /\ terminal="open" /\ now-last>=Budget', "DeadlineCorrect"),
            ("idle_early_timeout", r'Expire == /\ terminal="open" /\ ~paused /\ now-last>=Budget',
             r'Expire == /\ terminal="open" /\ ~paused', "DeadlineCorrect"),
            ("idle_resume_stale_clock", r"paused'=FALSE /\ last'=now",
             r"paused'=FALSE /\ last'=last", "ResumeFresh"),
        ):
            mutant = work / name
            mutant.mkdir()
            source = idle.read_text()
            if source.count(before) != 1:
                raise AssertionError(f"mutant {name} did not match the idle guard")
            module = mutant / idle.name
            module.write_text(source.replace(before, after))
            (mutant / "HttpIdleSafety.cfg").write_text((SPEC / "HttpIdleSafety.cfg").read_text())
            check(module, name, invariant=invariant)
        receiver = SPEC / "HttpReceiverSafety.tla"
        check(receiver, receiver.stem)
        receiver_mutants = (
            ("overwritten_pin", r"/\ alive /\ pending=0 /\ next<=Limit", r"/\ alive /\ next<=Limit", "AdmitEmpty"),
            ("wrong_receiver", r"/\ callback'=pending /\ pending'=0", r"/\ callback'=pending+1 /\ pending'=0", "ExactDelivery"),
            ("drop_issued_receiver", r"/\ alive /\ pending=0 /\ callback=0", r"/\ alive /\ callback=0", "NoDropPending"),
            ("reentrant_releases_callback", r"/\ UNCHANGED <<alive,callback,terminal>>",
             r"/\ callback'=0 /\ UNCHANGED <<alive,terminal>>", "CallbackRetained"),
        )
        source = receiver.read_text()
        for name, before, after, invariant in receiver_mutants:
            path = work / name
            path.mkdir()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / receiver.name
            module.write_text(source.replace(before, after, 1))
            (path / "HttpReceiverSafety.cfg").write_text(
                f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
