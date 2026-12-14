"""Check generated type-erased human delivery credit and exact physical receipt guards."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
ROOT = SPEC.parents[1]
DSL = SPEC.parent / "bootstrap"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    expected = json.loads((ROOT / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match project pin")
    tool = jacquard / "tools/tla.py"
    phase = SPEC / "LocalResidentTextPhase.tla"
    safety = SPEC / "HumanDeliveryCreditSafety.tla"

    def run(*values):
        subprocess.run([str(value) for value in values], check=True)

    def check(module, name, support=False, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
        if support:
            command += ["--support-module", phase]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-human-delivery-credit-") as directory:
        work = Path(directory)
        emitter = work / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="local_resident_text_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC, "--check",
            "--terminals", '{"Closed"}')
        check(phase, "phase")
        check(safety, "safety", True)
        source = safety.read_text()
        for name, before, after, invariant in (
            ("wrong_route", "\n  /\\ exact'\n", "\n", "ExactRoute"),
            ("uncredited_preview", r"preview>0 /\ claimed'=preview", "claimed'=preview", "ExactCredit"),
            ("wrong_coalesce", r"/\ joinedPreview'=preview", "", "ExactCoalescing"),
            ("hidden_debt", "success'=(preview=0 /\\ terminal=0 /\\ ~fault)", "success'=TRUE", "NoHiddenDebt"),
        ):
            if before not in source:
                raise RuntimeError(f"missing mutant source: {name}")
            mutant = work / name
            mutant.mkdir()
            module = mutant / safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION CreditSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)

        queued = SPEC / "QueuedHumanPhysicalSafety.tla"
        check(queued, "queued_physical", True)
        source = queued.read_text()
        for name, before, after, invariant in (
            ("queue_overtake", r"/\ route=0 /\ Len(pending)=0", "", "NoOvertake"),
            ("queue_ticket", r"/\ claim'=Head(pending).ticket", "", "ExactTicket"),
            ("queue_extent", r"/\ claimExtent'=Head(pending).extent", "", "ExactExtent"),
            ("queue_debt", "success'=(Len(pending)=0 /\\ ~fault)", "success'=TRUE", "NoSuccessWithoutReceipt"),
        ):
            if before not in source:
                raise RuntimeError(f"missing mutant source: {name}")
            mutant = work / name
            mutant.mkdir()
            module = mutant / queued.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION PhysicalSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        notice = SPEC / "TaskNoticeSafety.tla"
        check(notice, "task_notice", True)
        source = notice.read_text()
        for name, before, after, invariant in (
            ("notice_stage_stop", "state = \"Serving\" /\\ job' = \"none\"", "job' = \"none\"", "NoNewNoticeAfterStop"),
            ("notice_overlap", r"queued /\ Idle", "queued", "OneEventOwner"),
            ("notice_route", r"/\ receipt' = pending", "", "ExactNoticeRoute"),
            ("notice_partial", "IF success' THEN", "IF extent' > 0 THEN", "NoPartialAck"),
            ("notice_unknown", "IF extent' # 0 THEN", r"IF extent' \in 1..2 THEN", "NoPartialAck"),
            ("notice_missing_ack", r'confirmed /\ disposition = "accepted"', 'disposition = "accepted"', "NoUnconfirmedContinuation"),
            ("notice_after_failure", r'confirmed /\ disposition = "accepted"', "confirmed", "NoUnconfirmedContinuation"),
            ("notice_close", '(event\' = "Close" => Idle)', "TRUE", "NoNoticeDebtAtClose"),
            ("notice_stop", '     \\/ /\\ state = "Serving"', '     \\/ /\\ TRUE', "NoNewNoticeAfterStop"),
        ):
            if before not in source:
                raise RuntimeError(f"missing mutant source: {name}")
            mutant = work / name
            mutant.mkdir()
            module = mutant / notice.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION NoticeSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        custody = SPEC / "QueuedHumanRouteCustody.tla"
        check(custody, "queued_route_custody")
        source = custody.read_text()
        for name, before, after, invariant in (
            ("route_reuse", "active'=issued'", "active'=1", "Nonreuse"),
            ("route_snapshot_stale", r"/\ claim'=active" + "\n  " + r"""/\ last'="snapshot" """.rstrip(), "\n  " + r"""/\ last'="snapshot" """.rstrip(), "ExactSnapshot"),
            ("route_submit_stale", r"/\ claim'=active" + "\n  " + r"/\ \E terminal", "\n  " + r"/\ \E terminal", "ExactSubmit"),
            ("route_render_stale", r"/\ claim'=Head(queued).token /\ claim'=active", r"/\ claim'=Head(queued).token", "ExactRender"),
            ("route_retire_successor", "UNCHANGED <<issued,active>>", "active'=0 /\\ UNCHANGED issued", "RefusalPreservesSuccessor"),
        ):
            if before not in source:
                raise RuntimeError(f"missing mutant source: {name}")
            mutant = work / name
            mutant.mkdir()
            module = mutant / custody.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION CustodySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, False, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
