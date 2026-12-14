"""Verify the Jacquard channel lifecycle and exact publication transaction."""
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

    def check(module, name, support=None, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "256m", "--timeout", "60"]
        if support:
            supports = support if isinstance(support, (list, tuple)) else [support]
            for dependency in supports:
                command += ["--support-module", dependency]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-channel-hub-tlc-") as directory:
        work = Path(directory)
        for filename, module in (
            ("hub_phase.inc", "ChannelHubPhase"),
            ("hub_publication_phase.inc", "ChannelHubPublicationPhase"),
        ):
            emitter = work / module
            run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
                f'-DSM_DEF="{filename}"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
            run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
                "--check", "--terminals", "{}")
            check(SPEC / f"{module}.tla", module)
        phase = SPEC / "ChannelHubPublicationPhase.tla"
        safety = SPEC / "ChannelHubPublicationSafety.tla"
        check(safety, "publication", phase)
        source = safety.read_text()
        for name, old, new, invariant in (
            ("stale_commit", "/\\ pin=ticket /\\ attempted'=pin", "/\\ attempted'=pin", "CommitExact"),
            ("abort_publishes", "UNCHANGED <<committed,serial>>",
             "committed'=candidate /\\ UNCHANGED serial", "NoUncommittedPublication"),
            ("stale_mutates", "UNCHANGED <<state,event,committed,candidate,ticket,serial>>",
             "candidate'=0 /\\ UNCHANGED <<state,event,committed,ticket,serial>>", "StalePreservesCandidate"),
        ):
            assert old in source
            path = work / name
            path.mkdir()
            module = path / safety.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, phase, invariant)
        directory = SPEC / "ChannelHubDirectorySafety.tla"
        supports = [SPEC / "ChannelHubPhase.tla", phase]
        check(directory, "directory", supports)
        source = directory.read_text()
        for name, old, new, invariant in (
            ("directory_stale_update",
             r"/\ mount#0 /\ \E pin \in 1..Limit: pin=mount /\ attempted'=pin" + "\n  " + r"/\ diagnostic'=1-diagnostic",
             r"/\ mount#0 /\ \E pin \in 1..Limit: attempted'=pin" + "\n  " + r"/\ diagnostic'=1-diagnostic",
             "ExactPin"),
            ("directory_reuse_mount", r"/\ mount'=nextMount /\ nextMount'=nextMount+1",
             r"/\ mount'=1 /\ nextMount'=nextMount+1", "NoReusedMount"),
            ("directory_uncommitted_epoch",
             r"""/\ last'="prepare" """ .rstrip() + "\n  " + r"/\ UNCHANGED <<mount,nextMount,retired,recovery,life,epoch,diagnostic,attempted>>",
             r"""/\ last'="prepare" /\ epoch'=candidateEpoch'""" + "\n  " + r"/\ UNCHANGED <<mount,nextMount,retired,recovery,life,diagnostic,attempted>>",
             "CommittedEpoch"),
            ("directory_remove_recovery", r"""/\ (~recovery \/ action' \notin {"BeginRemove","RemoveComplete"})""",
             r"/\ TRUE", "RecoverySafe"),
            ("directory_abort_epoch",
             r"""/\ candidate'=life /\ candidateEpoch'=epoch /\ ticket'=0 /\ last'="abort" """ .rstrip() + "\n  " +
             r"/\ UNCHANGED <<mount,nextMount,retired,recovery,life,action,nextTicket,epoch,diagnostic>>",
             r"""/\ candidate'=life /\ candidateEpoch'=epoch /\ ticket'=0 /\ last'="abort" /\ epoch'=candidateEpoch""" + "\n  " +
             r"/\ UNCHANGED <<mount,nextMount,retired,recovery,life,action,nextTicket,diagnostic>>",
             "CommittedEpoch"),
        ):
            assert source.count(old) == 1, (name, old)
            path = work / name
            path.mkdir()
            module = path / directory.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, supports, invariant)
        local = SPEC / "LocalChannelCompositionSafety.tla"
        support = SPEC / "ChannelHubPhase.tla"
        check(local, "local_channel_composition", support)
        source = local.read_text()
        for name, old, new, invariant in (
            ("local_register_early", r'/\ physical="ready" /\ ~registered', r'/\ ~registered', "PublishedReady"),
            ("local_admit_unpublished", r'/\ published /\ physical="ready" /\ ~pending',
             r'/\ physical="ready" /\ ~pending', "NoPrematureAdmission"),
            ("local_join_pending", r"""/\ (physical'="joined" => ~pending)""", "", "CleanJoin"),
            ("local_remove_unjoined", r'/\ physical="joined" /\ ~registered /\ ~published /\ ~intent',
             r'/\ ~registered /\ ~published /\ ~intent', "RetirementJoined"),
        ):
            assert source.count(old) == 1, (name, old)
            path = work / name
            path.mkdir()
            module = path / local.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, support, invariant)

        physical = SPEC / "PhysicalProviderTicketSafety.tla"
        check(physical, "physical_provider_ticket", support)
        source = physical.read_text()
        for name, old, new, invariant in (
            ("physical_reused_ticket", r"ticket'=nextTicket /\ nextTicket'=nextTicket+1",
             r"ticket'=1 /\ nextTicket'=nextTicket+1", "NoReusedTicket"),
            ("physical_stale_close", r"closing'=(closing \/ request'=ticket)", "closing'=TRUE", "NoStaleClose"),
            ("physical_register_early", r"attempted /\ startOK /\ ~registered", r"attempted /\ ~registered", "StartupBeforeRegister"),
            ("physical_stop_early", r"closing /\ quiesced /\ ~stopped", r"closing /\ ~stopped", "QuiesceBeforeStop"),
            ("physical_join_failed", r"stopped /\ clean /\ ~joined", r"stopped /\ ~joined", "CleanJoin"),
        ):
            assert source.count(old) == 1, (name, old)
            path = work / name
            path.mkdir()
            module = path / physical.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION TicketSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, support, invariant)

        generation = SPEC / "PhysicalProviderGenerationSafety.tla"
        dependencies = [*support, physical] if isinstance(support, (list, tuple)) else [support, physical]
        check(generation, "physical_generation", dependencies)
        source = generation.read_text()
        for name, old, new, invariant in (
            ("release_wrong_generation", "expected'=code", "TRUE", "NoStaleRelease"),
            ("release_active_mount", r"ticket=0 /\ ~peer", "~peer", "PinnedWhileMounted"),
            ("release_active_peer", r"ticket=0 /\ ~peer", "ticket=0", "PinnedWhileMounted"),
            ("reuse_provider_code", "THEN ticket' ELSE code", "THEN 1 ELSE code", "NoRetiredCode"),
        ):
            assert source.count(old) == 1, (name, old)
            path = work / name
            path.mkdir()
            module = path / generation.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION GenerationSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, dependencies, invariant)

        replacement = SPEC / "LiveChannelReplacementSafety.tla"
        dependencies = [support, local]
        check(replacement, "live_channel_replacement", dependencies)
        source = replacement.read_text()
        for name, old, new, invariant in (
            ("withdraw_busy_route", r"~pending /\ ~sibling /\ BeginClose", r"~sibling /\ BeginClose", "FenceIdle"),
            ("withdraw_busy_peer", r"~pending /\ ~sibling /\ BeginClose", r"~pending /\ BeginClose", "FenceIdle"),
            ("reuse_route_slot", "generation'=generation+1", "generation'=generation", "FreshRoute"),
            ("deliver_stale_route", "delivered'=(tried'=generation)", "delivered'=TRUE", "ExactRoute"),
        ):
            assert source.count(old) == 1, (name, old)
            path = work / name
            path.mkdir()
            module = path / replacement.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION LiveSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, dependencies, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
