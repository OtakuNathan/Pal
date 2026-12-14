"""Verify native generated phase relation and finite guards against the portable oracle."""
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
DSL = SPEC.parent / "history"


def compare(driver: Path) -> None:
    from pal.memory.swap_state import SwapEvent, SwapFacts, SwapLaunch, SwapPhase, can_publish, decide_launch, reduce_swap
    states, events, launches = tuple(SwapPhase), tuple(SwapEvent), tuple(SwapLaunch)
    expected = []
    for si, phase in enumerate(states):
        for mask in range(32):
            facts = SwapFacts(*(bool(mask & (1 << i)) for i in range(5)))
            expected.append(f"P {si} {mask} {int(can_publish(phase, facts))} "
                            f"{launches.index(decide_launch(phase, facts, paused=False))} "
                            f"{launches.index(decide_launch(phase, facts, paused=True))}")
            for ei, event in enumerate(events):
                try:
                    target = states.index(reduce_swap(phase, event, facts))
                except ValueError:
                    target = -1
                expected.append(f"E {si} {mask} {ei} {target}")
    actual = subprocess.check_output([str(driver), "--relation"], text=True).splitlines()
    if expected != actual:
        raise RuntimeError("native generated swap relation or guard parity mismatch")
    print(f"Verified {len(actual)} exact native transition/guard observations")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--driver", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    expected = json.loads((ROOT / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match project pin")
    tool = jacquard / "tools/tla.py"
    def run(*values):
        subprocess.run([str(value) for value in values], check=True)
    with tempfile.TemporaryDirectory(prefix="pal-memory-swap-") as work:
        emitter = Path(work) / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="memory_swap_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC, "--check",
            "--terminals", '{"Complete", "Superseded"}')
        run(sys.executable, tool, "check", "--module", SPEC / "MemorySwapPhase.tla", "--jar", jar,
            "--output", output / "phase", "--workers", "1", "--heap", "128m", "--timeout", "60")
        custody = SPEC / "MemorySwapLaunchCustody.tla"
        def check(module, name, invariant=None, support=None):
            command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                       "--output", output / name, "--workers", "1", "--heap", "128m", "--timeout", "60"]
            if invariant:
                command += ["--kind", "mutant", "--expect-invariant", invariant]
            if support:
                command += ["--support-module", support]
            run(*command)
        check(custody, "launch_custody")
        source = custody.read_text()
        for name, before, after, invariant in (
            ("launch_wrong_head", r"/\ head=plan.head", "", "ExactHead"),
            ("launch_stale_row", r"/\ row=plan.row", "", "ExactRow"),
            ("launch_wrong_profile", r'/\ provider="expected"', "", "ExactProfile"),
            ("launch_paused_automatic", r"/\ (~paused \/ explicit')", "", "ExplicitPaused"),
        ):
            # The provider guard appears exactly once in Claim (not Init).
            if before not in source:
                raise RuntimeError(f"missing launch mutant source: {name}")
            mutant = Path(work) / name
            mutant.mkdir()
            module = mutant / custody.name
            # Mutate the Claim clause, not the initial state.
            start = source.index("Claim ==")
            module.write_text(source[:start] + source[start:].replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION LaunchSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant)
        index_custody = SPEC / "MemorySwapIndexCustody.tla"
        check(index_custody, "index_custody")
        source = index_custody.read_text()
        start = source.index("Complete ==")
        for name, guard, invariant in (
            ("index_stale_row", r"/\ token=row", "ExactIndexRow"),
            ("index_changed_head", r'/\ head="candidate"', "IndexCurrent"),
            ("index_changed_binding", r"/\ bound", "IndexBinding"),
            ("index_failed_result", r'/\ result="indexed"', "IndexSucceeded"),
        ):
            if guard not in source[start:]:
                raise RuntimeError(f"missing index mutant source: {name}")
            mutant = Path(work) / name
            mutant.mkdir()
            module = mutant / index_custody.name
            module.write_text(source[:start] + source[start:].replace(guard, "/\\ TRUE" if name == "index_failed_result" else "", 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION IndexSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant)
        start = source.index("RecordFailure ==")
        for name, guard, substitute, invariant in (
            ("index_failure_stale_row", r"/\ token=row", "", "FailureExactRow"),
            ("index_failure_false_completion", "phase'=(IF head=\"other\" THEN \"superseded\" ELSE \"indexing\")", "phase'=\"complete\"", "FailureSettlement"),
        ):
            if guard not in source[start:]:
                raise RuntimeError(f"missing failure mutant source: {name}")
            mutant = Path(work) / name
            mutant.mkdir()
            module = mutant / index_custody.name
            module.write_text(source[:start] + source[start:].replace(guard, substitute, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION IndexSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant)
        background = SPEC / "MemorySwapBackgroundPhase.tla"
        background_dsl = SPEC.parent / "bootstrap"
        emitter = Path(work) / "background"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{background_dsl}",
            '-DSM_DEF="memory_swap_background_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC, "--check", "--terminals", "{}")
        check(background, "background_phase")
        custody = SPEC / "MemorySwapBackgroundCustody.tla"
        check(custody, "background_custody", support=background)
        source = custody.read_text()
        for name, guard, replacement, invariant in (
            ("background_pause_unjoined", r"/\ pauseJoined'=TRUE", r"/\ pauseJoined'=FALSE", "PauseAfterJoin"),
            ("background_batch_after_stop", "work'=(IF state'=\"Running\" THEN \"batch\" ELSE \"interrupt\")", "work'=\"batch\"", "NoNewBatchAfterStop"),
            ("background_retire_inflight", r'/\ state="Idle" /\ work="none"', "", "RetiredOnlyIdle"),
        ):
            if guard not in source:
                raise RuntimeError(f"missing background mutant source: {name}")
            mutant = Path(work) / name
            mutant.mkdir()
            module = mutant / custody.name
            module.write_text(source.replace(guard, replacement, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SlotSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant, support=background)
        cold = SPEC / "MemorySwapColdSelection.tla"
        check(cold, "cold_selection")
        source = cold.read_text()
        for name, guard, replacement, invariant in (
            ("cold_paused_selection", "candidates == Eligible", r'candidates == {j \in Jobs: head="current" /\ bound[j]}', "SelectionEligible"),
            ("cold_ambiguity_write", "stale'=(IF Cardinality(candidates)>1 THEN stale ELSE TRUE)", "stale'=TRUE", "AmbiguityAtomic"),
            ("cold_foreign_write", "foreign'=foreign", "foreign'=TRUE", "ForeignUntouched"),
            ("cold_stale_head", r"/\ head=token.head", "", "ExactColdHead"),
            ("cold_stale_row", r"/\ row[chosen]=token.row", "", "ExactColdRow"),
        ):
            if guard not in source:
                raise RuntimeError(f"missing cold recovery mutant source: {name}")
            mutant = Path(work) / name
            mutant.mkdir()
            module = mutant / cold.name
            module.write_text(source.replace(guard, replacement, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION ColdSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant)
        precommit = SPEC / "MemorySwapPrecommitCustody.tla"
        phase = SPEC / "MemorySwapPhase.tla"
        check(precommit, "precommit_custody", support=phase)
        source = precommit.read_text()
        for name, action, guard, invariant in (
            ("precommit_stale_row", "ReplaySettlement", r"/\ row=ticket", "ExactRow"),
            ("precommit_changed_head", "ReplaySettlement", r"/\ head=0", "ExactHead"),
            ("precommit_unacknowledged", "ReplaySettlement", r"/\ ack", "PhysicalAck"),
            ("precommit_wrong_profile", "Copied", r"/\ profile", "ProfileProof"),
            ("precommit_missing_fence", "Verify", r"/\ fence", "FenceProof"),
            ("precommit_wrong_digest", "Verify", r"/\ digest", "DigestProof"),
        ):
            start = source.index(action + " ==")
            if guard not in source[start:]:
                raise RuntimeError(f"missing precommit mutant source: {name}")
            mutant = Path(work) / name
            mutant.mkdir()
            module = mutant / precommit.name
            module.write_text(source[:start] + source[start:].replace(guard, "", 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION CustodySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant, support=phase)
        publication = SPEC / "MemorySwapPublicationCustody.tla"
        check(publication, "publication_custody", support=phase)
        source = publication.read_text()
        for name, action, guard, substitute, invariant in (
            ("publication_stale_row", "Publish", r"/\ row=0", "", "ExactRow"),
            ("publication_changed_head", "Publish", r"/\ h=0", "", "ExactHead"),
            ("publication_unsealed", "Publish", r"/\ sealed", "", "PublicationSeal"),
            ("publication_missing_fence", "Seal", r"/\ held", "", "SealCustody"),
            ("publication_wrong_digest", "Seal", r"/\ proof", "", "SealProof"),
            ("publication_missing_archive", "Seal", r"/\ lexical", "", "SealArchive"),
            ("publication_false_readiness", "Publish", "recorded'=ready", "recorded'=TRUE", "ReadinessReceipt"),
        ):
            start = source.index(action + " ==")
            if guard not in source[start:]:
                raise RuntimeError(f"missing publication mutant source: {name}")
            mutant = Path(work) / name
            mutant.mkdir()
            module = mutant / publication.name
            module.write_text(source[:start] + source[start:].replace(guard, substitute, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION PublicationSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant, support=phase)
        handoff = SPEC / "MemorySwapGenerationHandoff.tla"
        check(handoff, "generation_handoff", support=phase)
        source = handoff.read_text()
        for name, action, guard, substitute, invariant in (
            ("handoff_unjoined", "Fence", r"/\ joined", "", "JoinedBeforeFence"),
            ("handoff_wrong_row", "Fence", r"/\ row=token", "", "ExactFenceTicket"),
            ("handoff_stale_publication", "Publish", r"/\ row=token", "", "ExactPublication"),
            ("handoff_success_without_binding", "Release", "success'=(published /\ bound)", "success'=published", "SuccessJoined"),
        ):
            start = source.index(action + " ==")
            if guard not in source[start:]:
                raise RuntimeError(f"missing generation handoff mutant source: {name}")
            mutant = Path(work) / name
            mutant.mkdir()
            module = mutant / handoff.name
            module.write_text(source[:start] + source[start:].replace(guard, substitute, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION HandoffSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant, support=phase)
        generation_background = SPEC / "MemorySwapGenerationBackgroundPhase.tla"
        emitter = Path(work) / "generation_background"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{background_dsl}",
            '-DSM_DEF="memory_swap_generation_background_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC, "--check", "--terminals", "{}")
        check(generation_background, "generation_background_phase")
        custody = SPEC / "MemorySwapGenerationBackgroundCustody.tla"
        check(custody, "generation_background_custody", support=generation_background)
        source = custody.read_text()
        for name, action, guard, substitute, invariant in (
            ("generation_review_unheld", "StartReview", "hold'=TRUE", "hold'=FALSE", "ReviewCustody"),
            ("generation_review_after_stop", "SubmitReview", r"/\ ~stop", "", "NoFinalizeAfterStop"),
            ("generation_bg_unheld", "Inspect", "hold'=TRUE", "hold'=FALSE", "FinalCustody"),
            ("generation_bg_copy_before_notice", "Notice", "notified'=TRUE", "notified'=FALSE", "CopyCustody"),
            ("generation_bg_copy_pause_unjoined", "CopyPause", "copyInFlight'=FALSE", "copyInFlight'=TRUE", "PauseCustody"),
            ("generation_bg_not_notified", "Finalize", "UNCHANGED <<notified,stop", "notified'=FALSE /\\ UNCHANGED <<stop", "FinalCustody"),
            ("generation_bg_pause_unjoined", "Release", "hold'=FALSE", "hold'=TRUE", "PauseCustody"),
            ("generation_bg_index_unmounted", "Release", r"published /\ mounted", "published", "IndexCustody"),
            ("generation_bg_after_stop", "Finalize", r"/\ ~stop", "", "NoFinalizeAfterStop"),
        ):
            start = source.index(action + " ==")
            if guard not in source[start:]:
                raise RuntimeError(f"missing generation background mutant source: {name}")
            mutant = Path(work) / name
            mutant.mkdir()
            module = mutant / custody.name
            module.write_text(source[:start] + source[start:].replace(guard, substitute, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION CustodySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant, support=generation_background)
        sleep_notice = SPEC / "MemorySwapSleepNotice.tla"
        check(sleep_notice, "sleep_notice")
        source = sleep_notice.read_text()
        for name, guard, substitute, invariant in (
            ("sleep_notice_receipt", r"observed>1 /\ receipt /\ route=observed", r"observed>1 /\ route=observed", "ExactExternal"),
            ("sleep_notice_changed", r"receipt /\ route=observed", "receipt", "ExactExternal"),
            ("sleep_notice_unjoined", r"Release == /\ held /\ ~pending", r"Release == /\ held", "NoPendingRelease"),
            ("sleep_notice_cold_socket", r"operator /\ observed<=1 /\ route<=1", r"observed<=1 /\ route<=1", "ColdNoticeFree"),
        ):
            if guard not in source:
                raise RuntimeError(f"missing sleep notice mutant source: {name}")
            mutant = Path(work) / name
            mutant.mkdir()
            module = mutant / sleep_notice.name
            module.write_text(source.replace(guard, substitute, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SleepSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant)
        cold_prepublication = SPEC / "MemorySwapColdPrepublication.tla"
        check(cold_prepublication, "cold_prepublication")
        source = cold_prepublication.read_text()
        for name, before, after, invariant in (
            ("cold_prepublication_route", "candidates == Eligible", r'candidates == {j \in Jobs: head=0 /\ scopeCurrent /\ ~paused[j] /\ (j="B" \/ mounted)}', "SelectionEligible"),
            ("cold_prepublication_unmounted", "candidates == Eligible", r'candidates == {j \in Jobs: head=0 /\ scopeCurrent /\ ~paused[j] /\ (j="B" \/ routeFree)}', "SelectionEligible"),
            ("cold_prepublication_mixed_ambiguity", r"stale'=(IF ~scopeCurrent \/ Cardinality(candidates)>1 THEN stale ELSE TRUE)", "stale'=TRUE", "MixedAmbiguity"),
            ("cold_prepublication_stale_scope", r"stale'=(IF ~scopeCurrent \/ Cardinality(candidates)>1 THEN stale ELSE TRUE)", "stale'=TRUE", "ScopeRefusal"),
            ("cold_prepublication_stale_row", r"/\ row[chosen]=token.row", "", "ExactAdmission"),
            ("cold_prepublication_route_changed", r'active="A" /\ routeFree', 'active="A"', "FreezeNotice"),
        ):
            if before not in source:
                raise RuntimeError(f"missing cold prepublication mutant source: {name}")
            mutant = Path(work) / name
            mutant.mkdir()
            module = mutant / cold_prepublication.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION ColdSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant)
        status_observation = SPEC / "MemorySwapStatusObservation.tla"
        check(status_observation, "status_observation")
        mutant = Path(work) / "status_stale_join"
        mutant.mkdir()
        module = mutant / status_observation.name
        before = r"/\ ~(readingActive /\ ~running)"
        source = status_observation.read_text()
        if before not in source:
            raise RuntimeError("missing status recheck guard")
        module.write_text(source.replace(before, "", 1))
        module.with_suffix(".cfg").write_text("SPECIFICATION ObserveSpec\nINVARIANT IdleObservation\nCHECK_DEADLOCK FALSE\n")
        check(module, "status_stale_join", "IdleObservation")
        provider_transfer = SPEC / "MemorySwapProviderTransfer.tla"
        check(provider_transfer, "provider_transfer")
        source = provider_transfer.read_text()
        for name, before, after, invariant in (
            ("transfer_changed_source", r'phase="described" /\ provider="A" /\ head=0', 'phase="described"', "ExactSource"),
            ("transfer_changed_target", r'/\ ticket=pin /\ ticket>0', r'/\ ticket>0', "ExactTarget"),
            ("transfer_wrong_physical", r'/\ physicalProvider="B" /\ physicalGeneration=1', r'/\ physicalGeneration=1', "PhysicalTarget"),
            ("transfer_unbound_release", r'Release == /\ phase="bound"', r'Release == /\ phase="published"', "ReleaseBound"),
        ):
            if before not in source:
                raise RuntimeError(f"missing provider transfer mutant source: {name}")
            mutant = Path(work) / name
            mutant.mkdir()
            module = mutant / provider_transfer.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION TransferSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant)
        restoration = SPEC / "MemorySwapColdTargetRestoration.tla"
        check(restoration, "cold_target_restoration")
        source = restoration.read_text()
        for name, before, after, invariant in (
            ("restore_undeclared", "selected'=Eligible", r"selected'=~paused /\ ~other /\ routeFree /\ scopeCurrent", "ExactSelection"),
            ("restore_ambiguous", "selected'=Eligible", r"selected'=declared /\ ~paused /\ routeFree /\ scopeCurrent", "ExactSelection"),
            ("restore_notice", "selected'=Eligible", r"selected'=declared /\ ~paused /\ ~other /\ scopeCurrent", "ExactSelection"),
            ("restore_eager_load", r'/\ phase="scanned" /\ selected', r'/\ phase="scanned"', "OnlySelectedLoad"),
            ("restore_wrong_proof", "mounted'=proofExact'", "mounted'=TRUE", "ExactMount"),
            ("restore_stale_row", r'/\ row=token', '', "ExactLaunch"),
            ("restore_stale_route", r'/\ scopeCurrent /\ routeFree', r'/\ scopeCurrent', "ExactLaunch"),
        ):
            if before not in source:
                raise RuntimeError(f"missing target restoration mutant source: {name}")
            mutant = Path(work) / name
            mutant.mkdir()
            module = mutant / restoration.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION RestorationSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant)
    sys.path.insert(0, str(ROOT / "python"))
    compare(args.driver.resolve())
    # The existing generated portable relation covers the exact guard domain
    # just compared; run the real bounded publication/recovery properties.
    run(sys.executable, ROOT / "scripts/run_tlc.py", "--jar", jar,
        "--case", "spec/memory/MemoryBackendSwap.cfg", "--case", "spec/memory/MemorySwapLateWriter.cfg",
        "--case", "spec/memory/MemorySwapRecovery.cfg", "--output", output / "business")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
