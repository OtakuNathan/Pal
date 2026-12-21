"""Verify native dynamic model publication, admission and reclamation."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile

SPEC = Path(__file__).resolve().parents[3] / "src/spec"
DSL = SPEC.parent / "model"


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

    topologies = (("registry_phase.inc", "ModelRegistryPhase", "Closed"),
                  ("generation_phase.inc", "ModelGenerationPhase", "Reclaimable"))
    modules = [SPEC / (name + ".tla") for _, name, _ in topologies]

    def check(module, name, *, support=False, invariant=None, extra_support=None, heap="128m", timeout=60):
        command = [sys.executable, tool, "check", "--module", module, "--jar", jar,
                   "--output", output / name, "--workers", "1", "--heap", heap, "--timeout", str(timeout)]
        if support:
            for topology in modules:
                command += ["--support-module", topology]
        if extra_support is not None:
            for module_path in extra_support if isinstance(extra_support, tuple) else (extra_support,):
                command += ["--support-module", module_path]
        if invariant is not None:
            command += ["--kind", "mutant", "--expect-invariant", invariant]
        run(*command)

    with tempfile.TemporaryDirectory(prefix="pal-model-registry-tlc-") as temp:
        work = Path(temp)
        for definition, name, terminal in topologies:
            executable = work / name
            run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
                f'-DSM_DEF="{definition}"', jacquard / "tools/emit_tla.cpp", "-o", executable)
            run(sys.executable, tool, "generate", "--emitter", executable, "--output", SPEC,
                "--check", "--terminals", "{"+json.dumps(terminal)+"}")
            check(SPEC / f"{name}.tla", name)
        safety = SPEC / "ModelRegistrySafety.tla"
        check(safety, safety.stem, support=True)
        cold_access = SPEC / "ModelColdAccessSafety.tla"
        check(cold_access, cold_access.stem, support=True)
        cold_mutant = work / "cold_access_early_unload"
        cold_mutant.mkdir()
        cold_source = cold_access.read_text()
        guard = r'/\ generation="Retired" /\ ~pin /\ ~running /\ ~callback'
        if guard not in cold_source:
            raise AssertionError("cold access reclaim guard missing")
        mutant = cold_mutant / cold_access.name
        mutant.write_text(cold_source.replace(guard, r'/\ generation="Retired"', 1))
        (cold_mutant / "ModelColdAccessSafety.cfg").write_text(
            "SPECIFICATION Spec\nINVARIANT NoUnloadLive\nCHECK_DEADLOCK FALSE\n")
        check(mutant, cold_mutant.name, support=True, invariant="NoUnloadLive")
        mutants = (
            ("stale_start", r'/\ generation="Active" /\ pending>0 /\ stack<Limit',
             r'/\ generation \in {"Active","Retired"} /\ pending>0 /\ stack<Limit', "NewOnlyActive"),
            ("live_handle_unload", r'/\ generation="Retired" /\ handles=0 /\ pending=0 /\ stack=0 /\ streams=0',
             r'/\ generation="Retired" /\ pending=0 /\ stack=0 /\ streams=0', "ReclaimSafe"),
            ("prepared_unload", r'/\ generation="Retired" /\ handles=0 /\ pending=0 /\ stack=0 /\ streams=0',
             r'/\ generation="Retired" /\ handles=0 /\ stack=0 /\ streams=0', "ReclaimSafe"),
            ("callback_unload", r'/\ generation="Retired" /\ handles=0 /\ pending=0 /\ stack=0 /\ streams=0',
             r'/\ generation="Retired" /\ handles=0 /\ pending=0 /\ streams=0', "ReclaimSafe"),
            ("stream_unload", r'/\ generation="Retired" /\ handles=0 /\ pending=0 /\ stack=0 /\ streams=0',
             r'/\ generation="Retired" /\ handles=0 /\ pending=0 /\ stack=0', "ReclaimSafe"),
            ("premature_registry_join", r'/\ registry="Draining" /\ generation="Reclaimable"',
             r'/\ registry="Draining"', "ClosedJoined"),
        )
        original = safety.read_text()
        for name, before, after, invariant in mutants:
            path = work / name
            path.mkdir()
            if before not in original:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / safety.name
            module.write_text(original.replace(before, after, 1))
            (path / "ModelRegistrySafety.cfg").write_text(
                f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, support=True, invariant=invariant)
        replacement = SPEC / "ModelRegistryReplacement.tla"
        check(replacement, replacement.stem, support=True)
        replacement_mutants = (
            ("replace_keeps_old", r""" /\ A!Next /\ ae'="Retire" """.strip(),
             r"/\ UNCHANGED <<a,ae>>", "ExactActiveIndex"),
            ("replace_stale_index", r""" /\ active'=2 /\ last'="replace" """.strip(),
             r""" /\ active'=1 /\ last'="replace" """.strip(), "ExactActiveIndex"),
            ("bind_wrong_generation", r""" /\ selected'=active /\ last'="bind" """.strip(),
             r""" /\ selected' \in {1,2} /\ last'="bind" """.strip(), "ExactBind"),
        )
        source = replacement.read_text()
        for name, before, after, invariant in replacement_mutants:
            path = work / name
            path.mkdir()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / replacement.name
            module.write_text(source.replace(before, after, 1))
            (path / "ModelRegistryReplacement.cfg").write_text(
                f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, support=True, invariant=invariant)
        host = SPEC / "ModelHostStreamPhase.tla"
        host_safety = SPEC / "ModelHostStreamSafety.tla"
        host_emitter = work / host.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="host_stream_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", host_emitter)
        run(sys.executable, tool, "generate", "--emitter", host_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Closed"}')
        check(host, host.stem)
        check(host_safety, host_safety.stem, extra_support=host)
        call_phase = SPEC / "ModelGenerationCallPhase.tla"
        call_safety = SPEC / "ModelGenerationCallSafety.tla"
        call_emitter = work / call_phase.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="generation_call_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", call_emitter)
        run(sys.executable, tool, "generate", "--emitter", call_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Closed"}')
        check(call_phase, call_phase.stem)
        check(call_safety, call_safety.stem, extra_support=call_phase)
        budget_phase = SPEC / "ModelGenerationBudgetPhase.tla"
        budget_safety = SPEC / "ModelGenerationBudgetSafety.tla"
        budget_emitter = work / budget_phase.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="generation_budget_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", budget_emitter)
        run(sys.executable, tool, "generate", "--emitter", budget_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Ready", "Compact", "Refused"}')
        check(budget_phase, budget_phase.stem)
        check(budget_safety, budget_safety.stem, extra_support=budget_phase)
        budget_mutants = (
            ("generation_budget_unadmitted", r'/\ ~sent /\ state="Ready"', r'/\ ~sent', "AdmittedOnly"),
            ("generation_budget_foreign_seed", r"/\ usedSeed'=seed", "", "ExactSeed"),
            ("generation_budget_foreign_count", r"/\ countedSeed'=seed", "", "ExactSeed"),
            ("generation_budget_foreign_join", r"/\ joinReceipt'=1", "", "PhysicalJoin"),
            ("generation_budget_retire_counting", r'/\ state # "Counting"', "", "NoRetiredCount"),
            ("generation_budget_missing_verdict", r"""/\ event'=IF observed="none" THEN "Refuse" ELSE observed""", r"/\ event'=" + '"Fits"', "CountVerdict"),
        )
        for name, before, after, invariant in budget_mutants:
            path = work / name
            path.mkdir()
            source = budget_safety.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / budget_safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=budget_phase)
        carrier_safety = SPEC / "ModelGenerationCallCarrierSafety.tla"
        check(carrier_safety, carrier_safety.stem, extra_support=call_phase)
        carrier_mutants = (
            ("generation_carrier_close_busy", r'/\ root="none" /\ ~recovery', r'/\ ~recovery', "NoClosedOutstanding"),
            ("generation_carrier_close_recovery", r'/\ root="none" /\ ~recovery', r'/\ root="none"', "NoClosedOutstanding"),
            ("generation_carrier_foreign_join", r"/\ receipt'=1", "", "ExactJoin"),
            ("generation_carrier_recovery_before_join", r"/\ joined /\ ~recoveryStarted", r"/\ ~recoveryStarted", "RecoveryAfterJoin"),
        )
        for name, before, after, invariant in carrier_mutants:
            path = work / name
            path.mkdir()
            source = carrier_safety.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / carrier_safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=call_phase)
        call_mutants = (
            ("generation_call_unpermitted_refresh", r"/\ permitted /\ ~observed", r"/\ ~observed", "RefreshAuthorized"),
            ("generation_call_after_observation", r"/\ permitted /\ ~observed", r"/\ permitted", "NoRefreshAfterObservation"),
            ("generation_call_without_stale", r"/\ stale /\ proof'=stale", r"proof'=stale", "RefreshAuthorized"),
            ("generation_call_before_join", "  /\\ joined\n", "", "SuccessJoined"),
            ("generation_call_foreign_terminal", r"/\ usedCall'=1 /\ usedGeneration'=pinned",
             r"/\ usedGeneration'=pinned", "ExactCall"),
            ("generation_call_stale_terminal", r"/\ usedCall'=1 /\ usedGeneration'=pinned",
             r"/\ usedCall'=1", "ExactCall"),
        )
        for name, before, after, invariant in call_mutants:
            path = work / name
            path.mkdir()
            source = call_safety.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / call_safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=call_phase)
        terminal_join = SPEC / "ModelGenerationTerminalJoinSafety.tla"
        check(terminal_join, terminal_join.stem, extra_support=host)
        terminal_mutants = (
            ("generation_terminal_before_join", r"IF joined /\ usedOwner'=1 /\ usedRoot'=1",
             r"IF usedOwner'=1 /\ usedRoot'=1", "AdmittedAfterJoin"),
            ("generation_terminal_foreign_root", r" /\ usedRoot'=1", "", "ExactTerminal"),
            ("generation_terminal_foreign_owner", r" /\ usedOwner'=1", "", "ExactTerminal"),
            ("generation_terminal_reused_receipt", r" /\ ~consumed", "", "OneSettlement"),
        )
        for name, before, after, invariant in terminal_mutants:
            path = work / name
            path.mkdir()
            source = terminal_join.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / terminal_join.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=host)
        heartbeat_host = SPEC / "NativeKeepaliveHostSafety.tla"
        check(heartbeat_host, heartbeat_host.stem, extra_support=(modules[1], host))
        heartbeat_source = heartbeat_host.read_text()
        heartbeat_mutants = (
            ("keepalive_host_wrong_generation", r"i=latest /\ owner[i]=current", "i=latest", "SlotExact"),
            ("keepalive_host_old_capture", r"i=latest /\ owner[i]=current", "owner[i]=current", "SlotExact"),
            ("keepalive_host_retained_token", r"current'=2 /\ slot'=0", r"current'=2 /\ UNCHANGED slot", "SlotExact"),
            ("keepalive_host_stale_pull", r" /\ heartbeat=slot", "", "SubmitExact"),
            ("keepalive_host_wrong_claim", r"/\ token=slot", "", "ClaimExact"),
            ("keepalive_host_reusable_claim", r"pending'=pending \cup {latest'} /\ slot'=0 /\ last'=" + '"claim"', r"pending'=pending \cup {latest'} /\ UNCHANGED slot /\ last'=" + '"claim"', "ClaimConsumed"),
        )
        for name, before, after, invariant in heartbeat_mutants:
            path = work / name
            path.mkdir()
            if before not in heartbeat_source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / heartbeat_host.name
            module.write_text(heartbeat_source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=(modules[1], host))

        marker_carrier = SPEC / "NativeMarkerCarrierSafety.tla"
        check(marker_carrier, marker_carrier.stem, extra_support=host)
        carrier_mutants = (
            ("marker_carrier_stale_left", r'Submit == /\ accepted /\ ~superseded /\ left=carrierLeft /\ generation=carrierGeneration',
             r'Submit == /\ accepted /\ ~superseded /\ generation=carrierGeneration', "ExactLeft"),
            ("marker_carrier_stale_generation", r'Submit == /\ accepted /\ ~superseded /\ left=carrierLeft /\ generation=carrierGeneration',
             r'Submit == /\ accepted /\ left=carrierLeft', "ExactGeneration"),
            ("marker_carrier_changed_prefix", r'/\ ~compactSent /\ ~superseded /\ markerMatches',
             r'/\ ~compactSent /\ ~superseded', "ExactCompact"),
        )
        carrier_source = marker_carrier.read_text()
        for name, before, after, invariant in carrier_mutants:
            path = work / name
            path.mkdir()
            if before not in carrier_source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / marker_carrier.name
            module.write_text(carrier_source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=host)
        host_mutants = (
            ("activity_releases_host_pull", r""" /\ state="Pulling" /\ last'="activity"
  /\ UNCHANGED <<state,event,lower,generation,current,usedLower,usedGeneration,joined>> """.strip(),
             r""" /\ state="Pulling" /\ last'="activity" /\ Next /\ event'="PullJoined"
  /\ UNCHANGED <<lower,generation,current,usedLower,usedGeneration,joined>> """.strip(), "ActivityRetainsPull"),
            ("publish_without_provider", r"/\ lower' \in 1..2", r"/\ lower' \in 0..2", "ProviderPin"),
            ("pull_follows_replacement", r"/\ usedGeneration'=generation", r"/\ usedGeneration'=current", "ExactPull"),
            ("wrong_lower_join", r"/\ receipt=lower /\ joined'=receipt", r"/\ joined'=receipt", "ExactJoin"),
            ("close_failure_drops_stream", r"/\ UNCHANGED <<lower,generation,current,usedLower,usedGeneration,joined>>",
             r"/\ lower'=0 /\ UNCHANGED <<generation,current,usedLower,usedGeneration,joined>>", "FailureRetains"),
        )
        source = host_safety.read_text()
        for name, before, after, invariant in host_mutants:
            path = work / name
            path.mkdir()
            # The fourth guard has the same unchanged fact list as Refuse;
            # target the actual CloseFailed action, not the earlier action.
            if name == "close_failure_drops_stream":
                marker = source.index("CloseFailed ==")
                prefix, body = source[:marker], source[marker:]
            else:
                prefix, body = "", source
            if before not in body:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / host_safety.name
            module.write_text(prefix + body.replace(before, after, 1))
            (path / "ModelHostStreamSafety.cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=host)

        preview = SPEC / "ModelPreviewCommitSafety.tla"
        check(preview, preview.stem, extra_support=host)
        for name, before, after, invariant in (
            ("preview_unlinked_tool", r"/\ item#2 \/ callSeen", r"/\ TRUE", "ExactLink"),
            ("preview_duplicate_commit", r"IF item \in Members(commits) THEN commits ELSE Append(commits,item)",
             "Append(commits,item)", "UniqueCommit"),
            ("preview_reads_live_prefix", "observed'=saved", "observed'=commits", "ExactRead"),
        ):
            path = work / name
            path.mkdir()
            module = path / preview.name
            original = preview.read_text()
            if before not in original:
                raise AssertionError(f"mutant {name} did not match the model")
            module.write_text(original.replace(before, after, 1))
            (path / "ModelPreviewCommitSafety.cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=host)

        admission = SPEC / "ModelHostAdmissionSafety.tla"
        check(admission, admission.stem, extra_support=host)
        for name, before, after, invariant in (
            ("mount_bind_interleaving", r"selected'=Config[current']", r"selected'=Config[current]", "ExactSelect"),
            ("mount_pin_ignores_config", r"IF SameConfig THEN current ELSE requested",
             r"IF current#0 THEN current ELSE requested", "ExactSelect"),
            ("pull_uses_new_credentials", r"wire'=selected", r"wire'=Config[current]", "ExactWire"),
        ):
            path = work / name
            path.mkdir()
            module = path / admission.name
            original = admission.read_text()
            if before not in original:
                raise AssertionError(f"mutant {name} did not match the model")
            module.write_text(original.replace(before, after, 1))
            (path / "ModelHostAdmissionSafety.cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=host)

        drain = SPEC / "ModelHostDrainSafety.tla"
        check(drain, drain.stem, extra_support=host)
        for name, before, after, invariant in (
            ("drain_forgets_pending_pull", r"""waiter'=(state="Pulling")""", r"waiter'=FALSE", "WaiterExact"),
            ("close_on_pull_callback_stack", r'/\ drain /\ ~waiter /\ ~onStack /\ Next',
             r'/\ drain /\ ~waiter /\ Next', "CloseOffStack"),
            ("reclaim_on_close_callback_stack", r'/\ state="Closed" /\ ~onStack /\ ~reclaimed',
             r'/\ state="Closed" /\ ~reclaimed', "ReclaimOffStack"),
        ):
            path = work / name
            path.mkdir()
            module = path / drain.name
            original = drain.read_text()
            if before not in original:
                raise AssertionError(f"mutant {name} did not match the model")
            module.write_text(original.replace(before, after, 1))
            (path / "ModelHostDrainSafety.cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=host)

        cache_phase = SPEC / "AnthropicCachePhase.tla"
        cache_ledger = SPEC / "AnthropicCacheLedgerSafety.tla"
        cache_emitter = work / cache_phase.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="anthropic_cache_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", cache_emitter)
        run(sys.executable, tool, "generate", "--emitter", cache_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Retired"}')
        check(cache_phase, cache_phase.stem)
        check(cache_ledger, cache_ledger.stem, extra_support=cache_phase)
        cache_source = cache_ledger.read_text()
        cache_mutants = (
            ('anthropic_cache_stale', '/\\ phase="Joined" /\\ ticket=pending /\\ P!Next /\\ event\'="Succeed"', '/\\ phase="Joined" /\\ P!Next /\\ event\'="Succeed"', 'CommitExact'),
            ('anthropic_cache_aba', '/\\ phase="Joined" /\\ ticket=pending /\\ P!Next /\\ event\'="Succeed"', '/\\ phase="Joined" /\\ ticket[2]=pending[2] /\\ P!Next /\\ event\'="Succeed"', 'CommitExact'),
            ('anthropic_cache_unadmitted', '/\\ phase="Joined" /\\ ticket=pending /\\ P!Next /\\ event\'="Succeed"', '/\\ phase \\in {"Prepared","Joined"} /\\ ticket=pending /\\ phase\'="Settled" /\\ event\'="Succeed"', 'CommitExact'),
            ('anthropic_cache_unjoined', '/\\ phase="Joined" /\\ ticket=pending /\\ P!Next /\\ event\'="Succeed"', '/\\ phase \\in {"Submitted","Joined"} /\\ ticket=pending /\\ phase\'="Settled" /\\ event\'="Succeed"', 'CommitExact'),
            ('anthropic_cache_unapplied', "submitted'=IF applied /\\ candidate#0 THEN candidate ELSE submitted", "submitted'=IF candidate#0 THEN candidate ELSE submitted", 'AppliedOnly'),
            ('anthropic_cache_failed_write', '/\\ audit\'=Audit("fail",ticket,FALSE)\n        /\\ pending\'=None /\\ UNCHANGED <<inc,seq,candidate,delta,submitted,accum,accepted,commits>>', '/\\ audit\'=Audit("fail",ticket,FALSE)\n        /\\ pending\'=None /\\ submitted\'=1 /\\ UNCHANGED <<inc,seq,candidate,delta,accum,accepted,commits>>', 'FailedOrStaleRetains'),
        )
        for name, before, after, invariant in cache_mutants:
            if cache_source.count(before) != 1:
                raise AssertionError(f"mutant {name} did not select one update")
            path = work / name
            path.mkdir()
            module = path / cache_ledger.name
            module.write_text(cache_source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION Spec\nCONSTANT Max = 2\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=cache_phase)

        retirement = SPEC / "AnthropicTurnRetirementSafety.tla"
        check(retirement, retirement.stem, extra_support=cache_phase)
        retirement_source = retirement.read_text()
        retirement_mutants = (
            ("anthropic_retired_turn_admit", r"Prepare == /\ ~closed", r"Prepare == /\ TRUE", "ClosedAdmission"),
            ("anthropic_retired_turn_accept", r"Accept == /\ ~closed", r"Accept == /\ TRUE", "ClosedAcceptance"),
            ("anthropic_retirement_skips_image", r' /\ (2 \notin targets \/ b="Retired")', "", "RetirementComplete"),
        )
        for name, before, after, invariant in retirement_mutants:
            path = work / name
            path.mkdir()
            if before not in retirement_source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / retirement.name
            module.write_text(retirement_source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=cache_phase)

        shape = SPEC / "ShapeStreamPhase.tla"
        shape_safety = SPEC / "ShapeStreamSafety.tla"
        shape_emitter = work / shape.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="shape_stream_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", shape_emitter)
        run(sys.executable, tool, "generate", "--emitter", shape_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Joined"}')
        check(shape, shape.stem)
        check(shape_safety, shape_safety.stem, extra_support=shape)
        parent_retry = SPEC / "ShapeParentRetrySafety.tla"
        check(parent_retry, parent_retry.stem, extra_support=shape)
        retry_mutants = (
            ("parent_retry_before_join", r"/\ physical /\ stale /\ ~semantic /\ retries=0",
             r"/\ stale /\ ~semantic /\ retries=0", "RetryProof"),
            ("parent_retry_unrelated_error", r"/\ physical /\ stale /\ ~semantic /\ retries=0",
             r"/\ physical /\ ~semantic /\ retries=0", "RetryProof"),
            ("parent_retry_after_semantic", r"/\ physical /\ stale /\ ~semantic /\ retries=0",
             r"/\ physical /\ stale /\ retries=0", "RetryProof"),
            ("parent_retry_keeps_fallback", r"parent'=FALSE /\ fallback'=FALSE",
             r"parent'=parent /\ fallback'=fallback", "FullReplayAfterRetry"),
        )
        for name, before, after, invariant in retry_mutants:
            path = work / name
            path.mkdir()
            module = path / parent_retry.name
            source = parent_retry.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match model")
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=shape)
        secret_phase = SPEC / "SecretFileLanePhase.tla"
        secret_safety = SPEC / "SecretFileLaneSafety.tla"
        secret_emitter = work / secret_phase.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{SPEC.parent / 'security'}",
            '-DSM_DEF="secret_file_lane_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", secret_emitter)
        run(sys.executable, tool, "generate", "--emitter", secret_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Closed"}')
        check(secret_phase, secret_phase.stem)
        check(secret_safety, secret_safety.stem, extra_support=secret_phase)
        secret_mutants = (
            ("secret_open_before_join", r""" /\ physical /\ Next /\ event'="Opened" """.strip(),
             r""" /\ Next /\ event'="Opened" """.strip(), "PhysicalJoined"),
            ("secret_busy_before_join", r""" /\ physical /\ Next /\ event'="ReadBusy" """.strip(),
             r""" /\ Next /\ event'="ReadBusy" """.strip(), "PhysicalJoined"),
            ("secret_retry_before_delay_join", r""" /\ physical /\ Next /\ event'="Retry" """.strip(),
             r""" /\ Next /\ event'="Retry" """.strip(), "PhysicalJoined"),
            ("secret_abandon_wrong_identity", r""" /\ request=held
                /\ exact'=""".strip(), r""" /\ TRUE
                /\ exact'=""".strip(), "PhysicalJoined"),
            ("secret_finish_wrong_identity", r""" /\ request=held
               /\ command'=request""".strip(), r""" /\ TRUE
               /\ command'=request""".strip(), "CommandExact"),
            ("secret_finish_before_join", r""" /\ physical /\ Next /\ event'="Finished" """.strip(),
             r""" /\ Next /\ event'="Finished" """.strip(), "PhysicalJoined"),
            ("secret_finish_keeps_fence", r"""held'=0 /\ pending'=FALSE /\ physical'=FALSE
            /\ exact'=""", r"""held'=held /\ pending'=FALSE /\ physical'=FALSE
            /\ exact'=""", "HeldExact"),
        )
        for name, before, after, invariant in secret_mutants:
            path = work / name
            path.mkdir()
            source = secret_safety.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match model")
            module = path / secret_safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=secret_phase)
        api_phases = []
        for definition, name, terminals in (
            ("api_key_read_phase.inc", "ApiKeyReadPhase", '{"Joined"}'),
            ("api_key_binding_phase.inc", "ApiKeyBindingPhase", '{"Bound", "Refused"}'),
        ):
            executable = work / name
            run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL / 'assembly'}",
                f'-DSM_DEF="{definition}"', jacquard / "tools/emit_tla.cpp", "-o", executable)
            run(sys.executable, tool, "generate", "--emitter", executable, "--output", SPEC,
                "--check", "--terminals", terminals)
            phase = SPEC / f"{name}.tla"
            check(phase, name)
            api_phases.append(phase)
        api_safety = SPEC / "ApiKeyAccessSafety.tla"
        check(api_safety, api_safety.stem, extra_support=tuple(api_phases))
        api_mutants = (
            ("api_key_early_publication", r"""/\ settled /\ valid /\ B!Next /\ bindEvent'="Publish" """.strip(),
             r"""/\ B!Next /\ bindEvent'="Publish" """.strip(), "NoEarlyPublication"),
            ("api_key_early_acquisition", r"""/\ file /\ physical /\ R!Next /\ readEvent'="Acquired" """.strip(),
             r"""/\ file /\ R!Next /\ readEvent'="Acquired" """.strip(), "PhysicalJoined"),
            ("api_key_early_release", r"""/\ file /\ physical /\ held /\ R!Next /\ readEvent'="Settled" """.strip(),
             r"""/\ file /\ held /\ R!Next /\ readEvent'="Settled" """.strip(), "PhysicalJoined"),
            ("api_key_lost_waiter", "joined'=joined+waiters /\\ waiters'=0",
             "joined'=joined /\\ waiters'=0", "WaitersExact"),
        )
        for name, before, after, invariant in api_mutants:
            path = work / name
            path.mkdir()
            source = api_safety.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match model")
            module = path / api_safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=tuple(api_phases))
        delay_phase = SPEC / "ModelDelayPhase.tla"
        delay_safety = SPEC / "ModelDelaySafety.tla"
        delay_emitter = work / delay_phase.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="model_delay_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", delay_emitter)
        run(sys.executable, tool, "generate", "--emitter", delay_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Consumed"}')
        check(delay_phase, delay_phase.stem)
        check(delay_safety, delay_safety.stem, extra_support=delay_phase)
        delay_mutants = (
            ("delay_join_before_close", r""" /\ physical /\ ~active /\ Next /\ event'="Join" """.strip(),
             r""" /\ Next /\ event'="Join" """.strip(), "JoinedPhysical"),
            ("delay_consume_wrong_ticket", r"/\ requested=ticket /\ consumedTicket'=requested",
             r"/\ consumedTicket'=requested", "ExactConsume"),
            ("delay_notify_before_join", r""" /\ outcome'="elapsed"
           /\ UNCHANGED <<active,physical,notified,ticket,consumedTicket>>""".strip(),
             r""" /\ outcome'="elapsed" /\ notified'=TRUE
           /\ UNCHANGED <<active,physical,ticket,consumedTicket>>""".strip(), "NotifyAfterJoin"),
        )
        for name, before, after, invariant in delay_mutants:
            path = work / name
            path.mkdir()
            source = delay_safety.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match model")
            module = path / delay_safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=delay_phase)
        retry_phase = SPEC / "ModelRetryAttemptPhase.tla"
        retry_safety = SPEC / "ModelRetryAttemptSafety.tla"
        retry_emitter = work / retry_phase.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="retry_attempt_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", retry_emitter)
        run(sys.executable, tool, "generate", "--emitter", retry_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Retired"}')
        check(retry_phase, retry_phase.stem)
        check(retry_safety, retry_safety.stem, extra_support=retry_phase)
        retry_mutants = (
            ("retry_after_acceptance", r"MayRetry == ~cancelled /\ ~accepted /\ ~semantic /\ index+1<Limit",
             r"MayRetry == ~cancelled /\ index+1<Limit", "NoRetryAfterAcceptance"),
            ("retry_before_physical_close",
             r"""Joined == /\ Next /\ event'="JoinedRejected" /\ lower /\ physical
          /\ lower'=FALSE /\ physical'=TRUE""",
             r"""Joined == /\ Next /\ event'="JoinedRejected" /\ lower
          /\ lower'=FALSE /\ UNCHANGED physical""", "PhysicalBeforeRetry"),
            ("retry_before_timer_join", r""" /\ event'="Elapsed" /\ ~delayActive /\ ~cancelled """.strip(),
             r""" /\ event'="Elapsed" /\ ~cancelled """.strip(), "DelayBeforeOpen"),
            ("retry_over_limit", r"/\ ~semantic /\ index+1<Limit", r"/\ ~semantic", "BoundedAttempts"),
            ("retry_uses_replacement_generation", "actualPin'=pin", "actualPin'=published", "PinnedGeneration"),
            ("retry_duplicate_issue", r'/\ index>0 /\ ~issued /\ ~cancelled',
             r'/\ index>0 /\ ~cancelled', "ExactIssue"),
        )
        for name, before, after, invariant in retry_mutants:
            path = work / name
            path.mkdir()
            source = retry_safety.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match model")
            module = path / retry_safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=retry_phase)
        recovery_phase = SPEC / "ModelRecoveryTransactionPhase.tla"
        recovery_safety = SPEC / "ModelRecoveryTransactionSafety.tla"
        recovery_emitter = work / recovery_phase.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="recovery_transaction_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", recovery_emitter)
        run(sys.executable, tool, "generate", "--emitter", recovery_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Completed", "Aborted"}')
        check(recovery_phase, recovery_phase.stem)
        check(recovery_safety, recovery_safety.stem, extra_support=recovery_phase)
        catalogue_usage = SPEC / "CatalogueTerminalUsageSafety.tla"
        check(catalogue_usage, catalogue_usage.stem, extra_support=(host, recovery_phase))
        logical_usage = SPEC / "ModelLogicalUsageReceiptSafety.tla"
        check(logical_usage, logical_usage.stem)
        logical_usage_mutants = (
            ("logical_usage_foreign_owner", r"owner'=1 /\ receipt'=expected", r"receipt'=expected", "ExactReceipt"),
            ("logical_usage_wrong_receipt", r" /\ receipt'=expected /\ receipt' ", r" /\ receipt' ", "ExactReceipt"),
            ("logical_usage_missing_physical", r"receipt' \subseteq (successful \ used)",
             r"receipt' \subseteq (Ids \ used)", "PhysicalAlreadyAccounted"),
            ("logical_usage_reused_receipt", r"(successful \ used)", "successful", "OneLogicalSuccess"),
        )
        for name, before, after, invariant in logical_usage_mutants:
            path = work / name
            path.mkdir()
            source = logical_usage.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / logical_usage.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant)
        catalogue_usage_mutants = (
            ("catalogue_usage_before_join", r"/\ rootJoined /\ kind", r"/\ kind", "JoinedBeforePublication"),
            ("catalogue_usage_before_final", r'  /\ (kind#"length" \/ recoveryState="Completed")', "", "FinalBeforePublication"),
            ("catalogue_usage_stale", r" /\ revision=1 /\ responses=1", r" /\ responses=1", "ExactCatalogue"),
            ("catalogue_usage_multiple", r" /\ responses=1 /\ kind", r" /\ kind", "SinglePhysicalResponse"),
            ("catalogue_usage_missing_report", r"scoped /\ reported /\ revision=1", r"scoped /\ revision=1", "UsageEligible"),
        )
        for name, before, after, invariant in catalogue_usage_mutants:
            path = work / name
            path.mkdir()
            source = catalogue_usage.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / catalogue_usage.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=(host, recovery_phase))
        recovery_mutants = (
            ("recovery_stale_ticket", r"/\ receipt=ticket /\ lastReceipt'=receipt",
             r"/\ lastReceipt'=receipt", "ExactReceipt"),
            ("recovery_committed_sanitized", 'IF firstCommit THEN event\'="KeepOriginal"',
             'IF FALSE THEN event\'="KeepOriginal"', "CommitNotSanitized"),
            ("recovery_disabled_send", 'ELSE IF ~enabled THEN event\'="Disabled"',
             'ELSE IF FALSE THEN event\'="Disabled"', "NoDisabledSend"),
            ("recovery_over_offer", 'IF continuations<Limit THEN event\'="OfferContinuation"',
             'IF continuations<=Limit THEN event\'="OfferContinuation"', "BoundedOffer"),
            ("recovery_duplicate_send", "sends'=sends+1 /\\ escalated'=TRUE",
             "sends'=sends+2 /\\ escalated'=TRUE", "BoundedSends"),
            ("recovery_discard_twice", "discarded'=1", "discarded'=2", "DiscardOnlyEscalation"),
            ("recovery_merge_without_fragment", 'ELSE event\'="Final" /\\ retained\'=retained+1',
             'ELSE event\'="Final" /\\ retained\'=retained', "MergeHasFragment"),
        )
        for name, before, after, invariant in recovery_mutants:
            path = work / name
            path.mkdir()
            source = recovery_safety.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match model")
            module = path / recovery_safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=recovery_phase)
        recovery_binding = SPEC / "ModelRecoveryBindingSafety.tla"
        check(recovery_binding, recovery_binding.stem, extra_support=recovery_phase)
        binding_mutants = (
            ("recovery_binding_before_root_join", r"/\ rootJoined /\ outstanding=0 /\ ~transforming",
             r"/\ outstanding=0 /\ ~transforming", "PhysicalBeforeEffect"),
            ("recovery_binding_replacement", "actualPin'=pinned /\\ spent'=TRUE",
             "actualPin'=published /\\ spent'=TRUE", "PinnedGeneration"),
            ("recovery_binding_foreign_owner", r"/\ owner=1 /\ known", r"/\ known", "ExactOwner"),
            ("recovery_binding_unknown_prior", r"/\ owner=1 /\ known", r"/\ owner=1", "RecognizedPrior"),
            ("recovery_binding_overlapping_carrier", r"/\ rootJoined /\ outstanding=0 /\ ~transforming",
             r"/\ rootJoined /\ ~transforming", "OnePhysicalCarrier"),
            ("recovery_binding_overlapping_transform", r"BeginTransform == /\ rootJoined /\ outstanding=0",
             r"BeginTransform == /\ rootJoined", "NoOverlappingTransform"),
            ("recovery_binding_reused_permit", r"/\ state \in Awaiting /\ issued /\ ~spent",
             r"/\ state \in Awaiting /\ issued", "OneUsePerTicket"),
        )
        for name, before, after, invariant in binding_mutants:
            path = work / name
            path.mkdir()
            source = recovery_binding.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match model")
            module = path / recovery_binding.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=recovery_phase)
        recovery_budget_phase = SPEC / "ModelRecoveryBudgetPhase.tla"
        recovery_budget_safety = SPEC / "ModelRecoveryBudgetSafety.tla"
        recovery_budget_emitter = work / recovery_budget_phase.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="recovery_budget_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", recovery_budget_emitter)
        run(sys.executable, tool, "generate", "--emitter", recovery_budget_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Refused", "Consumed"}')
        check(recovery_budget_phase, recovery_budget_phase.stem)
        check(recovery_budget_safety, recovery_budget_safety.stem, extra_support=recovery_budget_phase)
        recovery_budget_mutants = (
            ("recovery_budget_join_before_close", " /\\ physical /\\ Next /\\ event'=\"CountJoined\"",
             " /\\ Next /\\ event'=\"CountJoined\"", "PhysicalBeforeAdmission"),
            ("recovery_budget_required_missing", r"fits /\ ~cancelled /\ (~required \/ reported)",
             r"fits /\ ~cancelled", "RequiredCountExact"),
            ("recovery_budget_cancelled_admission", r"fits /\ ~cancelled /\ (~required \/ reported)",
             r"fits /\ (~required \/ reported)", "CancellationFence"),
            ("recovery_budget_over_budget", r"fits /\ ~cancelled /\ (~required \/ reported)",
             r"~cancelled /\ (~required \/ reported)", "OnlyFits"),
            ("recovery_budget_wrong_ticket", r"/\ ticket=probe+1 /\ consumedTicket'=ticket",
             r"/\ consumedTicket'=ticket", "ExactCandidate"),
        )
        for name, before, after, invariant in recovery_budget_mutants:
            path = work / name
            path.mkdir()
            source = recovery_budget_safety.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match model")
            module = path / recovery_budget_safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=recovery_budget_phase)
        keepalive_phase = SPEC / "ModelKeepaliveAccountPhase.tla"
        keepalive_safety = SPEC / "ModelKeepaliveAccountSafety.tla"
        keepalive_emitter = work / keepalive_phase.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="keepalive_account_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", keepalive_emitter)
        run(sys.executable, tool, "generate", "--emitter", keepalive_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Stopped", "Consumed"}')
        check(keepalive_phase, keepalive_phase.stem)
        check(keepalive_safety, keepalive_safety.stem, extra_support=keepalive_phase)
        keepalive_mutants = (
            ("keepalive_account_unaffordable", r'/\ current /\ warm /\ affordable /\ exact /\ ~pending',
             r'/\ current /\ warm /\ exact /\ ~pending', "PaidAdmission"),
            ("keepalive_account_missing_usage", r'/\ pending /\ receiptExact /\ validUsage /\ fresh',
             r'/\ pending /\ receiptExact /\ fresh', "RenewalExact"),
            ("keepalive_account_wrong_receipt", r'/\ pending /\ receiptExact /\ validUsage /\ fresh',
             r'/\ pending /\ validUsage /\ fresh', "RenewalExact"),
            ("keepalive_account_cold_claim", r'/\ ~affordable /\ renewals>0 /\ exact',
             r'/\ ~affordable /\ exact', "HotClaim"),
            ("keepalive_account_cold_consume", r'/\ claimed /\ current /\ warm /\ exact',
             r'/\ claimed /\ current /\ exact', "ExactConsume"),
            ("keepalive_account_detached_credit", r"""event'="JoinDetached" /\ pending /\ ~current /\ receiptExact
                /\ pending'=FALSE /\ credit'=FALSE""",
             r"""event'="JoinDetached" /\ pending /\ ~current /\ receiptExact
                /\ pending'=FALSE /\ credit'=TRUE""", "NoDetachedCredit"),
        )
        for name, before, after, invariant in keepalive_mutants:
            path = work / name
            path.mkdir()
            source = keepalive_safety.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / keepalive_safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=keepalive_phase)
        access_phase = SPEC / "SubscriptionAccessPhase.tla"
        access_safety = SPEC / "SubscriptionAccessSafety.tla"
        access_emitter = work / access_phase.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL / 'assembly/chatgpt'}",
            '-DSM_DEF="subscription_access_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", access_emitter)
        run(sys.executable, tool, "generate", "--emitter", access_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Joined"}')
        check(access_phase, access_phase.stem)
        check(access_safety, access_safety.stem, extra_support=access_phase)
        access_mutants = (
            ("access_acquire_before_join", r""" /\ physical /\ Next /\ event'="Acquired" """.strip(),
             r""" /\ Next /\ event'="Acquired" """.strip(), "PhysicalJoined"),
            ("access_refresh_before_join", r""" /\ physical /\ Next /\ event'="RefreshJoined" """.strip(),
             r""" /\ Next /\ event'="RefreshJoined" """.strip(), "PhysicalJoined"),
            ("access_settle_before_join", r""" /\ physical /\ Next /\ event'="Settled" """.strip(),
             r""" /\ Next /\ event'="Settled" """.strip(), "PhysicalJoined"),
            ("access_refresh_twice", r"/\ intent=\"authorize\" /\ held /\ ~refreshed".replace(r'\"','"'),
             r"/\ intent=\"authorize\" /\ held".replace(r'\"','"'), "RefreshOnce"),
            ("access_release_without_commit", r""" /\ held /\ ~commitDue /\ Next /\ event'="Release" """.strip(),
             r""" /\ held /\ Next /\ event'="Release" """.strip(), "ReleaseExact"),
            ("access_grant_without_commit", r"""durable'=(state="Committing" /\ success)""",
             "durable'=FALSE", "CommitBeforeGrant"),
            ("access_grant_before_release", "UNCHANGED <<intent,refreshed,refreshCount,durable,authorized>>",
             r"authorized'=grant' /\ UNCHANGED <<intent,refreshed,refreshCount,durable>>", "NoEarlyGrant"),
        )
        for name, before, after, invariant in access_mutants:
            path = work / name
            path.mkdir()
            source = access_safety.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match model")
            module = path / access_safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=access_phase)
        quota_settlement = SPEC / "SubscriptionQuotaSettlementSafety.tla"
        check(quota_settlement, quota_settlement.stem)
        quota_mutants = (
            ("quota_failure_before_pause_join", r"/\ pending /\ joined /\ published'=TRUE",
             r"/\ pending /\ published'=TRUE", "PublishAfterJoin"),
            ("quota_false_durable_pause", r"claimed'=persisted", r"claimed'=TRUE", "PauseExact"),
            ("quota_close_before_settlement", r"/\ ~closed /\ ~pending /\ closed'=TRUE",
             r"/\ ~closed /\ closed'=TRUE", "CloseAfterSettlement"),
            ("quota_cancel_drops_credit", r"UNCHANGED <<seen,pending,joined,persisted,published,claimed,closed>>",
             r"pending'=FALSE /\ UNCHANGED <<seen,joined,persisted,published,claimed,closed>>", "PendingExact"),
        )
        for name,before,after,invariant in quota_mutants:
            path=work/name
            path.mkdir()
            source=quota_settlement.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match model")
            module=path/quota_settlement.name
            module.write_text(source.replace(before,after,1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module,name,invariant=invariant)
        socket_phase = SPEC / "ModelSocketStreamPhase.tla"
        socket_safety = SPEC / "ModelSocketStreamSafety.tla"
        socket_emitter = work / socket_phase.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="model_socket_stream_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", socket_emitter)
        run(sys.executable, tool, "generate", "--emitter", socket_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Joined"}')
        check(socket_phase, socket_phase.stem)
        check(socket_safety, socket_safety.stem, extra_support=socket_phase)
        socket_stream_mutants = (
            ("socket_stage_before_receive_join", r""" /\ physical /\ Next /\ event'="Stage" """.strip(),
             r""" /\ Next /\ event'="Stage" """.strip(), "PhysicalJoined"),
            ("socket_join_before_cancel_receipt", r""" /\ (~pending \/ physical) /\ Next /\ event'="Join" """.strip(),
             r""" /\ Next /\ event'="Join" """.strip(), "PhysicalJoined"),
            ("socket_cancel_loses_credit", r"UNCHANGED <<pending,physical,sent,success,safeJoin>>",
             r"pending'=FALSE /\ UNCHANGED <<physical,sent,success,safeJoin>>", "PendingExact"),
            ("socket_success_without_terminal", "success'=terminal", "success'=TRUE", "SuccessExact"),
        )
        for name, before, after, invariant in socket_stream_mutants:
            path = work / name
            path.mkdir()
            source = socket_safety.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match model")
            module = path / socket_safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=socket_phase)
        socket_parent = SPEC / "ModelSocketParentRetrySafety.tla"
        check(socket_parent, socket_parent.stem, extra_support=socket_phase)
        socket_parent_mutants = (
            ("socket_parent_retry_before_join", r"/\ ~seen /\ stale /\ physical /\ retries=0",
             r"/\ ~seen /\ stale /\ retries=0", "RetryProof"),
            ("socket_parent_retry_unrelated", r"/\ ~seen /\ stale /\ physical /\ retries=0",
             r"/\ ~seen /\ physical /\ retries=0", "RetryProof"),
            ("socket_parent_retry_keeps_full", r"chained'=FALSE /\ fallback'=FALSE",
             r"chained'=chained /\ fallback'=fallback", "FullAfterRetry"),
            ("socket_parent_frame_keeps_retry", r"seen'=TRUE /\ fallback'=FALSE /\ physical'=FALSE",
             r"seen'=TRUE /\ fallback'=fallback /\ physical'=FALSE", "FallbackBeforeFrame"),
        )
        for name,before,after,invariant in socket_parent_mutants:
            path = work / name
            path.mkdir()
            source = socket_parent.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match model")
            module = path / socket_parent.name
            module.write_text(source.replace(before,after,1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module,name,invariant=invariant,extra_support=socket_phase)
        socket_reuse = SPEC / "ModelSocketReuseSafety.tla"
        check(socket_reuse, socket_reuse.stem)
        reuse_mutants = (
            ("socket_reuse_keeps_idle_pin", r""" /\ active'=[active EXCEPT ![s]=idle]
  /\ idle'=0""", r""" /\ active'=[active EXCEPT ![s]=idle]
  /\ idle'=idle""", "OneOwner"),
            ("socket_reuse_stale_epoch", r"keep = (success /\ fresh /\ key#0 /\ stamps[active[s]]=epoch)",
             r"keep = (success /\ fresh /\ key#0)", "ReturnExact"),
            ("socket_reuse_failed_terminal", r"keep = (success /\ fresh /\ key#0 /\ stamps[active[s]]=epoch)",
             r"keep = (fresh /\ key#0 /\ stamps[active[s]]=epoch)", "ReturnExact"),
            ("socket_reuse_switch_keeps_idle", r"epoch'=epoch+1 /\ idle'=0", r"epoch'=epoch+1 /\ idle'=idle", "IdleCurrent"),
            ("socket_reuse_deactivate_keeps_idle", r"key#0 /\ key'=0 /\ idle'=0", r"key#0 /\ key'=0 /\ idle'=idle", "IdleCurrent"),
            ("socket_reuse_deactivated_return", r"keep = (success /\ fresh /\ key#0 /\ stamps[active[s]]=epoch)",
             r"keep = (success /\ fresh /\ stamps[active[s]]=epoch)", "ReturnExact"),
        )
        for name,before,after,invariant in reuse_mutants:
            path = work / name
            path.mkdir()
            source = socket_reuse.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match model")
            module = path / socket_reuse.name
            module.write_text(source.replace(before,after,1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION Spec\nCONSTANTS SocketLimit = 3 EpochLimit = 3\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module,name,invariant=invariant)
        socket_owner = SPEC / "ModelSocketOwnerSafety.tla"
        check(socket_owner, socket_owner.stem)
        socket_mutants = (
            ("socket_reuse_identity", "nextId' = nextId + 1", "nextId' = nextId", "FreshIdentity"),
            ("socket_drop_loses_join", r"detached' = detached \cup ({i} \cap pending)", "detached' = detached", "PendingOwned"),
            ("socket_shutdown_keeps_active", r"open' = FALSE /\ active' = {}", r"open' = FALSE /\ active' = active", "ClosedEmpty"),
            ("socket_submit_detached", r"i \in active /\ i \notin pending", r"i \in issued /\ i \notin pending", "SafeSubmission"),
        )
        for name, before, after, invariant in socket_mutants:
            path = work / name
            path.mkdir()
            module = path / socket_owner.name
            source = socket_owner.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match model")
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION Spec\nCONSTANTS Limit = 3 Capacity = 1\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant)
        recovery_phase = SPEC / "DeepSeekRecoveryPhase.tla"
        recovery_emitter = work / recovery_phase.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="deepseek_recovery_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", recovery_emitter)
        run(sys.executable, tool, "generate", "--emitter", recovery_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Sealed"}')
        check(recovery_phase, recovery_phase.stem)
        recovery_safety = SPEC / "DeepSeekRecoverySafety.tla"
        check(recovery_safety, recovery_safety.stem, extra_support=recovery_phase)
        recovery_mutants = (
            ("recovery_accepts_foreign_endpoint", r"/\ exact /\ safe", r"/\ safe", "ExactEndpoint"),
            ("recovery_accepts_wrong_semantics", r"/\ exact /\ safe", r"/\ exact", "ExactSemantics"),
        )
        for name, before, after, invariant in recovery_mutants:
            path = work / name
            path.mkdir()
            module = path / recovery_safety.name
            source = recovery_safety.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match model")
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=recovery_phase)
        hook_batch = SPEC / "ShapeHookBatchSafety.tla"
        check(hook_batch, hook_batch.stem, extra_support=shape)
        hook_mutants = (
            ("hook_join_drops_receipts", r'/\ state="TerminalStaged" /\ physical /\ pending=0',
             r'/\ state="TerminalStaged" /\ physical', "JoinedAfterReceipts"),
            ("hook_stage_loses_receipts", r"pending'=extent'", r"pending'=0", "ReceiptInventory"),
        )
        for name, before, after, invariant in hook_mutants:
            path = work / name
            path.mkdir()
            module = path / hook_batch.name
            source = hook_batch.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match the model")
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=shape)
        carrier = SPEC / "AnthropicKeepaliveCarrierSafety.tla"
        check(carrier, carrier.stem, extra_support=(cache_phase, shape))
        carrier_source = carrier.read_text()
        carrier_mutants = (
            ("anthropic_carrier_preaccept", r"epoch'=1 /\ carrier'=0", r"epoch'=1 /\ carrier'=1", "AcceptedCarrier"),
            ("anthropic_carrier_superseded", "carrier'=IF epoch=1 THEN 1 ELSE carrier", "carrier'=1", "LatestCarrier"),
            ("anthropic_carrier_stale_submit", r" /\ heartbeat=carrier", "", "ExactHeartbeatSubmit"),
        )
        for name, before, after, invariant in carrier_mutants:
            path = work / name
            path.mkdir()
            if before not in carrier_source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / carrier.name
            module.write_text(carrier_source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(f"SPECIFICATION Spec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=(cache_phase, shape))

        shape_mutants = (
            ("submit_unauthorized", r'/\ state="Prepared" /\ authorized /\ prepared',
             r'/\ state="Prepared" /\ prepared', "AuthorizedSubmit"),
            ("semantic_releases_lower", r'/\ UNCHANGED <<authorized,prepared,lower,physical>>',
             r"/\ lower'=FALSE /\ UNCHANGED <<authorized,prepared,physical>>", "LowerOwned", "Stage =="),
            ("prepared_cancel_keeps_wire", r""" /\ prepared'=FALSE /\ last'="cancel_prepared" """.strip(),
             r""" /\ prepared'=prepared /\ last'="cancel_prepared" """.strip(), "PreparedOwned"),
            ("join_without_physical", r'/\ state \in {"Submitted","Cancelling","TerminalStaged"} /\ physical',
             r'/\ state \in {"Submitted","Cancelling","TerminalStaged"}', "JoinedPhysical"),
        )
        source = shape_safety.read_text()
        for name, before, after, invariant, *marker in shape_mutants:
            path = work / name
            path.mkdir()
            cut = source.index(marker[0]) if marker else 0
            body = source[cut:]
            if before not in body:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / shape_safety.name
            module.write_text(source[:cut] + body.replace(before, after, 1))
            (path / "ShapeStreamSafety.cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=shape)
        poll = SPEC / "ModelObservationSlot.tla"
        poll_safety = SPEC / "ModelObservationSafety.tla"
        poll_emitter = work / poll.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="observation_slot.inc"', jacquard / "tools/emit_tla.cpp", "-o", poll_emitter)
        run(sys.executable, tool, "generate", "--emitter", poll_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Closed"}')
        check(poll, poll.stem)
        check(poll_safety, poll_safety.stem, extra_support=poll)
        reclaim = SPEC / "ObservationReclaimSafety.tla"
        check(reclaim, reclaim.stem, extra_support=poll)
        native_receipts = SPEC / "NativeOperationReceiptSafety.tla"
        check(native_receipts, native_receipts.stem, extra_support=poll)
        reused = work / "native_operation_reuse_before_producer_join"
        reused.mkdir()
        source = native_receipts.read_text()
        guard = r'/\ state="Idle" /\ consumed=joined /\ nextTicket<=MaxTicket'
        if source.count(guard) != 1:
            raise AssertionError("native operation reuse gate missing or ambiguous")
        (reused / native_receipts.name).write_text(source.replace(guard, r'/\ state="Idle" /\ nextTicket<=MaxTicket', 1))
        (reused / "NativeOperationReceiptSafety.cfg").write_text(
            "SPECIFICATION SafetySpec\nCONSTANT MaxTicket=3\n"
            "INVARIANT NoOverlappingOperation\nCHECK_DEADLOCK FALSE\n")
        check(reused / native_receipts.name, reused.name, invariant="NoOverlappingOperation", extra_support=poll)
        premature = work / "observation_reclaim_before_join"
        premature.mkdir()
        source = reclaim.read_text()
        gate = r"/\ consumed=joined "
        if source.count(gate) != 1:
            raise AssertionError("observation reclaim gate missing or ambiguous")
        (premature / reclaim.name).write_text(source.replace(gate, "", 1))
        (premature / "ObservationReclaimSafety.cfg").write_text(
            "SPECIFICATION SafetySpec\nCONSTANT MaxTicket=3\n"
            "INVARIANT ReclaimedAfterAccess\nCHECK_DEADLOCK FALSE\n"
        )
        check(premature / reclaim.name, premature.name, invariant="ReclaimedAfterAccess", extra_support=poll)
        for resource in ("BlockingReplyOwnership", "PublishedSlotSafety"):
            check(SPEC / f"{resource}.tla", resource)
        poll_mutants = (
            ("activity_publishes_credit", r""" /\ last'="activity"
  /\ UNCHANGED <<state,event,nextTicket,pending,queued,ready,delivered,dispatched>> """.strip(),
             r""" /\ last'="activity" /\ queued'=pending
  /\ UNCHANGED <<state,event,nextTicket,pending,ready,delivered,dispatched>> """.strip(), "ActivityKeepsCredit"),
            ("abandon_before_producer_join", r""" /\ state="Pending" /\ producerJoined /\ Next /\ event'="Abandon" """.strip(),
             r""" /\ state="Pending" /\ Next /\ event'="Abandon" """.strip(), "AbandonAfterJoin"),
            ("complete_without_dispatch", r'/\ state="Pending" /\ dispatched /\ queued=0',
             r'/\ state="Pending" /\ queued=0', "QueuedDispatched"),
            ("receipt_wrong_credit", r"queued'=pending", r"queued' \in 1..MaxTicket", "QueuedExact"),
            ("wake_without_value", r"/\ queued#0 /\ ~ready", r"/\ ~ready", "WakeAfterValue"),
            ("take_wrong_credit", r"/\ ticket=pending /\ queued=ticket /\ ready",
             r"/\ queued#0 /\ ready", "TakeExact"),
            ("pop_before_wake", r"/\ ticket=pending /\ queued=ticket /\ ready",
             r"/\ ticket=pending /\ queued=ticket", "TakeAfterWake"),
            ("refuse_dispatched_credit", r""" /\ state="Pending" /\ ~dispatched /\ Next /\ event'="Refuse" """.strip(),
             r""" /\ state="Pending" /\ Next /\ event'="Refuse" """.strip(), "DispatchOwned"),
        )
        source = poll_safety.read_text()
        for name, before, after, invariant in poll_mutants:
            path = work / name
            path.mkdir()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / poll_safety.name
            module.write_text(source.replace(before, after, 1))
            (path / "ModelObservationSafety.cfg").write_text(
                f"SPECIFICATION SafetySpec\nCONSTANT MaxTicket=3\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=poll)
        left = SPEC / "ModelLeftPhase.tla"
        left_safety = SPEC / "ModelLeftSafety.tla"
        left_emitter = work / left.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="left_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", left_emitter)
        run(sys.executable, tool, "generate", "--emitter", left_emitter, "--output", SPEC,
            "--check", "--terminals", '{}')
        check(left, left.stem)
        check(left_safety, left_safety.stem, extra_support=left)
        left_mutants = (
            ("replace_stale_left", r"/\ base=token /\ attempted'=base", r"/\ attempted'=base", "BaseExact", "Replace =="),
            ("append_stale_left", r"/\ base=token /\ attempted'=base", r"/\ attempted'=base", "BaseExact", "Append =="),
            ("append_duplicate_left", r"/\ addition \notin ids /\ right'=addition", r"/\ right'=addition", "PromotionExact", "Append =="),
            ("append_wrong_parent", r"parent'=token", r"parent'=0", "PromotionExact", "Append =="),
            ("resolve_stale_left", r"/\ base=token /\ attempted'=base", r"/\ attempted'=base", "ResolveExact", "Resolve =="),
            ("right_overlaps_left", r"/\ item \notin ids /\ right'=item", r"/\ right'=item", "RightDisjoint", "Resolve =="),
            ("forget_wrong_left", r"/\ base=token /\ attempted'=base", r"/\ attempted'=base", "BaseExact", "Forget =="),
        )
        source = left_safety.read_text()
        for name, before, after, invariant, marker in left_mutants:
            path = work / name
            path.mkdir()
            cut = source.index(marker)
            body = source[cut:]
            if before not in body:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / left_safety.name
            module.write_text(source[:cut] + body.replace(before, after, 1))
            (path / "ModelLeftSafety.cfg").write_text(
                f"SPECIFICATION SafetySpec\nCONSTANT MaxToken=3\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=left)
        batch = SPEC / "HistoryProjectionBatchSafety.tla"
        check(batch, batch.stem)
        for name, base_module, before, after, invariant, support in (
            ("history_wrong_token", batch, r"/\ token=current /\ requested'=token",
             r"/\ requested'=token", "ExactSource", None),
            ("history_reuses_old_batch", batch, r"/\ cached=current", r"/\ TRUE", "ExactSource", None),
            ("history_inherits_changed_wire", batch, r"wire'=current+1 /\ cached'=cached",
             r"wire'=current+1 /\ cached'=current+1", "CacheExact", None),
            ("history_wrong_cached_value", batch, r"batch'=wire", r"batch'=1", "CacheExact", None),
            ("recipe_same_length_alias", SPEC / "ModelLeftRecipeSafety.tla", r"/\ incoming=recipe /\ asked'=incoming",
             r"/\ Len(incoming)=Len(recipe) /\ asked'=incoming", "ExactReuse", left),
            ("recipe_false_ancestry", SPEC / "ModelLeftRecipeSafety.tla",
             r"/\ Len(incoming)>Len(recipe) /\ SubSeq(incoming,1,Len(recipe))=recipe",
             r"/\ Len(incoming)>Len(recipe)", "ExactAppend", left),
            ("recipe_recompiles_stable_fragments", SPEC / "ModelLeftRecipeSafety.tla",
             r"prepared'=Len(incoming)-Len(recipe)", r"prepared'=Len(incoming)", "ExactAppend", left),
        ):
            if name == "recipe_same_length_alias":
                check(base_module, base_module.stem, extra_support=left)
            path = work / name
            path.mkdir()
            original = base_module.read_text()
            if before not in original:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / base_module.name
            module.write_text(original.replace(before, after, 1))
            specification = "Spec" if support is None else "SafetySpec"
            (path / (base_module.stem + ".cfg")).write_text(
                f"SPECIFICATION {specification}\nCONSTANT MaxToken=3\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=support)
        exchange = SPEC / "JsonExchangePhase.tla"
        exchange_safety = SPEC / "JsonExchangeSafety.tla"
        exchange_emitter = work / exchange.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="json_exchange_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", exchange_emitter)
        run(sys.executable, tool, "generate", "--emitter", exchange_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Joined", "Unresolved"}')
        check(exchange, exchange.stem)
        check(exchange_safety, exchange_safety.stem, extra_support=exchange)
        for name, before, after, invariant, marker in (
            ("json_body_before_head", r'/\ state="Receiving" /\ head /\ ~rejected',
             r'/\ state \in {"WaitingHead","Receiving"}', "BodyAfterHead", "Body =="),
            ("json_join_without_physical", r'/\ state \in {"WaitingHead","Receiving","Rejecting"} /\ physical',
             r'/\ state \in {"WaitingHead","Receiving","Rejecting"}', "JoinedPhysical", "Join =="),
            ("json_unresolved_loses_pin", r"/\ UNCHANGED <<head,rejected,physical,lower>>",
             r"/\ lower'=FALSE /\ UNCHANGED <<head,rejected,physical>>", "UnresolvedRetains", "Unresolved =="),
            ("json_reject_settles_early", r"/\ UNCHANGED <<head,physical,lower,settled>>",
             r"/\ settled'=TRUE /\ UNCHANGED <<head,physical,lower>>", "SettlementExact", "Reject =="),
        ):
            path = work / name
            path.mkdir()
            source = exchange_safety.read_text()
            cut = source.index(marker)
            body = source[cut:]
            if before not in body:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / exchange_safety.name
            module.write_text(source[:cut] + body.replace(before, after, 1))
            (path / "JsonExchangeSafety.cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=exchange)
        draft = SPEC / "SemanticDraftPhase.tla"
        draft_safety = SPEC / "SemanticDraftSafety.tla"
        draft_emitter = work / draft.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="semantic_draft_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", draft_emitter)
        run(sys.executable, tool, "generate", "--emitter", draft_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Sealed", "Refused"}')
        check(draft, draft.stem)
        check(draft_safety, draft_safety.stem, extra_support=draft)
        for name, before, after, invariant in (
            ("semantic_write_after_finish", r""" /\ state="Open" /\ Next /\ event'="Write" """.strip(),
             r""" /\ state \in {"Open","Finished"} /\ state'=state /\ event'="Write" """.strip(), "WriteOpen"),
            ("semantic_changed_finish", r'/\ reason \in {"none",r}', r'/\ TRUE', "FinishStable"),
            ("semantic_seal_wrong_parts", r'/\ (parts \/ reason="filter") /\ (reason="length" \/ (tools = (reason="tools")))',
             r'/\ TRUE', "SealContent"),
            ("semantic_empty_wrong_reason", r'/\ ~parts /\ reason="length"', r'/\ ~parts', "SealContent"),
        ):
            path = work / name
            path.mkdir()
            source = draft_safety.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / draft_safety.name
            module.write_text(source.replace(before, after, 1))
            (path / "SemanticDraftSafety.cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=draft)
        block = SPEC / "AnthropicBlockPhase.tla"
        block_safety = SPEC / "AnthropicBlockSafety.tla"
        block_emitter = work / block.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="anthropic_block_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", block_emitter)
        run(sys.executable, tool, "generate", "--emitter", block_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Stopped"}')
        check(block, block.stem)
        check(block_safety, block_safety.stem, extra_support=block)
        for name, before, after, invariant, marker in (
            ("anthropic_wrong_open_index", r"/\ i=committed+1", r"/\ TRUE", "OpenExact", "Open =="),
            ("anthropic_open_after_finish", r"/\ committed<Limit /\ ~finished", r"/\ committed<Limit", "OpenBeforeFinish", "Open =="),
            ("anthropic_wrong_delta_index", r"/\ i=openIndex", r"/\ TRUE", "DeltaExact", "Delta =="),
            ("anthropic_wrong_delta_kind", r"/\ k=kind", r"/\ TRUE", "DeltaExact", "Delta =="),
            ("anthropic_close_without_signature", r'/\ (kind#"thinking" \/ signature)', r"/\ TRUE", "CommitExact", "Close =="),
            ("anthropic_wrong_close_index", r"/\ i=openIndex", r"/\ TRUE", "CommitExact", "Close =="),
            ("anthropic_abandon_wrong_kind", r'/\ kind="tool"', r"/\ TRUE", "AbandonExact", "Abandon =="),
            ("anthropic_abandon_commits", r"/\ committed'=committed", r"/\ committed'=committed+1", "AbandonExact", "Abandon =="),
            ("anthropic_abandon_not_finished", r"/\ finished'=TRUE", r"/\ finished'=FALSE", "AbandonExact", "Abandon =="),
        ):
            path = work / name
            path.mkdir()
            source = block_safety.read_text()
            cut = source.index(marker)
            body = source[cut:]
            if before not in body:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / block_safety.name
            module.write_text(source[:cut] + body.replace(before, after, 1))
            (path / "AnthropicBlockSafety.cfg").write_text(
                f"SPECIFICATION SafetySpec\nCONSTANT Limit=2\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=block)
        item = SPEC / "ResponsesItemPhase.tla"
        item_safety = SPEC / "ResponsesItemSafety.tla"
        item_emitter = work / item.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="responses_item_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", item_emitter)
        run(sys.executable, tool, "generate", "--emitter", item_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Settled"}')
        check(item, item.stem)
        check(item_safety, item_safety.stem, extra_support=item)
        subscription = SPEC / "SubscriptionResponseSafety.tla"
        check(subscription, subscription.stem, extra_support=item)
        subscription_mutants = (
            ("subscription_foreign_open", r"""event' = "OpenItem" /\ candidate""", "event' = \"OpenItem\"", "NamespaceExact"),
            ("subscription_foreign_close", r"""event' = "CloseItem" /\ candidate""", "event' = \"CloseItem\"", "NamespaceExact"),
            ("subscription_foreign_terminal", r"""event' = "Settle" /\ candidate""", "event' = \"Settle\"", "NamespaceExact"),
            ("subscription_incomplete_success", r'/\ terminalKind = "completed"', r'/\ TRUE', "CompletedOnly"),
        )
        for name, before, after, invariant in subscription_mutants:
            path = work / name
            path.mkdir()
            source = subscription.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / subscription.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=item)
        for name, before, after, invariant, marker in (
            ("responses_wrong_item", r"/\ i=committed+1", r"/\ TRUE", "ItemExact", "OpenItem =="),
            ("responses_wrong_block", r"/\ b=blocks+1", r"/\ TRUE", "BlockExact", "OpenBlock =="),
            ("responses_block_on_tool", r'/\ kind \in {"message","reasoning"}', r"/\ TRUE", "BlockExact", "OpenBlock =="),
            ("responses_wrong_text_index", r"/\ b=openBlock", r"/\ TRUE", "TextExact", "Text =="),
            ("responses_wrong_arguments_kind", r'/\ kind="tool"', r"/\ TRUE", "ArgumentsExact", "Arguments =="),
            ("responses_block_content_differs", r"evidence'=TRUE", r"evidence' \in BOOLEAN", "CloseBlockExact", "CloseBlock =="),
            ("responses_item_content_differs", r"evidence'=TRUE", r"evidence' \in BOOLEAN", "CloseItemExact", "CloseItem =="),
            ("responses_terminal_unverified", r"evidence'=TRUE", r"evidence' \in BOOLEAN", "SettledExact", "Settle =="),
            ("responses_incomplete_tool_authority", r'IF kind="tool" /\ ~incomplete THEN', r'IF kind="tool" THEN', "NoIncompleteAuthority", "CloseItem =="),
            ("responses_incomplete_success", r'(withheld={} \/ reason \in {"length","filter"})', r'TRUE', "TerminalWithheld", "Settle =="),
        ):
            path = work / name
            path.mkdir()
            source = item_safety.read_text()
            cut = source.index(marker)
            body = source[cut:]
            if before not in body:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / item_safety.name
            module.write_text(source[:cut] + body.replace(before, after, 1))
            (path / "ResponsesItemSafety.cfg").write_text(
                f"SPECIFICATION SafetySpec\nCONSTANT Limit=2\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=item)
        step = SPEC / "InteractionStepPhase.tla"
        step_safety = SPEC / "InteractionStepSafety.tla"
        step_emitter = work / step.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="interaction_step_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", step_emitter)
        run(sys.executable, tool, "generate", "--emitter", step_emitter, "--output", SPEC,
            "--check", "--terminals", '{"Settled"}')
        check(step, step.stem)
        check(step_safety, step_safety.stem, extra_support=step)
        for name, before, after, invariant, marker in (
            ("interaction_wrong_open_index", r"/\ i=committed+1", r"/\ TRUE", "ActiveExact", "Open =="),
            ("interaction_wrong_delta_index", r"/\ i=active", r"/\ TRUE", "DeltaExact", "Delta =="),
            ("interaction_wrong_delta_kind", r"/\ k=kind", r"/\ TRUE", "DeltaExact", "Delta =="),
            ("interaction_signature_changes", r"/\ signature \in {0,s}", r"/\ TRUE", "SignatureStable", "Sign =="),
            ("interaction_wrong_close_index", r"/\ i=active", r"/\ TRUE", "CloseExact", "Close =="),
            ("interaction_invalid_close", r"consistent'=TRUE", r"consistent' \in BOOLEAN", "CloseExact", "Close =="),
            ("interaction_invalid_final", r"consistent'=TRUE", r"consistent' \in BOOLEAN", "SettledExact", "Settle =="),
        ):
            path = work / name
            path.mkdir()
            source = step_safety.read_text()
            cut = source.index(marker)
            body = source[cut:]
            if before not in body:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / step_safety.name
            module.write_text(source[:cut] + body.replace(before, after, 1))
            (path / "InteractionStepSafety.cfg").write_text(
                f"SPECIFICATION SafetySpec\nCONSTANT Limit=2\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=step)
        budget = SPEC / "BudgetBookSafety.tla"
        # The policy-partition dimension increases the exact bounded state space.
        check(budget, budget.stem, heap="512m", timeout=180)
        for name, before, after, invariant, marker in (
            ("budget_wrong_facts_same_length", "facts'=IF pins=recipe THEN facts ELSE Facts(pins)",
             "facts'=IF Len(pins)=Len(recipe) THEN facts ELSE Facts(pins)", "ExactFacts", "Measure =="),
            ("budget_remeasure_stable", "prepared'=Changed(recipe,pins)", "prepared'=Len(pins)", "StablePrepared", "Measure =="),
            ("budget_match_by_size", "Prefix(current',boundary)", "Len(current')>=Len(boundary)", "MatchExact", "Measure =="),
            ("budget_match_wrong_tools", r"/\ tool=boundaryTools", r"/\ TRUE", "MatchExact", "Measure =="),
            ("budget_match_wrong_partition", r"/\ key=boundaryPartition", r"/\ TRUE", "MatchExact", "Measure =="),
            ("budget_baseline_without_match", "baseline'=IF matched' THEN boundaryTokens ELSE 0", "baseline'=boundaryTokens", "BaselineExact", "Measure =="),
            ("budget_refusal_changes_recipe", r"/\ UNCHANGED <<recipe,facts,prepared,current", r"/\ recipe'= <<1>> /\ UNCHANGED <<facts,prepared,current", "RefusalRetains", "Refuse =="),
        ):
            path = work / name
            path.mkdir()
            source = budget.read_text()
            cut = source.index(marker)
            body = source[cut:]
            if before not in body:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / budget.name
            module.write_text(source[:cut] + body.replace(before, after, 1))
            (path / "BudgetBookSafety.cfg").write_text(
                f"SPECIFICATION Spec\nCONSTANT Max=2\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, heap="512m", timeout=180)
        usage = SPEC / "UsagePrefixSafety.tla"
        check(usage, usage.stem, heap="512m", timeout=180)
        source = usage.read_text()
        for name, before, after in (
            ("usage_latest_request", "<<r, response>>", "<<latest, response>>"),
            ("usage_old_profile", "[published EXCEPT ![profile]", "[published EXCEPT ![issuedAt[r]]"),
            ("usage_live_policy", "![profile][measuredPolicy[r]]", "![profile][livePolicy]"),
            ("usage_latest_policy", "![profile][measuredPolicy[r]]", "![profile][measuredPolicy[latest]]"),
            ("usage_wrong_receipt", "published' = IF r = wanted", "published' = IF TRUE"),
        ):
            if source.count(before) != 1:
                raise AssertionError(f"mutant {name} did not select one update")
            path = work / name
            path.mkdir()
            module = path / usage.name
            module.write_text(source.replace(before, after, 1))
            (path / "UsagePrefixSafety.cfg").write_text(usage.with_suffix(".cfg").read_text())
            check(module, name, invariant="ExactPublication", heap="512m", timeout=180)
        count_cache = SPEC / "CountCacheSafety.tla"
        check(count_cache, count_cache.stem)
        for name, before, after, invariant, marker in (
            ("count_cache_before_join", r"/\ joined /\ success", r"/\ success", "PublishJoined", "Publish =="),
            ("count_cache_failed_result", r"/\ joined /\ success", r"/\ joined", "PublishJoined", "Publish =="),
            ("count_cache_wrong_generation", r"/\ pendingGeneration=generation", r"/\ TRUE", "GenerationExact", "Publish =="),
            ("count_cache_wrong_digest", r"/\ cachedDigest=digest", r"/\ TRUE", "ReuseExact", "Lookup =="),
            ("count_cache_retain_old_generation", r"/\ cachedDigest'=0 /\ cachedGeneration'=0", r"/\ UNCHANGED <<cachedDigest,cachedGeneration>>", "GenerationExact", "Replace =="),
        ):
            path = work / name
            path.mkdir()
            source = count_cache.read_text()
            cut = source.index(marker)
            body = source[cut:]
            if before not in body:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / count_cache.name
            module.write_text(source[:cut] + body.replace(before, after, 1))
            (path / "CountCacheSafety.cfg").write_text(
                f"SPECIFICATION Spec\nCONSTANT MaxGeneration=2\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant)
        phase = SPEC / "CompactAdmissionPhase.tla"
        compact = SPEC / "CompactAdmissionSafety.tla"
        emitter = work / phase.stem
        run(args.cxx, "-std=c++14", f"-I{jacquard / 'include'}", f"-I{DSL}",
            '-DSM_DEF="compact_admission_phase.inc"', jacquard / "tools/emit_tla.cpp", "-o", emitter)
        run(sys.executable, tool, "generate", "--emitter", emitter, "--output", SPEC,
            "--check", "--terminals", '{"Complete", "Refused"}')
        check(phase, phase.stem)
        check(compact, compact.stem, extra_support=phase)
        for name, target, before, after, invariant in (
            ("compact_early_accept", phase, 'state = "Binding" /\\ state\' = "Complete"',
             'state = "Submit" /\\ state\' = "Complete"', "SuccessorChecked"),
            ("compact_early_binding", phase, 'state = "Successor" /\\ state\' = "Binding"',
             'state = "Submit" /\\ state\' = "Binding"', "BudgetChecked"),
            ("compact_unsolicited_count", phase, 'state = "Pending" /\\ state\' = "PendingCount"',
             'state = "Source" /\\ state\' = "PendingCount"', "CountRequested"),
            ("compact_ignore_price_limit", compact, r'((resident /\ premium /\ state = "Source")', '(FALSE',
             "ResidentPriceBound"),
            ("compact_early_charge", compact, "charged' = (charged", r"""charged' = (charged \/ (premium /\ event' = "Authorize")""",
             "ChargeExact"),
        ):
            path = work / name
            path.mkdir()
            source = target.read_text()
            if source.count(before) != 1:
                raise AssertionError(f"mutant {name} did not select one update")
            (path / phase.name).write_text(phase.read_text())
            module = path / compact.name
            module.write_text(compact.read_text())
            (path / target.name).write_text(source.replace(before, after))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=path / phase.name)
        compact_owner = SPEC / "CompactCountOwnership.tla"
        check(compact_owner, compact_owner.stem, extra_support=phase)
        physical = SPEC / "CompactPhysicalJoinSafety.tla"
        check(physical, physical.stem, extra_support=phase)
        path = work / "compact_unjoined_publication"
        path.mkdir()
        source = physical.read_text()
        before = 'Control ==\n  /\\ ~retired /\\ carrier=0'
        after = 'Control ==\n  /\\ ~retired'
        if source.count(before) != 1:
            raise AssertionError("compact physical join mutant did not select one guard")
        module = path / physical.name
        module.write_text(source.replace(before, after, 1))
        module.with_suffix(".cfg").write_text("SPECIFICATION SpecJoined\nINVARIANT NoUnjoinedPublication\nCHECK_DEADLOCK FALSE\n")
        check(module, "compact_unjoined_publication", invariant="NoUnjoinedPublication", extra_support=phase)
        path = work / "compact_abandoned_resubmit"
        path.mkdir()
        before = '/\\ ~retired /\\ carrier=0 /\\ ~abandoned /\\ state \\in PhysicalStages'
        after = '/\\ ~retired /\\ carrier=0 /\\ state \\in PhysicalStages'
        if source.count(before) != 1:
            raise AssertionError("compact abandoned carrier mutant did not select one guard")
        module = path / physical.name
        module.write_text(source.replace(before, after, 1))
        module.with_suffix(".cfg").write_text("SPECIFICATION SpecJoined\nINVARIANT NoDuplicateSubmission\nCHECK_DEADLOCK FALSE\n")
        check(module, "compact_abandoned_resubmit", invariant="NoDuplicateSubmission", extra_support=phase)
        for name, before, after, invariant in (
            ("compact_stale_owner_count", "IF live /\\ receipt=active", "IF live /\\ receipt[2]=active[2]", "AppliedExact"),
            ("compact_wrong_target_count", "IF live /\\ receipt=active",
             "IF live /\\ receipt[1]=active[1] /\\ receipt[2]=active[2]", "AppliedExact"),
        ):
            path = work / name
            path.mkdir()
            source = compact_owner.read_text()
            if source.count(before) != 1:
                raise AssertionError(f"mutant {name} did not select one update")
            module = path / compact_owner.name
            # Model a corrupt, differently targeted receipt for the target mutant.
            if name == "compact_wrong_target_count":
                source = source.replace(r"outstanding'=outstanding \cup {active'}",
                                        r"outstanding'=outstanding \cup {active', <<owner,state,3-target>>}", 1)
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION SpecOwner\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=phase)
        path = work / "compact_unjoined_submission"
        path.mkdir()
        original = compact_owner.read_text()
        mutant = original.replace('{"Describe","Binding"}', '{"Describe","Submit","Binding"}', 1).replace(
            '{"Authorize","Accept","Reject"}', '{"Authorize","Submitted","Accept","Reject"}', 1)
        if mutant == original:
            raise AssertionError("compact submission mutant did not change the model")
        module = path / compact_owner.name
        module.write_text(mutant)
        module.with_suffix(".cfg").write_text(
            "SPECIFICATION SpecOwner\nINVARIANT SubmissionJoined\nCHECK_DEADLOCK FALSE\n")
        check(module, "compact_unjoined_submission", invariant="SubmissionJoined", extra_support=phase)
        path = work / "compact_unretired_success"
        path.mkdir()
        module = path / compact_owner.name
        source = compact_owner.read_text()
        before = """live'=IF event'="Accept" THEN FALSE ELSE live"""
        if before not in source:
            raise AssertionError("compact retirement mutant did not select one update")
        module.write_text(source.replace(before, "live'=live", 1))
        module.with_suffix(".cfg").write_text(
            "SPECIFICATION SpecOwner\nINVARIANT CompleteRetired\nCHECK_DEADLOCK FALSE\n")
        check(module, "compact_unretired_success", invariant="CompleteRetired", extra_support=phase)
        compact_evidence = SPEC / "CompactEvidenceSafety.tla"
        check(compact_evidence, compact_evidence.stem, extra_support=phase)
        for name, before, after, invariant in (
            ("compact_missing_evidence", r"""/\ (event'="Authorize" => sourceReady /\ (~pendingNeeded \/ pendingReady))""",
             r'/\ TRUE', "EvidenceOrdered"),
            ("compact_pending_before_source", r'/\ sourceReady /\ pendingNeeded /\ ~pendingReady',
             r'/\ pendingNeeded /\ ~pendingReady', "PendingOrdered"),
            ("compact_marker_not_retained", r"""markerReady'=(markerReady \/ event'="Authorize")""",
             "markerReady'=markerReady", "MarkerReady"),
            ("compact_proposal_not_joined", r"""proposalReady'=(proposalReady \/ event'="Submitted")""",
             "proposalReady'=proposalReady", "ProposalJoined"),
            ("compact_wrong_successor_replay", r"""/\ (event'="CheckSuccessor" => proposalReady /\ replayExact /\ budgeted)""",
             r"""/\ (event'="CheckSuccessor" => proposalReady)""", "CountExact"),
            ("compact_unmeasured_successor", r"""/\ (event'="CheckSuccessor" => proposalReady /\ replayExact /\ budgeted)""",
             r"""/\ (event'="CheckSuccessor" => proposalReady /\ replayExact)""", "CountExact"),
            ("compact_missing_successor_base", r"""baseReady'=(baseReady \/ event'="Authorize")""",
             "baseReady'=baseReady", "BaseRetained"),
            ("compact_wrong_bound_count", """published'=IF event'="Accept" THEN counted ELSE published""",
             """published'=IF event'="Accept" THEN (counted+1)%3 ELSE published""", "PublicationExact"),
        ):
            path = work / name
            path.mkdir()
            source = compact_evidence.read_text()
            if source.count(before) != 1:
                raise AssertionError(f"mutant {name} did not select one update")
            module = path / compact_evidence.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION EvidenceSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=phase)
        aux = SPEC / "AuxStreamSafety.tla"
        shape_phase = SPEC / "ShapeStreamPhase.tla"
        check(aux, aux.stem, extra_support=shape_phase)
        for name, before, after, invariant in (
            ("aux_join_before_physical", r"/\ (~submitted \/ physical)", r"/\ TRUE", "SuccessJoined"),
            ("aux_wrong_operation", '{operation,"failure","cancelled"}', r'Operations \cup {"failure","cancelled"}', "SuccessExact"),
            ("aux_success_before_submission", r"IF submitted /\ state#", "IF state#", "SuccessJoined"),
            ("aux_success_after_staged_failure", r'/\ (~staged \/ operation="generate")', r"/\ TRUE", "AuxSuccessNotStaged"),
        ):
            path = work / name
            path.mkdir()
            source = aux.read_text()
            if before not in source:
                raise AssertionError(f"mutant {name} did not match the model")
            module = path / aux.name
            module.write_text(source.replace(before, after, 1))
            (path / "AuxStreamSafety.cfg").write_text(
                f"SPECIFICATION SafetySpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, invariant=invariant, extra_support=shape_phase)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
