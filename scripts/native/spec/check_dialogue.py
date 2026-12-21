"""Check generated ordinary-dialogue lifecycle and exact native receipt guards."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "bootstrap"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jacquard", type=Path, required=True)
    parser.add_argument("--jar", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--local-text-only", action="store_true", help="Check only the local Resident channel relation and receipt guards")
    parser.add_argument("--resident-control-only", action="store_true", help="Check only the common human model-control transaction and guards")
    parser.add_argument("--cold-roster-only", action="store_true", help="Check only the explicit cold passive roster introduction guards")
    parser.add_argument("--active-tail-only", action="store_true", help="Check the active-tail compact token and archive debt guards")
    parser.add_argument("--auto-compact-only", action="store_true", help="Check the generated automatic compact lifecycle and receipt guards")
    parser.add_argument("--compact-proposal-only", action="store_true", help="Check actual compact proposal publication and retry guards")
    parser.add_argument("--reference-retirement-only", action="store_true", help="Check Compact reference admission and retirement guards")
    parser.add_argument("--tool-batch-only", action="store_true", help="Check multi-round tool batch acceptance, sequential recording, sealing and finalization guards")
    parser.add_argument("--text-exchange-only", action="store_true", help="Check only the isolated plugin text exchange")
    args = parser.parse_args()
    jacquard, jar, output = args.jacquard.resolve(), args.jar.resolve(), args.output.resolve()
    expected = json.loads((SPEC.parents[1] / "spec/tlc-suite.json").read_text())["tool"]["sha256"]
    if hashlib.sha256(jar.read_bytes()).hexdigest() != expected:
        parser.error("TLC jar does not match the approved project pin")
    tool = jacquard / "tools/tla.py"

    def run(*command):
        subprocess.run([str(item) for item in command], check=True)

    phase = SPEC / "DialoguePhase.tla"
    safety = SPEC / "DialogueSafety.tla"

    def check(module, name, support=False, invariant=None):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", "256m", "--timeout", "60"]
        if support:
            supports = support if isinstance(support, (list, tuple)) else [phase if support is True else support]
            for dependency in supports:
                command += ["--support-module", dependency]
        if invariant:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    def check_reference_retirement(work):
        model = SPEC / "DialogueReferenceRetirementSafety.tla"
        check(model, "references", True)
        source = model.read_text()
        for name, old, new, invariant in (
            ("submit_without_reference_preflight", r"/\ clear /\ Next /\ event" + "'=\"BindCompact\"",
             r"/\ Next /\ event" + "'=\"BindCompact\"", "SubmissionRequiresPreflight"),
            ("retire_without_reference_recheck", r"/\ clear /\ Next /\ event" + "'=\"SaveCompact\"",
             r"/\ Next /\ event" + "'=\"SaveCompact\"", "RetirementRequiresRecheck"),
        ):
            if source.count(old) != 1:
                raise ValueError(f"expected exact mutation target: {old!r}")
            root = work / name
            root.mkdir()
            mutant = root / model.name
            mutant.write_text(source.replace(old, new, 1))
            mutant.with_suffix(".cfg").write_text(model.with_suffix(".cfg").read_text())
            check(mutant, name, True, invariant)
        logical = SPEC / "DialogueLogicalRetirementSafety.tla"
        check(logical, "logical-retirement", True)
        source = logical.read_text()
        for name, old, new, invariant in (
            ("logical_retire_without_source", r"/\ sourceExact /\ payloadExact /\ Next /\ event'" + '="SaveCompact"',
             r"/\ payloadExact /\ Next /\ event'" + '="SaveCompact"', "PublicationNeedsProof"),
            ("logical_retire_without_payload", r"/\ sourceExact /\ payloadExact /\ Next /\ event'" + '="SaveCompact"',
             r"/\ sourceExact /\ Next /\ event'" + '="SaveCompact"', "PublicationNeedsProof"),
            ("logical_retire_before_history", r"/\ historyPublished'=TRUE /\ logicalPublished'=TRUE" + "\n",
             r"/\ historyPublished'=FALSE /\ logicalPublished'=TRUE" + "\n", "VisibleOwnershipAligned"),
            ("logical_retire_unremoved", r"/\ UNCHANGED <<physicalClear,prepared,submitted,sourceExact,payloadExact,durableHistory,durableLogical,kept,resetting>>",
             r"/\ kept'=FALSE /\ UNCHANGED <<physicalClear,prepared,submitted,sourceExact,payloadExact,durableHistory,durableLogical,resetting>>", "PreserveUnremoved"),
            ("logical_retire_split_durable", r"/\ durableHistory'=TRUE /\ durableLogical'=TRUE" + "\n",
             r"/\ durableHistory'=TRUE /\ durableLogical'=FALSE" + "\n", "DurableOwnershipAligned"),
        ):
            if source.count(old) != 1:
                raise ValueError(f"expected exact mutation target: {old!r}")
            root = work / name
            root.mkdir()
            mutant = root / logical.name
            mutant.write_text(source.replace(old, new, 1))
            mutant.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(mutant, name, True, invariant)

        physical = SPEC / "DialogueSnapshotCompactSafety.tla"
        check(physical, "physical-compact-retirement", True)
        source = physical.read_text()
        for name, old, new, invariant in (
            ("physical_compact_wrong_source", r"/\ prepared /\ sourceExact /\ payloadExact /\ Next",
             r"/\ prepared /\ payloadExact /\ Next", "InstallNeedsExact"),
            ("physical_compact_wrong_payload", r"/\ prepared /\ sourceExact /\ payloadExact /\ Next",
             r"/\ prepared /\ sourceExact /\ Next", "InstallNeedsExact"),
            ("physical_compact_shared_debt", "candidateDebt'=Retired", "candidateDebt'=Left", "ExactDebt"),
            ("physical_compact_unbound_debt", "candidateDebt'=Retired", "candidateDebt'=Retired \\cup {\"unbound\"}", "ExactDebt"),
            ("physical_compact_drop_inventory", "candidateRefs'=Original", "candidateRefs'=Right", "PhysicalConservation"),
            ("physical_compact_drop_retained", "candidateHistory'=Right", "candidateHistory'={}", "RetainedHistory"),
        ):
            if source.count(old) != 1:
                raise ValueError(f"expected exact mutation target: {old!r}")
            root = work / name
            root.mkdir()
            mutant = root / physical.name
            mutant.write_text(source.replace(old, new, 1))
            mutant.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(mutant, name, True, invariant)

    def check_tool_batch(work):
        model = SPEC / "DialogueToolBatchSafety.tla"
        check(model, "dialogue_tool_batch", True)
        source = model.read_text()
        for name, before, after, invariant in (
            ("echo_rolled_back_result", r'''last'="record-tool" /\ Len(pendingEchoes)<2''',
             r'''last' \in {"record-tool","rollback-tool"} /\ Len(pendingEchoes)<2''', "EchoAfterCommit"),
            ("skip_echo_decision", '-> decided+1', '-> decided', "NextContentAfterDecisions"),
            ("batch_without_tools_enabled", r'/\ state="Draft" /\ toolsEnabled /\ ~finalizing /\ Next /\ event' + "'=\"AcceptBatch\"",
             r'/\ state="Draft" /\ ~finalizing /\ Next /\ event' + "'=\"AcceptBatch\"", "BatchNeedsTools"),
            ("batch_during_finalization", r'/\ state="Draft" /\ toolsEnabled /\ ~finalizing /\ Next /\ event' + "'=\"AcceptBatch\"",
             r'/\ state="Draft" /\ toolsEnabled /\ Next /\ event' + "'=\"AcceptBatch\"", "NoBatchInFinalization"),
            ("seal_incomplete_batch", r'/\ state="ToolBatch" /\ batchRound /\ expected > 0 /\ recorded=expected /\ Next /\ event' + "'=\"SaveRound\"",
             r'/\ state="ToolBatch" /\ batchRound /\ expected > 0 /\ Next /\ event' + "'=\"SaveRound\"", "SealNeedsCompleteBatch"),
            ("queue_incomplete_batch", r'/\ state="ToolBatch" /\ batchRound /\ expected > 0 /\ recorded=expected /\ Next /\ event' + "'=\"QueueRound\"",
             r'/\ state="ToolBatch" /\ batchRound /\ expected > 0 /\ Next /\ event' + "'=\"QueueRound\"", "SealNeedsCompleteBatch"),
            ("next_round_after_answer", r'/\ state="RoundSettled" /\ batchRound /\ round < MaxRounds /\ Next /\ event' + "'=\"NextRound\"",
             r'/\ state="RoundSettled" /\ round < MaxRounds /\ Next /\ event' + "'=\"NextRound\"", "NextRoundNeedsSettledBatch"),
        ):
            assert source.count(before) == 1, name
            mutant = work / name
            mutant.mkdir()
            module = mutant / model.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION ToolSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)

    def check_cache_turn(work):
        model = SPEC / "DialogueCacheTurnSafety.tla"
        check(model, "dialogue_cache_turn", True)
        source = model.read_text()
        before = r'/\ UNCHANGED <<scope, rounds, retirements>>'
        after = (r'''/\ scope' = IF event' = "DraftReady" THEN "retired" ELSE scope'''
                 + "\n  " + r'/\ UNCHANGED <<rounds, retirements>>')
        assert source.count(before) == 1
        mutant = work / "early_cache_retirement"
        mutant.mkdir()
        module = mutant / model.name
        module.write_text(source.replace(before, after, 1))
        module.with_suffix(".cfg").write_text(
            "SPECIFICATION CacheSpec\nINVARIANT DraftKeepsScope\nCHECK_DEADLOCK FALSE\n")
        check(module, "early_cache_retirement", True, "DraftKeepsScope")

    if args.tool_batch_only:
        with tempfile.TemporaryDirectory(prefix="pal-tool-batch-") as directory:
            work = Path(directory)
            emitter = work / "phase"
            run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
                '-DSM_DEF="dialogue_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
            run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
                "--check", "--terminals", '{"Closed"}')
            check(phase, "phase")
            check_tool_batch(work)
            check_cache_turn(work)
        return 0

    if args.reference_retirement_only:
        with tempfile.TemporaryDirectory(prefix="pal-reference-retirement-") as directory:
            work = Path(directory)
            emitter = work / "phase"
            run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
                '-DSM_DEF="dialogue_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
            run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
                "--check", "--terminals", '{"Closed"}')
            check(phase, "phase")
            check_reference_retirement(work)
        return 0

    if args.compact_proposal_only:
        with tempfile.TemporaryDirectory(prefix="pal-compact-proposal-") as directory:
            work = Path(directory)
            emitter = work / "phase"
            run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
                '-DSM_DEF="dialogue_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
            run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
                "--check", "--terminals", '{"Closed"}')
            check(phase, "phase")
            model = SPEC / "CompactProposalPublicationSafety.tla"
            check(model, "proposal", True)
            source = model.read_text()
            for name, before, after, invariant in (
                ('proposal_before_compact', '/\\ candidate /\\ committed /\\ routed /\\ tries=0', '/\\ candidate /\\ routed /\\ tries=0', 'StageAfterCompact'),
                ('proposal_wrong_route', '/\\ candidate /\\ committed /\\ routed /\\ tries=0', '/\\ candidate /\\ committed /\\ tries=0', 'ExactStageRoute'),
                ('proposal_resume_before_receipt', '(tries>0 /\\ ~pending)', 'tries>0', 'ResumeAfterStageReceipt'),
                ('proposal_discard_failed', "retained'=(~saved' /\\ tries=1)", "retained'=FALSE", 'RetainFailedDraft'),
                ('proposal_retry_wrong_identity', "/\\ retryIdentity'=1", '', 'RetryExact'),
                ('proposal_in_semantic_summary', "semanticContains'=FALSE", "semanticContains'=candidate", 'SemanticPartition'),
):
                assert source.count(before) == 1, name
                mutant = work / name
                mutant.mkdir()
                module = mutant / model.name
                module.write_text(source.replace(before, after, 1))
                module.with_suffix(".cfg").write_text(
                    f"SPECIFICATION ProposalSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
                check(module, name, True, invariant)
        return 0

    def check_auto_compact(work):
        model = SPEC / "DialogueAutoCompactSafety.tla"
        check(model, "dialogue_auto_compact", True)
        for name, before, after, invariant in (
            ("auto_without_budget", r'/\ state="Preparing" /\ (budget \/ manual)', r'/\ state="Preparing"', "RealBudget"),
            ("manual_bypass_budget", r"/\ manual /\ ~budget /\ needed", r"/\ manual /\ needed", "SafeRetention"),
            ("auto_without_profile", r"/\ needed /\ profile /\ ~stopped", r"/\ needed /\ ~stopped", "BoundProfile"),
            ("auto_unverified_opaque", r"/\ (~opaque \/ verified)", r"/\ TRUE", "OpaqueVerified"),
            ("auto_retire_right", "right'=right", "right'=0", "SameRight"),
            ("auto_early_resume", r'/\ state="CompactReconciling" /\ reconciled /\ durable', r'/\ state="CompactReconciling" /\ durable', "ResumedAfterArchive"),
            ("auto_submit_after_stop", r"/\ (~needed \/ kept \/ resumed) /\ ~stopped", r"/\ (~needed \/ kept \/ resumed)", "NoEarlySubmit"),
        ):
            source = model.read_text()
            assert source.count(before) == 1, name
            mutant = work / name
            mutant.mkdir()
            module = mutant / model.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)

    def check_count(work):
        model = SPEC / "DialogueCountSafety.tla"
        check(model, "dialogue_count", True)
        for name, before, after, invariant in (
            ("count_early_verdict", r'/\ state="CountJoining" /\ joined', r'/\ state="CountJoining"', "VerifiedAfterJoin"),
            ("count_stale_right", r'/\ state="Prepared" /\ bound=revision /\ ~stopped', r'/\ state="Prepared" /\ ~stopped', "NoStaleSubmission"),
            ("count_accept_failure", r'/\ state="Preparing" /\ verified /\ bound=revision', r'/\ state="Preparing" /\ bound=revision', "NoFailedSubmission"),
            ("count_submit_after_stop", r'/\ state="Prepared" /\ bound=revision /\ ~stopped', r'/\ state="Prepared" /\ bound=revision', "NoStoppedSubmission"),
        ):
            source = model.read_text()
            assert source.count(before) == 1, name
            mutant = work / name
            mutant.mkdir()
            module = mutant / model.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)

    def check_active_tail(work):
        model = SPEC / "ActiveTailCompactSafety.tla"
        check(model, "active_tail_compact")
        for name, before, after, invariant in (
            ("active_tail_stale_stage", r"/\ captured#0 /\ captured=right", r"/\ captured#0", "StagedExact"),
            ("active_tail_stale_install", r"/\ captured=staged /\ staged=right", r"/\ captured=staged", "ExactInstall"),
            ("active_tail_retired_right", "right'=IF closed>0 THEN right+1 ELSE right", "right'=0", "RightRetained"),
            ("active_tail_stale_token", "THEN right+1 ELSE right", "THEN right ELSE right", "RightRetained"),
            ("active_tail_replay", "kept'=pending", "kept'=closed+pending", "FenceExact"),
            ("active_tail_drop_pending", "kept'=pending", "kept'=0", "FenceExact"),
            ("active_tail_early_reconcile", r"/\ installed /\ durable /\ ~reconciled", r"/\ installed /\ ~reconciled", "ReconciledDurable"),
            ("active_tail_early_advance", r"/\ installed /\ reconciled /\ ~advanced", r"/\ installed /\ ~advanced", "AdvanceAfterReconcile"),
        ):
            source = model.read_text()
            assert source.count(before) == 1, name
            mutant = work / name
            mutant.mkdir()
            module = mutant / model.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant)

    def check_cold_roster(work):
        roster = SPEC / "ColdRosterIntroductionSafety.tla"
        check(roster, "cold_roster_introduction")
        for name, before, after, invariant in (
            ("cold_roster_wrong_fingerprint", r"/\ authenticated /\ digest=source", r"/\ authenticated", "ExactSource"),
            ("cold_roster_untrusted_introduction", r"(source \in Prior /\ trusted)", r"(source \in Prior)", "TrustedIntroduction"),
            ("cold_roster_unknown_module", r"(source \in Prior /\ trusted)", r"(trusted)", "TrustedIntroduction"),
            ('cold_roster_replace_existing', 'IF accepted\' /\\ "execution" \\in source THEN priorClock ELSE 0', "IF accepted' THEN 0 ELSE 0", 'ExistingPreserved'),
            ('cold_roster_fabricated_input', 'IF accepted\' /\\ "execution" \\in source THEN priorClock ELSE 0', 'IF accepted\' /\\ "execution" \\in source THEN priorClock ELSE 1', 'NoFabricatedHistory'),
            ('cold_roster_unsaved_publication', '/\\ last\'="prepare"', '/\\ last\'="prepare" /\\ saved\'=TRUE', 'OnlyActualSave'),
        ):
            source = roster.read_text()
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / roster.name
            altered = source.replace(before, after, 1)
            if name == "cold_roster_unsaved_publication":
                altered = altered.replace("ordinary,durable,durableClock,saved,repairRequired,repaired>>", "ordinary,durable,durableClock,repairRequired,repaired>>", 1)
            module.write_text(altered)
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant)

    def check_local_text(work):
        local_text_phase = SPEC / "LocalResidentTextPhase.tla"
        local_text_emitter = work / "local-text-phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="local_resident_text_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", local_text_emitter)
        run(sys.executable, tool, "generate", "--emitter", local_text_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Closed"}')
        check(local_text_phase, "local_text_phase")
        local_text = SPEC / "LocalResidentTextSafety.tla"
        check(local_text, "local_text", local_text_phase)
        for name, before, after, invariant in (
            ("local_text_wrong_route", r"candidate=route /\ claimed'=candidate", r"claimed'=candidate", "ExactRoute"),
            ("local_text_duplicate_reply", r"/\ Exact /\ ~terminal", r"/\ Exact", "OneTerminal"),
            ("local_text_offer_after_stop", r'/\ state="Serving" /\ route=0', r'/\ state \in {"Serving","Draining"} /\ route=0', "NoOfferAfterStop"),
            ("local_text_close_before_output", r'/\ route=0 /\ output=0 /\ Next', r'/\ route=0 /\ Next', "CloseDrains"),
            ("local_text_control_text_reply", r'/\ kind="text" /\ Exact /\ ~terminal', r'/\ Exact /\ ~terminal', "ControlNoTextReply"),
            ("local_text_close_before_control", r'/\ route=0 /\ output=0 /\ Next', r'/\ (route=0 \/ kind="control") /\ output=0 /\ Next', "ControlDrains"),
            ("local_text_root_early", r'/\ state="Closed" /\ joined /\ loan', r'/\ loan', "RootUntilPhysicalJoin"),
        ):
            source = local_text.read_text()
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / local_text.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, local_text_phase, invariant)
        preview = SPEC / "LocalResidentPreviewSafety.tla"
        check(preview, "local_text_preview", local_text_phase)
        for name, before, after, invariant in (
            ("local_preview_wrong_route", r"observed=route /\ claimed'=observed", r"claimed'=observed", "ExactRoute"),
            ("local_preview_after_pause", r'/\ ~paused /\ batch="none" /\ Len(prefix)<2', r'/\ batch="none" /\ Len(prefix)<2', "NoPreviewAfterPause"),
            ("local_preview_counts_terminal", r'/\ UNCHANGED <<state,event,route,next,paused,terminal,attempts,canonical,presented,joined>>',
             r"/\ attempts'=[attempts EXCEPT ![route]=@+1] /\ UNCHANGED <<state,event,route,next,paused,terminal,canonical,presented,joined>>", "PreviewNotTerminal"),
            ("local_preview_prefix_mismatch", r"/\ PrefixOf(prefix,canonical')", r"/\ TRUE", "CanonicalExactlyOnce"),
            ("local_preview_close_before_join", r'/\ route=0 /\ batch="none" /\ Next', r'/\ route=0 /\ Next', "DrainBeforeClose"),
        ):
            source = preview.read_text()
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / preview.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, local_text_phase, invariant)

        side = SPEC / "LocalResidentSideSafety.tla"
        check(side, "local_text_side", local_text_phase)
        for name, before, after, invariant in (
            ("local_side_wrong_main", r"observed=main /\ claimed'=observed", r"claimed'=observed", "ExactMain"),
            ("local_side_wrong_side", r"observed=side /\ claimed'=observed", r"claimed'=observed", "ExactSide"),
            ("local_side_overtake", r'/\ state="Serving" /\ main=0 /\ side=0', r'/\ state="Serving" /\ main=0', "NoOvertake"),
            ("local_side_control_overlap", r'/\ side=0 /\ kind#"control"', r'/\ side=0', "Exclusive"),
            ("local_side_early_terminal", r'/\ side#0 /\ side \notin awaits', r'/\ side#0', "JoinedBeforeTerminal"),
            ("local_side_interrupt_precedence", r"claimed'=(IF main#0 THEN main ELSE side)", r"claimed'=(IF side#0 THEN side ELSE main)", "InterruptMainFirst"),
            ("local_side_early_close", r'/\ main=0 /\ side=0 /\ physical={} /\ Next', r'/\ main=0 /\ physical={} /\ Next', "DrainBeforeClose"),
        ):
            source = side.read_text()
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / side.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, local_text_phase, invariant)

        configuration = SPEC / "LocalResidentConfigurationSafety.tla"
        check(configuration, "local_text_configuration", local_text_phase)
        for name, before, after, invariant in (
            ("local_configuration_without_pin", r"route'=next /\ pin'=next", r"route'=next /\ pin'=0", "PinUntilReceipt"),
            ("local_configuration_wrong_ticket", r"ticket=route /\ observed'=ticket", r"observed'=ticket", "ExactReceipt"),
            ("local_configuration_cache_overlap", r"""(kind'="cache" => main="none")""", r"TRUE", "CacheExclusive"),
            ("local_configuration_identity_overlap", r"""(kind'="identity" => main#"profile")""", r"TRUE", "IdentityExclusive"),
            ("local_configuration_human_overtake", r'/\ state="Serving" /\ main="none" /\ route=0', r'/\ state="Serving" /\ main="none"', "NoHumanOvertake"),
            ("local_configuration_early_settle", r'/\ route#0 /\ ~pending /\ pin=route', r'/\ route#0 /\ pin=route', "SettleAfterReceipt"),
            ("local_configuration_close_before_output", r'/\ pin=0 /\ output={} /\ Next', r'/\ pin=0 /\ Next', "DrainBeforeClose"),
            ("local_configuration_root_before_socket", r'/\ humanJoined /\ configJoined /\ Next', r'/\ humanJoined /\ Next', "RootAfterBothJoined"),
        ):
            source = configuration.read_text()
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / configuration.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, local_text_phase, invariant)

        user_route = SPEC / "LocalResidentUserRouteSafety.tla"
        check(user_route, "local_user_route", local_text_phase)
        for name, before, after, invariant in (
            ("local_user_route_wrong_receipt", r"candidate=route /\ observed'=candidate", r"observed'=candidate", "ExactReceipt"),
            ("local_user_route_after_stop", r'/\ state="Serving" /\ route=0 /\ next<=Limit', r'/\ state \in {"Serving","Draining"} /\ route=0 /\ next<=Limit', "NoOfferAfterStop"),
            ("local_user_route_overtake", r'/\ state="Serving" /\ route=0 /\ next<=Limit', r'/\ state="Serving" /\ next<=Limit', "NoOvertake"),
            ("local_user_route_early_dispatch", r'/\ state="Serving" /\ route#0 /\ receipt="ok"', r'/\ state="Serving" /\ route#0', "NoDispatchBeforeSave"),
            ("local_user_route_dispatch_after_stop", r'/\ state="Serving" /\ route#0 /\ receipt="ok"', r'/\ route#0 /\ receipt="ok"', "NoDispatchAfterStop"),
            ("local_user_route_redirect", "acted'=IF target=live THEN target ELSE 0", "acted'=live", "NoRedirect"),
            ("local_user_route_early_close", '/\\ route=0 /\\ Next /\\ event\'="Close"', '/\\ Next /\\ event\'="Close"', "DrainBeforeClose"),
        ):
            source = user_route.read_text()
            assert source.count(before) == 1, name
            mutant = work / name
            mutant.mkdir()
            module = mutant / user_route.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, local_text_phase, invariant)


    def check_resident_control(work):
        phase = SPEC / "HumanResidentControlPhase.tla"
        emitter = work / "resident-control-phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="human_resident_control_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", '{"Closed"}')
        check(phase, "resident_control_phase")
        safety = SPEC / "HumanResidentControlSafety.tla"
        check(safety, "resident_control", phase)
        for name, before, after, invariant in (
            ("resident_control_wrong_scope", r"/\ caller'=scope /\ priorScope'=scope", r"/\ priorScope'=scope", "ExactScope"),
            ("resident_control_duplicate_confirm", r"""/\ permit'=0 /\ last'="confirm" """.rstrip(), r"""/\ permit'=permit /\ last'="confirm" """.rstrip(), "OneConfirm"),
            ("resident_control_stale_recipe", r"""/\ recipe' \in {active,"none"} /\ last'="rebind" """.rstrip(), r"""/\ recipe'=recipe /\ last'="rebind" """.rstrip(), "IdleRecipe"),
            ("resident_control_early_ordinary", r'/\ state="Idle" /\ ~stopping /\ recipe=active', r'/\ state#"Closed" /\ ~stopping /\ recipe=active', "NoOrdinaryDuringControl"),
        ):
            source = safety.read_text()
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, phase, invariant)
        profile = SPEC / "HumanResidentProfileSafety.tla"
        check(profile, "resident_profile", phase)
        for name, before, after, invariant in (
            ("resident_profile_wrong_receipt", r"observed=ticket /\ claimed'=observed", r"claimed'=observed", "ExactProfileReceipt"),
            ("resident_profile_submit_without_profile", r'/\ ticket=0 /\ valid /\ claimed=expected', r'/\ TRUE', "ProfileBeforeSubmission"),
            ("resident_profile_failure_mutates_epoch", r"""/\ UNCHANGED <<ticket,expected,claimed,serial,valid,epoch,recipeEpoch,closing>>""",
             r"""/\ epoch'=epoch+1 /\ UNCHANGED <<ticket,expected,claimed,serial,valid,recipeEpoch,closing>>""", "RejectedProfilePreservesEpoch"),
            ("resident_profile_stale_epoch", r"/\ recipeEpoch' \in {epoch,0}", r"/\ recipeEpoch'=recipeEpoch", "IdleRecipeEpoch"),
        ):
            source = profile.read_text()
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / profile.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, phase, invariant)
        menu = SPEC / "HumanModelMenuSafety.tla"
        check(menu, "resident_model_menu", phase)
        for name, before, after, invariant in (
            ("resident_menu_old_revision", r"/\ requested'=card /\ expected'=card", r"/\ expected'=card", "ExactMenuRevision"),
            ("resident_menu_wrong_scope", r"/\ caller'=scope /\ expectedScope'=scope", r"/\ expectedScope'=scope", "ExactMenuScope"),
            ("resident_menu_old_generation", r"/\ cardGeneration=generation", "", "ExactMenuGeneration"),
            ("resident_menu_expired", r"/\ ~expired /\ cardGeneration=generation", r"/\ cardGeneration=generation", "NotExpired"),
        ):
            source = menu.read_text()
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / menu.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION MenuSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, phase, invariant)
        card = SPEC / "HumanResetCardSafety.tla"
        check(card, "resident_reset_card", phase)
        for name, before, after, invariant in (
            ("resident_reset_card_old_revision", r"/\ selected'=card /\ expected'=card", r"/\ expected'=card", "ExactRevision"),
            ("resident_reset_card_wrong_scope", r"/\ caller'=scope /\ expectedScope'=scope", r"/\ expectedScope'=scope", "ExactCardScope"),
            ('resident_reset_card_cancel_commits', 'IF action\'="confirm" THEN "ProfileQuery" ELSE "DiscardReset"', '"ProfileQuery"', 'CancelNeverResets'),
            ('resident_reset_card_retires_without_join', '/\\ domain\'=FALSE /\\ last\'="finish"', '/\\ domain\'=domain /\\ last\'="finish"', 'JoinedBeforeReady'),
        ):
            source = card.read_text()
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / card.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION CardSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, phase, invariant)
        reset = SPEC / "HumanResidentResetSafety.tla"
        check(reset, "resident_reset", phase)
        for name, before, after, invariant in (
            ("resident_reset_wrong_scope", r"/\ caller'=scope /\ priorScope'=scope", r"/\ priorScope'=scope", "ExactScope"),
            ("resident_reset_duplicate_confirmation", r"/\ used'=[used EXCEPT ![permit]=@+1] /\ permit'=0",
             r"/\ used'=[used EXCEPT ![permit]=@+1] /\ permit'=permit", "OneConfirmation"),
            ("resident_reset_without_profile", r"/\ profileJoined /\ profileValid /\ domainPermit=claim", r"/\ domainPermit=claim", "ProfileBeforeReset"),
            ("resident_reset_stale_recipe", r"/\ recipeEpoch'=(IF selected THEN epoch ELSE 0)", r"/\ recipeEpoch'=recipeEpoch", "IdleRecipe"),
            ("resident_reset_unresolved_recipe", r"/\ recipeEpoch'=0 /\ unresolved'=TRUE", r"/\ recipeEpoch'=recipeEpoch /\ unresolved'=TRUE", "UnresolvedCannotClaimRecipe"),
            ("resident_reset_unselected_ordinary", r"/\ ~unresolved /\ selected /\ recipeEpoch=epoch", r"/\ ~unresolved", "NoOrdinaryWithoutModel"),
        ):
            source = reset.read_text()
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / reset.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, phase, invariant)
        refresh = SPEC / "HumanResidentRefreshSafety.tla"
        check(refresh, "resident_refresh", phase)
        for name, before, after, invariant in (
            ("resident_refresh_release_early", r"/\ held'=TRUE /\ joined'=FALSE", r"/\ held'=FALSE /\ joined'=FALSE", "SourceLeaseUntilJoin"),
            ("resident_refresh_without_source", r"/\ joined /\ valid /\ ~held /\ Next", r"/\ Next", "SourceBeforeCandidate"),
            ("resident_refresh_stale_generation", r"/\ effectGen'=controllerGen /\ recipeGen'=(IF selected THEN modelGen ELSE 0)",
             r"/\ effectGen'=effectGen /\ recipeGen'=(IF selected THEN modelGen ELSE 0)", "IdleGeneration"),
            ("resident_refresh_stale_recipe", r"recipeGen'=(IF selected THEN modelGen ELSE 0)", r"recipeGen'=recipeGen", "IdleRecipe"),
            ("resident_refresh_unready_recipe", r"/\ recipeGen'=0 /\ unresolved'=TRUE", r"/\ recipeGen'=recipeGen /\ unresolved'=TRUE", "UnresolvedHasNoRecipe"),
            ("resident_refresh_unselected_ordinary", r"/\ ~unresolved /\ selected /\ recipeGen=modelGen /\ effectGen=modelGen",
             r"/\ ~unresolved", "NoOrdinaryWithoutBinding"),
        ):
            source = refresh.read_text()
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / refresh.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, phase, invariant)

    def check_text_exchange(work):
        join = work / "control-text-join"
        phase = SPEC / "ControlTextJoinPhase.tla"
        safety = SPEC / "ControlTextJoinSafety.tla"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="control_text_join.inc"', jacquard / "tools/emit_tla.cpp", "-o", join)
        run(sys.executable, tool, "generate", "--emitter", join, "--output", SPEC, "--check", "--terminals", '{"Joined"}')
        check(phase, "control_text_join")
        check(safety, "control_text_join_safety", phase)
        for event in ("Action", "Watcher"):
            name = "premature_release_" + event
            mutant = work / name
            mutant.mkdir()
            module = mutant / safety.name
            module.write_text(safety.read_text().replace("(state' # \"Joined\")", f'(event\' # "{event}")'))
            module.with_suffix(".cfg").write_text("SPECIFICATION SafetySpec\nINVARIANT BothReceipts\nCHECK_DEADLOCK FALSE\n")
            check(module, name, phase, "BothReceipts")

        emitter = work / "text-exchange"
        relation = SPEC / "TextExchangePhase.tla"
        model = SPEC / "TextExchangeSafety.tla"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="text_exchange_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC, "--check", "--terminals", '{"Closed"}')
        check(relation, "text_exchange_phase")
        check(model, "text_exchange_safety", relation)
        for name, old, new, invariant in (
            ("unbound_text", " = \"Admit\" /\\ granted", " = \"Admit\"", "GrantRequired"),
            ("stale_text_ack", "ack' = reads", "TRUE", "ExactReceipt"),
            ("unsettled_text_close", "failed' = (event' = \"Fail\")", "failed' = FALSE", "JoinAfterSettlement"),
        ):
            source = model.read_text()
            if source.count(old) != 1:
                raise ValueError(f"expected exact mutation target: {old!r}")
            mutant = work / name
            mutant.mkdir()
            module = mutant / model.name
            module.write_text(source.replace(old, new, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, relation, invariant)

    with tempfile.TemporaryDirectory(prefix="pal-dialogue-tlc-") as temp:
        work = Path(temp)
        if args.text_exchange_only:
            check_text_exchange(work)
            return 0
        if args.auto_compact_only:
            emitter = work / "auto-phase"
            run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
                '-DSM_DEF="dialogue_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
            run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC, "--check", "--terminals", '{"Closed"}')
            check(phase, "auto_phase")
            check_auto_compact(work)
            check_count(work)
            return 0
        if args.active_tail_only:
            check_active_tail(work)
            return 0
        if args.cold_roster_only:
            check_cold_roster(work)
            return 0
        if args.local_text_only:
            check_local_text(work)
            return 0
        if args.resident_control_only:
            check_resident_control(work)
            return 0
        emitter = work / "phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="dialogue_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", '{"Closed"}')
        check(phase, "phase")
        check(safety, "safety", True)
        check_cache_turn(work)
        check_reference_retirement(work)
        effect_binding = SPEC / "DialogueEffectBindingSafety.tla"
        program_phase = SPEC / "TurnProgramPhase.tla"
        check(effect_binding, "effect_binding", [phase, program_phase])
        for name, before, after, invariant in (
            ("effect_binding_wrong_ticket", r"/\ ticket=pending /\ claimed'=ticket",
             r"/\ claimed'=ticket", "ExactJoin"),
            ("effect_binding_reply_before_round", r'domain="RoundSettled" /\ roundSeen /\ ' + "pe'=\"ReplyReady\"",
             "pe'=\"ReplyReady\"", "ReplyPhaseSealed"),
            ("effect_binding_release_before_close", r'/\ (closed \/ (~opened /\ domain="Ready"))',
             r"/\ TRUE", "ReleaseAfterClose"),
        ):
            source = effect_binding.read_text()
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / effect_binding.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, [phase, program_phase], invariant)
        check_text_exchange(work)
        side_phase = SPEC / "SideQuestionPhase.tla"
        side_emitter = work / "side-phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="side_question_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", side_emitter)
        run(sys.executable, tool, "generate", "--emitter", side_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Faulted"}')
        check(side_phase, "side_phase")
        transient = SPEC / "DialogueTransientSafety.tla"
        check(transient, "transient", side_phase)
        for name, before, after, invariant in (
            ("transient_measure_submits", r"/\ measured /\ ~measureOnly /\ ~stopped", r"/\ measured /\ ~stopped", "NoSubmissionOnMeasure"),
            ("transient_without_join", r"/\ accepted'= (joined /\ terminal /\ ~stopped)", r"/\ accepted'=TRUE", "ExactPhysicalFinish"),
            ("transient_history_write", r"/\ UNCHANGED <<historyWrites,checkpointWrites>>",
             r"/\ historyWrites'=historyWrites+1 /\ UNCHANGED checkpointWrites", "NoPublication"),
        ):
            source = transient.read_text()
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / transient.name
            module.write_text(source.replace(before, after, 1))
            (mutant / transient.with_suffix(".cfg").name).write_text(
                f"SPECIFICATION SideSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, side_phase, invariant)
        parallel = SPEC / "DialogueParallelSideSafety.tla"
        check(parallel, "parallel_side", [phase, side_phase])
        for name, before, after, invariant in (
            ("parallel_wrong_side_ticket", r"/\ ticket=sideCredit /\ claimed'=ticket", r"/\ claimed'=ticket", "ExactSide"),
            ("parallel_exclusive_overlap", r'/\ main="Ready" /\ side="Idle" /\ mainCredit=NoTicket /\ sideCredit=NoTicket',
             r'/\ main="Ready" /\ mainCredit=NoTicket', "ExclusiveSeparated"),
        ):
            source = parallel.read_text()
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / parallel.name
            module.write_text(source.replace(before, after, 1))
            (mutant / parallel.with_suffix(".cfg").name).write_text(
                f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, [phase, side_phase], invariant)
        source = safety.read_text()
        for name, before, after, invariant in (
            ("wrong_ticket", r"/\ ticket=pending /\ claimed'=ticket", r"/\ claimed'=ticket", "ExactJoin"),
            ("wrong_domain_ticket", r"/\ ticket=permit /\ claimedPermit'=ticket", r"/\ claimedPermit'=ticket", "ExactPermit"),
            ("stale_preparation", r"/\ observedRevision=revision /\ ~stopped", r"/\ ~stopped", "NoStalePreparation"),
            ("preflight_after_stop", r'/\ state \in {"OpenedRecord","OpeningSettled"} /\ ~stopped', r'/\ state \in {"OpenedRecord","OpeningSettled"}', "NoPreflightAfterStop"),
            ("open_after_stop", r"/\ observedRevision=revision /\ ~stopped", r"/\ observedRevision=revision", "NoOpenAfterStop"),
            ("draft_without_join", r"/\ joined /\ terminal /\ ~stopped", r"/\ ~stopped", "DraftAfterJoin"),
            ("accept_after_stop", r'/\ state="Draft" /\ ~stopped /\ next<=Limit', r'/\ state="Draft" /\ next<=Limit', "AcceptedAfterJoin"),
            ("round_save_without_accept", r'/\ state="ClosingRecord" /\ accepted /\ ~closed /\ next<Limit' + "\n" + r"  /\ ClaimPermit", r'/\ state="ClosingRecord" /\ ~closed /\ next<Limit' + "\n" + r"  /\ ClaimPermit", "RoundAfterAcceptance"),
            ("save_without_close", r"/\ closed /\ pending=0 /\ ~stream /\ Next", r"/\ pending=0 /\ ~stream /\ Next", "SaveAfterClose"),
        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / safety.name
            module.write_text(source.replace(before, after, 1))
            (mutant / safety.with_suffix(".cfg").name).write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        refresh = SPEC / "DialogueCatalogueRefreshSafety.tla"
        check(refresh, "catalogue_refresh", True)
        source = refresh.read_text()
        for name, before, after, invariant in (
            ("refresh_unchecked", r"/\ valid /\ keepsActive /\ keepsEffort /\ checked",
             r"/\ valid /\ keepsActive /\ keepsEffort", "PublicationAdmitted"),
            ("refresh_removed_active", r"/\ valid /\ keepsActive /\ keepsEffort /\ checked",
             r"/\ valid /\ keepsEffort /\ checked", "PreservesActive"),
            ("refresh_changed_effort", r"/\ valid /\ keepsActive /\ keepsEffort /\ checked",
             r"/\ valid /\ keepsActive /\ checked", "PreservesEffort"),
            ("refresh_stale_generation", "sessionGeneration'=generation", "sessionGeneration'=sessionGeneration", "GenerationJoined"),
            ("refresh_unobserved_ready", r"ready'=(settingsSame /\ (published \/ effectSafe))",
             "ready'=TRUE", "ReadyAfterSettingsGuard"),
        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / refresh.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        control = SPEC / "DialogueControlSafety.tla"
        check(control, "control", True)
        source = control.read_text()
        for name, before, after, invariant in (
            ("wrong_confirmation", r"/\ token=permit /\ claimed'=token", r"/\ claimed'=token", "ExactConfirmation"),
            ("incompatible_confirmation", "permit'=(IF eligible THEN pending ELSE 0)", "permit'=pending", "EligiblePermit"),
            ("stale_turn_advice", r"/\ permit'=0 /\ revision'=revision+1", r"/\ UNCHANGED permit /\ revision'=revision+1", "CurrentPermit"),
            ("advice_writes_setting", r"UNCHANGED <<eligible,target,active,observed,revision,authorization,claimed>>",
             r"active'=1-active /\ UNCHANGED <<eligible,target,observed,revision,authorization,claimed>>", "NoAdviceWrite"),
        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / control.name
            module.write_text(source.replace(before, after, 1))
            (mutant / control.with_suffix(".cfg").name).write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        compact = SPEC / "DialogueCompactSafety.tla"
        check(compact, "compact", True)
        source = compact.read_text()
        for name, before, after, invariant in (
            ("compact_wrong_ticket", r"/\ ticket=pending /\ claimed'=ticket", r"/\ claimed'=ticket", "ExactJoin"),
            ("compact_archive_before_join", r"/\ joined /\ terminal /\ candidate", r"/\ TRUE", "ArchiveAfterJoin"),
            ("compact_install_without_stage", r"/\ staged /\ candidate /\ joined", r"/\ candidate /\ joined", "InstallAfterStage"),
            ("compact_install_without_modules", r"/\ staged /\ candidate /\ joined /\ modulesPrepared", r"/\ staged /\ candidate /\ joined", "InstallAfterModules"),
            ("compact_reconcile_without_save", r"/\ installed /\ durable", r"/\ installed", "ReconcileAfterSave"),
            ("compact_early_ready", r'/\ (state="CompactReconciling" => reconciled)', r"/\ TRUE", "NoPrematureReady"),
        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / compact.name
            module.write_text(source.replace(before, after, 1))
            (mutant / compact.with_suffix(".cfg").name).write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        reset = SPEC / "DialogueResetSafety.tla"
        check(reset, "reset", True)
        source = reset.read_text()
        for name, before, after, invariant in (
            ("reset_wrong_confirmation", r"/\ confirm=offer", r"/\ TRUE", "AuthorizedSubmit"),
            ("reset_expired_confirmation", r"/\ offer#0 /\ alive /\ rev=offeredRev", r"/\ offer#0 /\ rev=offeredRev", "AuthorizedSubmit"),
            ("reset_stale_confirmation", r"/\ alive /\ rev=offeredRev /\ next<=Limit", r"/\ alive /\ next<=Limit", "AuthorizedSubmit"),
            ("reset_wrong_join", r"/\ claim=pending /\ claimed'=claim", r"/\ claimed'=claim", "ExactJoin"),
            ("reset_publish_unverified", r"/\ published'=saved /\ pending'=0", r"/\ published'=TRUE /\ pending'=0", "KnownPublication"),
            ("reset_ready_without_archive", r'IF saved /\ archive THEN "Finish"', r'IF saved THEN "Finish"', "ReadyAfterArchive"),
        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / reset.name
            module.write_text(source.replace(before, after, 1))
            (mutant / reset.with_suffix(".cfg").name).write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        restore_archive = SPEC / "DialogueRestoreArchiveSafety.tla"
        check(restore_archive, "restore_archive", True)
        source = restore_archive.read_text()
        for name, before, after, invariant in (
            ("restore_archive_wrong_ticket", r"/\ ticket=pending /\ claimed'=ticket", r"/\ claimed'=ticket", "ExactJoin"),
            ("restore_archive_legacy", r"/\ observed /\ current /\ Arm", r"/\ observed /\ Arm", "ArchiveFromCurrent"),
            ("restore_archive_skip_current", r"/\ observed /\ ~current", r"/\ observed", "ReadyAfterRecovery"),
            ("restore_archive_unprepared_direct", r"/\ observed /\ ~current /\ modulesPrepared", r"/\ observed /\ ~current", "ReadyAfterRecovery"),
            ("restore_archive_unprepared_reconcile", r"/\ modulesPrepared /\ observed /\ current /\ Arm", r"/\ observed /\ current /\ Arm", "ArchiveFromCurrent"),
            ("restore_active_skip_save", r"/\ (~active \/ saved)", r"/\ TRUE", "RecoveryBeforeArchive"),
            ("restore_active_direct_ready", r"/\ modulesPrepared /\ ~active", r"/\ modulesPrepared", "RecoveryBeforeReady"),
            ("restore_archive_early_ready", r"/\ pending=0 /\ reconciled", r"/\ pending=0", "ReadyAfterRecovery"),
        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / restore_archive.name
            module.write_text(source.replace(before, after, 1))
            (mutant / restore_archive.with_suffix(".cfg").name).write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        opaque = SPEC / "DialogueOpaqueSafety.tla"
        check(opaque, "opaque", True)
        source = opaque.read_text()
        for name, before, after, invariant in (
            ("opaque_wrong_ticket", r"/\ ticket=pending /\ claimed'=ticket", r"/\ claimed'=ticket", "ExactJoin"),
            ("opaque_live_carrier_advance", r"/\ attempt /\ ~failed /\ ~carrier /\ ~credit",
             r"/\ attempt /\ ~failed /\ ~credit", "NoAdvanceWithCarrier"),
            ("opaque_archive_without_final", r"/\ candidate /\ ~attempt /\ ~carrier", r"/\ ~carrier", "ArchiveAfterFinal"),
            ("opaque_ready_with_attempt", r"/\ pending=0 /\ ~attempt /\ ~carrier /\ Next",
             r"/\ pending=0 /\ ~carrier /\ Next", "ReadyAfterSettlement"),
        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / opaque.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        mutant = work / "opaque_duplicate_submit"
        mutant.mkdir()
        module = mutant / opaque.name
        before = r"/\ progress=1 /\ submitted=0 /\ ~carrier"
        guard = r"/\ attempt /\ credit /\ submitted=0 /\ ~carrier /\ ~failed"
        assert source.count(before) == source.count(guard) == 1
        module.write_text(source.replace(before, r"/\ progress=1 /\ ~carrier", 1).replace(
            guard, r"/\ attempt /\ credit /\ ~carrier /\ ~failed", 1))
        module.with_suffix(".cfg").write_text("SPECIFICATION SafetySpec\nINVARIANT SingleSubmission\nCHECK_DEADLOCK FALSE\n")
        check(module, mutant.name, True, "SingleSubmission")
        handoff = SPEC / "DialogueHandoffSafety.tla"
        check(handoff, "handoff", True)
        source = handoff.read_text()
        for name, before, after, invariant in (
            ("handoff_wrong_confirmation", r"/\ token=permit /\ claimed'=token", r"/\ claimed'=token", "ExactConfirmation"),
            ("handoff_stale_source", r'/\ sourceCurrent /\ last' + "'=\"bound\"", r'/\ last' + "'=\"bound\"", "SourceBeforeCompact"),
            ("handoff_archive_without_join", r'/\ joined /\ Next /\ event' + "'=\"ArchiveCompact\"", r'/\ Next /\ event' + "'=\"ArchiveCompact\"", "JoinedBeforeInstall"),
            ("handoff_advice_before_reconcile", r"/\ installed /\ durable /\ reconciled", r"/\ installed /\ durable", "DurableBeforeAdvice"),
            ("handoff_select_without_fresh_fit", r"/\ targetCurrent /\ fits", r"/\ targetCurrent", "FreshBeforeSelect"),
        ):
            # The last guard is a standalone line; other occurrences belong to invariants.
            assert before in source
            mutant = work / name
            mutant.mkdir()
            module = mutant / handoff.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        fixed_commit = SPEC / "DialogueFixedCommitSafety.tla"
        check(fixed_commit, "fixed_commit", True)
        source = fixed_commit.read_text()
        for name, before, after, invariant in (
            ("fixed_restore_db", r"/\ live'=durable", r"/\ live'=db", "BeforeInstall"),
            ("fixed_stage_db", r"/\ staged'=candidate", r"/\ staged'=db", "StagedExact"),
            ("fixed_install_db", r"/\ live'=staged", r"/\ live'=db", "InstalledExact"),
            ("fixed_unjoined_save", r'/\ live=durable /\ Next /\ event' + "'=\"ReconcileCompact\"",
             r'/\ Next /\ event' + "'=\"ReconcileCompact\"", "BeforeInstall"),
            ("fixed_generation_db", r"/\ used'=live", r"/\ used'=db", "GenerationExact"),
        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / fixed_commit.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        # Verify the actual generated model-host compact phase as well
        # for the new standalone fixed-successor identity invariant.
        compact_phase = SPEC / "CompactAdmissionPhase.tla"
        compact_emitter = work / "compact-phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{SPEC.parent / 'model'}",
            '-DSM_DEF="compact_admission_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", compact_emitter)
        run(sys.executable, tool, "generate", "--emitter", compact_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Complete", "Refused"}')
        check(compact_phase, "compact_phase")
        for name in ("CompactAdmissionSafety", "CompactEvidenceSafety", "CompactCountOwnership", "CompactPhysicalJoinSafety"):
            check(SPEC / f"{name}.tla", name, compact_phase)
        fixed = SPEC / "CompactFixedSuccessorSafety.tla"
        check(fixed, "fixed_successor", compact_phase)
        source = fixed.read_text()
        for name, before, after, invariant in (
            ("fixed_wrong_start", r"/\ offered=fixed /\ claimed'=offered", r"/\ claimed'=offered", "ExactStart"),
            ("fixed_wrong_successor", r"/\ preamble=fixed /\ built'=preamble", r"/\ built'=preamble", "ExactSuccessor"),
            ("fixed_wrong_count", r"/\ receipt=built /\ counted'=receipt", r"/\ counted'=receipt", "ExactCount"),
            ("fixed_early_count", r"/\ joined /\ counted#0", r"/\ TRUE", "PublicationAfterCount"),
        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / fixed.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, compact_phase, invariant)
        ingress_phase = SPEC / "DialogueIngressPhase.tla"
        ingress_emitter = work / "ingress-phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="dialogue_ingress_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", ingress_emitter)
        run(sys.executable, tool, "generate", "--emitter", ingress_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Closed"}')
        check(ingress_phase, "ingress_phase")
        ingress = SPEC / "DialogueIngressSafety.tla"
        check(ingress, "ingress_safety", ingress_phase)
        source = ingress.read_text()
        for name, before, after, invariant in (
            ("ingress_resume_full", r'/\ Len(queue)<Capacity /\ Next /\ event' + "'=\"Resume\"",
             r'/\ Next /\ event' + "'=\"Resume\"", "ReadingHasRoom"),
            ("ingress_wrong_fifo", "taken'=Append(taken,Head(queue))", "taken'=Append(taken,queue[Len(queue)])", "FIFO"),
            ("ingress_overlapping_turn", r"/\ ~busy /\ Len(queue)>0", r"/\ Len(queue)>0", "NoBusinessOverlap"),
            ("ingress_unjoined_close", r'/\ ~handle /\ ~pending /\ Next /\ event' + "'=\"Joined\"",
             r'/\ Next /\ event' + "'=\"Joined\"", "ClosedPhysically"),
        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / ingress.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, ingress_phase, invariant)
        socket = SPEC / "LocalHumanSocketSafety.tla"
        check(socket, "local_human_socket", ingress_phase)
        source = socket.read_text()
        for name, before, after, invariant in (
            ("socket_wrong_delivery", "delivered'=r", "delivered'=NoRoute", "ExactDelivery"),
            ("socket_reused_scope", "peers'=peers \\cup {scope'}", "peers'=peers \\cup {1}", "ScopeNeverReused"),
            ("socket_unjoined_close", r"/\ ~listener /\ peers={} /\ pending=NoRoute /\ preview=NoRoute /\ interrupt=NoRoute /\ outbox={} /\ Next",
             r"/\ pending=NoRoute /\ preview=NoRoute /\ interrupt=NoRoute /\ outbox={} /\ Next", "ClosedPhysically"),
            ("socket_overlapping_peer", r"/\ \E p \in peers:" + "\n      " + r"/\ ~HasBatch(p)" + "\n      " + r"/\ request'=request+1",
             r"/\ \E p \in peers:" + "\n      " + r"/\ request'=request+1", "NoOverlappingPeerOutput"),
            ("socket_retired_preview_retarget", "Enqueue ==" + "\n  " + r"/\ pending#NoRoute /\ pending.scope \in peers",
             "Enqueue ==" + "\n  " + r"/\ pending#NoRoute", "PinnedRoute"),
            ("socket_foreign_preview", "preview'=pending", "preview'=[scope |-> 0, request |-> pending.request]", "PreviewBound"),
            ("socket_interrupt_reused_request", "interrupt'=[scope |-> p, request |-> request']", "interrupt'=pending", "InterruptBound"),
            ("socket_interrupt_wrong_target", "InterruptAck ==" + "\n  " + r"/\ interrupt#NoRoute" + "\n  " + r"/\ stopTarget' \in {stopTarget,pending}",
             "InterruptAck ==" + "\n  " + r"/\ interrupt#NoRoute" + "\n  " + r"/\ stopTarget'=interrupt", "StopPinned"),

        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / socket.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, ingress_phase, invariant)
        local_parallel = SPEC / "LocalParallelReplySafety.tla"
        check(local_parallel, "local_parallel_reply")
        source = local_parallel.read_text()
        for name, before, after, invariant in (
            ("local_parallel_same_request", 'route EXCEPT !["side"] = <<p,seq\'>>',
             'route EXCEPT !["side"] = route["main"]', "ExactCredits"),
            ("local_parallel_wrong_terminal", r"/\ expected'=route[r] /\ delivered'=route[r]",
             r"/\ expected'=route[r] /\ delivered'=NoRoute", "ExactOutput"),
            ("local_parallel_lost_credit", r"""/\ last'="detach" """ .rstrip() + "\n  " +
             r"/\ UNCHANGED <<route,ready,live,batches,seq,delivered,expected,stopTarget,expectedStop>>",
             r"""/\ last'="detach" /\ route'=[route EXCEPT !["side"]=NoRoute]""" + "\n  " +
             r"/\ UNCHANGED <<ready,live,batches,seq,delivered,expected,stopTarget,expectedStop>>",
             "DetachPreservesCredit"),
            ("local_parallel_wrong_interrupt", r"/\ stopTarget' \in {NoRoute,expectedStop'}",
             r"""/\ stopTarget'=route["control"]""", "ExactInterrupt"),
            ("local_parallel_overtake", r'/\ route["main"]=NoRoute /\ route["side"]=NoRoute /\ route["control"]=NoRoute /\ seq<Limit',
             r'/\ route["main"]=NoRoute /\ route["control"]=NoRoute /\ seq<Limit', "NoOrdinaryOvertake"),
        ):
            assert source.count(before) == 1, (name, before)
            mutant = work / name
            mutant.mkdir()
            module = mutant / local_parallel.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant)
        outbox_phase = SPEC / "SocketOutboxPhase.tla"
        outbox_emitter = work / "socket-outbox-phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="socket_outbox_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", outbox_emitter)
        run(sys.executable, tool, "generate", "--emitter", outbox_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Closed"}')
        check(outbox_phase, "socket_outbox_phase")
        outbox = SPEC / "SocketOutboxSafety.tla"
        check(outbox, "socket_outbox_safety", outbox_phase)
        source = outbox.read_text()
        for name, before, after, invariant in (
            ("outbox_partial_delivered", r'/\ written=total /\ Next /\ event' + "'=\"Deliver\"",
             r'/\ Next /\ event' + "'=\"Deliver\"", "DeliveredAllBytes"),
            ("outbox_discard_receipt", r"/\ taken'=taken+1 /\ receipt'=FALSE" + "\n  " +
             r"/\ UNCHANGED <<accepted,terminal,total,written,handles,kind,seals,sealAt>>",
             r"/\ taken'=taken /\ receipt'=FALSE" + "\n  " +
             r"/\ UNCHANGED <<accepted,terminal,total,written,handles,kind,seals,sealAt>>", "ExactCompletion"),
            ("outbox_unjoined_close", r'/\ handles=0 /\ Next /\ event' + "'=\"Joined\"",
             r'/\ Next /\ event' + "'=\"Joined\"", "ClosedPhysically"),
            ("outbox_drop_accepted", r'/\ state#"Writing" /\ ~receipt /\ Next /\ event' + "'=\"Close\"",
             r'/\ Next /\ event' + "'=\"Close\"", "ClosedReceipts"),
            ("outbox_double_terminal", r'/\ state="Writing" /\ kind="preview" /\ total<Limit',
             r'/\ state="Writing" /\ total<Limit', "TerminalOnce"),
            ("outbox_rewind_seal", r"/\ seals'=seals+1 /\ sealAt'=written" + "\n  " +
             r"/\ UNCHANGED <<state,event,accepted,terminal,taken,written,handles,receipt>>",
             r"/\ seals'=seals+1 /\ sealAt'=written /\ written'=0" + "\n  " +
             r"/\ UNCHANGED <<state,event,accepted,terminal,taken,handles,receipt>>", "SealPreservesProgress"),
        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / outbox.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, outbox_phase, invariant)
        peer = SPEC / "LocalPeerRetirementSafety.tla"
        check(peer, "peer_retirement", [ingress_phase, outbox_phase])
        for name, before, after, invariant in (
            ("peer_input_early_join", r'/\ ih=0 /\ I!Next', r'/\ I!Next', "InputPhysicallyJoined"),
            ("peer_output_early_join", r'/\ oh=0 /\ O!Next', r'/\ O!Next', "OutputPhysicallyJoined"),
            ("peer_early_reap", r'/\ retiring /\ i="Closed" /\ o="Closed"', r'/\ retiring', "SlotRetained"),
            ("peer_early_hub_retire", r'/\ lh=0 /\ slot=0 /\ L!Next', r'/\ lh=0 /\ L!Next', "HubAfterPhysical"),
        ):
            source = peer.read_text()
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / peer.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, [ingress_phase, outbox_phase], invariant)
        check_cold_roster(work)
        check_active_tail(work)
        check_auto_compact(work)
        check_count(work)
        check_local_text(work)
        check_resident_control(work)
        human_phase = SPEC / "HumanSessionPhase.tla"
        human_emitter = work / "human-phase"
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="human_session_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", human_emitter)
        run(sys.executable, tool, "generate", "--emitter", human_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Closed"}')
        check(human_phase, "human_phase")
        human = SPEC / "HumanSessionSafety.tla"
        check(human, "human_safety", human_phase)
        source = human.read_text()
        for name, before, after, invariant in (
            ("human_missing_identity", "prepared'=TRUE", "prepared'=FALSE", "PreparedBeforeUse"),
            ("human_missing_initialization", "initialized'=TRUE", "initialized'=FALSE", "InitializedBeforeReady"),
            ("human_missing_routes", "routes'=TRUE", "routes'=FALSE", "RoutePublished"),
            ("human_unjoined_consume", "active'=FALSE", "active'=TRUE", "CallExclusive"),
            ("human_unwithdrawn_close", "routes'=FALSE /\\ prepared'=FALSE", "routes'=routes /\\ prepared'=FALSE", "ClosedWithdrawn"),
        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / human.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, human_phase, invariant)
        identity = SPEC / "IdentityConfigurationSafety.tla"
        check(identity, "identity_configuration", human_phase)
        source = identity.read_text()
        for name, before, after, invariant in (
            ("identity_untrusted_refresh", r'/\ source="configuration" /\ valid', r'/\ valid', "OnlyTrustedPublication"),
            ("identity_invalid_projection", r'/\ source="configuration" /\ valid', r'/\ source="configuration"', "ValidPublication"),
            ("identity_refresh_epoch", r'/\ UNCHANGED <<state,event,persisted,valid,epoch,committed,candidate,captured,reply,observed>>',
             r"/\ epoch'=persisted /\ UNCHANGED <<state,event,persisted,valid,committed,candidate,captured,reply,observed>>", "EpochCommitted"),
            ("identity_refresh_candidate", r'/\ UNCHANGED <<state,event,persisted,valid,epoch,committed,candidate,captured,reply,observed>>',
             r"/\ candidate'=persisted /\ UNCHANGED <<state,event,persisted,valid,epoch,committed,captured,reply,observed>>", "CandidatePinned"),
            ("identity_inspect_persisted", r"/\ reply'=projection /\ observed'=projection",
             r"/\ reply'=persisted /\ observed'=projection", "InspectExact"),
        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / identity.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, human_phase, invariant)
        unselected = SPEC / "UnselectedModelSafety.tla"
        check(unselected, "unselected_model", human_phase)
        source = unselected.read_text()
        for name, before, after, invariant in (
            ("unselected_dispatch", r"IF active \in roster THEN history+1 ELSE history", "history+1", "NoUnselectedDispatch"),
            ("unselected_refresh_fallback", r"/\ UNCHANGED <<active,durable,history>>",
             r"/\ active'=(IF active=0 THEN 1 ELSE active) /\ UNCHANGED <<durable,history>>", "NoImplicitSelection"),
            ("unselected_refresh_stale", r"/\ generation<2 /\ durable=active",
             r"/\ generation<2", "RefreshExact"),
            ("unselected_confirm_without_permit", r"/\ permit \in roster /\ permitGeneration=generation",
             "", "ConfirmExact"),
        ):
            assert source.count(before) == 1
            mutant = work / name
            mutant.mkdir()
            module = mutant / unselected.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, human_phase, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
