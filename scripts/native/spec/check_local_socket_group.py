"""Check generated local socket group admission and exact route/physical join guards."""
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
    safety = SPEC / "LocalSocketGroupSafety.tla"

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

    with tempfile.TemporaryDirectory(prefix="pal-local-socket-group-") as directory:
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
            ("partial_mount", 'mounted=Endpoints /\\ Next /\\ event\'="Start"', 'Next /\\ event\'="Start"', "AllMountsBeforeServing"),
            ("same_peer", "Scope(immediate')#Scope(main)", "TRUE", "NoSamePeerImmediate"),
            ("wrong_route", "delivered'=expected'", r"delivered' \in Routes", "ExactDelivery"),
            ("premature_join", 'joined=attempted /\\ Next /\\ event\'="Joined"', 'Next /\\ event\'="Joined"', "JoinedAll"),
            ("hidden_debt", "success'=(debt={})", "success'=TRUE", "SuccessWithoutDebt"),
            ("admit_pending_close", 'main=NoRoute /\\ immediate=NoRoute /\\ Next /\\ event\'="Close"', 'Next /\\ event\'="Close"', "NoPendingAfterClose"),
            ("passive_ingress", r"main' \in Routes", r"main' \in Endpoints \X (1..2) \X (1..2)", "HumanRoutesOnly"),
            ("wrong_provider_slot", r"main'[1]=sourceSlot'", "TRUE", "ExactIngressSlot"),
            ("provider_control_spoof", r"/\ plain' /\ matched'", "", "NativeControlClass"),
            ("namespace_collision", "r[1]*4+r[2]", "r[2]", "NamespaceDisjoint"),
        ):
            if before not in source:
                raise RuntimeError(f"missing mutant source: {name}")
            mutant = work / name
            mutant.mkdir()
            module = mutant / safety.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION GroupSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)

        configured = SPEC / "ConfiguredProviderAdmissionSafety.tla"
        check(configured, "configured_provider", True)
        source = configured.read_text()
        for name, before, after, invariant in (
            ("provider_ambiguous", "IF claims=1", "IF TRUE", "ExactClaim"),
            ("provider_disabled", r"IF ~enabled \/ removing", "IF FALSE", "ActiveProviderOnly"),
            ("provider_version", r"registered /\ exactVersion /\ dependencies", "dependencies", "ExactRegistration"),
            ("provider_dependency", r"registered /\ exactVersion /\ dependencies", r"registered /\ exactVersion", "DependencyFence"),
            ("provider_early_load", r'/\ projection="selected" /\ ~loaded', r'/\ ~loaded', "NoLoadBeforeSelection"),
        ):
            if before not in source:
                raise RuntimeError(f"missing mutant source: {name}")
            mutant = work / name
            mutant.mkdir()
            module = mutant / configured.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION ColdSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)

        language = SPEC / "PhysicalLanguageImageSafety.tla"
        check(language, "physical_language_image", True)
        source = language.read_text()
        for name, before, after, invariant in (
            ("image_eager_load", r'/\ selected#{} /\ ~loaded', r'/\ ~loaded', "LazyImage"),
            ("image_finalize_live", r'joined=created /\ objects={} /\ debt={}', r'joined=created /\ debt={}', "FinalizeAfterPhysical"),
            ("image_finalize_debt", r'joined=created /\ objects={} /\ debt={}', r'joined=created /\ objects={}', "FinalizeAfterPhysical"),
            ("image_unload_live_interpreter", r'(finalized \/ ~initialized) /\ objects={} /\ debt={}', r'objects={} /\ debt={}', "UnloadAfterInterpreter"),
        ):
            if before not in source:
                raise RuntimeError(f"missing mutant source: {name}")
            mutant = work / name
            mutant.mkdir()
            module = mutant / language.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION ImageSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        review = SPEC / "ReviewHumanIngressSafety.tla"
        check(review, "review_human_ingress", True)
        source = review.read_text()
        for name, before, after, invariant in (
            ("review_forged_ingress", r"active'=(current' /\ human')", "active'=TRUE", "HumanAuthority"),
            ("review_wrong_owner", r'active /\ owner /\ ~authorized', r'active /\ ~authorized', "ResumeOwner"),
            ("review_unbound_authorization", r'active /\ owner /\ ~authorized', r'active /\ owner', "ResumeOwner"),
            ("review_premature_root_release", r'state="Closed" /\ ~active /\ ~joined', r'state="Closed" /\ ~joined', "JoinAfterReceipt"),
        ):
            if before not in source:
                raise RuntimeError(f"missing mutant source: {name}")
            mutant = work / name
            mutant.mkdir()
            module = mutant / review.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION ReviewSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        cards = SPEC / "ReviewCardAuthoritySafety.tla"
        check(cards, "review_card_authority", True)
        source = cards.read_text()
        for name, before, after, invariant in (
            ('review_card_wrong_scope', "/\\ selectedScope'=cardScope", '', 'ExactScope'),
            ('review_card_wrong_token', "/\\ tokenExact'\n", '\n', 'ExactSelection'),
            ('review_card_wrong_input', "/\\ inputExact'\n", '\n', 'ExactSelection'),
            ('review_card_stale_revision', '/\\ cardRev=revision', '', 'ExactRevision'),
            ('review_card_retained_on_close', 'cardScope\'=IF event\'="Joined" THEN 0 ELSE cardScope', "cardScope'=cardScope", 'RetiredCards'),
        ):
            if before not in source:
                raise RuntimeError(f"missing mutant source: {name}")
            mutant = work / name
            mutant.mkdir()
            module = mutant / cards.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION CardSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        capability = SPEC / "PhysicalCardCapabilitySafety.tla"
        check(capability, "physical_card_capability", True)
        source = capability.read_text()
        for name, before, after, invariant in (
            ('physical_card_unadvertised', 'state="Serving" /\\ capable', 'state="Serving"', 'CapabilityExact'),
            ('physical_card_selection_without_capability', "THEN capable /\\ eventInteraction'", "THEN eventInteraction'", 'SelectionCapability'),
            ('physical_card_selection_from_plain_input', "THEN capable /\\ eventInteraction'", 'THEN capable', 'EventClassExact'),
            ('physical_card_interaction_as_text', "ELSE ~eventInteraction'", 'ELSE TRUE', 'EventClassExact'),
):
            if before not in source:
                raise RuntimeError(f"missing mutant source: {name}")
            mutant = work / name
            mutant.mkdir()
            module = mutant / capability.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION CardSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        refresh = SPEC / "MemoryIndexRefreshSafety.tla"
        check(refresh, "memory_index_refresh", True)
        source = refresh.read_text()
        for name, before, after, invariant in (
            ("refresh_unpermitted", r"/\ permitted /\ exact", r"/\ exact", "AdmittedAuthority"),
            ("refresh_nonhuman", r"/\ valid /\ human", r"/\ valid", "AdmittedAuthority"),
            ("refresh_wrong_generation", r"/\ exact /\ valid", r"/\ valid", "AdmittedAuthority"),
            ("refresh_concurrent_review", r'/\ ~refresh /\ ~review /\ permitted', r'/\ ~refresh /\ permitted', "ExclusiveEffects"),
            ("refresh_early_join", r'/\ refresh /\ receipt /\ refresh', r'/\ refresh /\ refresh', "JoinedReceipt"),
            ("refresh_finalize_active", r'state="Closed" /\ ~refresh /\ ~review', r'state="Closed" /\ ~review', "FinalizeAfterAll"),
        ):
            if before not in source:
                raise RuntimeError(f"missing mutant source: {name}")
            mutant = work / name
            mutant.mkdir()
            module = mutant / refresh.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION RefreshSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
        provider = SPEC / "ReviewProviderBindingSafety.tla"
        check(provider, "review_provider_binding", True)
        source = provider.read_text()
        for name, before, after, invariant in (
            ('review_provider_unapproved', '/\\ approved /\\ generationOK', '/\\ generationOK', 'ExactApproval'),
            ('review_provider_wrong_generation', '/\\ generationOK /\\ sourceOK', '/\\ sourceOK', 'ExactGeneration'),
            ('review_provider_unverified_source', '/\\ sourceOK /\\ ~receipt', '/\\ ~receipt', 'ExactSource'),
            ('review_provider_duplicate_commit', '/\\ ~receipt /\\ calls<2', '/\\ calls<2', 'NoRepeatedCommittedBatch'),
            ('review_provider_settle_missing_receipt', '/\\ active /\\ receipt\n', '/\\ active\n', 'SettlementReceipt'),
            ('review_provider_finalize_live_review', 'state="Closed" /\\ ~active /\\ ~finalized', 'state="Closed" /\\ ~finalized', 'FinalizeAfterBoth'),
            ('review_provider_finalize_live_physical', 'state="Closed" /\\ ~active /\\ ~finalized', '~active /\\ ~finalized', 'FinalizeAfterBoth'),
):
            if before not in source:
                raise RuntimeError(f"missing mutant source: {name}")
            mutant = work / name
            mutant.mkdir()
            module = mutant / provider.name
            module.write_text(source.replace(before, after, 1))
            module.with_suffix(".cfg").write_text(
                f"SPECIFICATION ReviewSpec\nINVARIANT {invariant}\nCHECK_DEADLOCK FALSE\n")
            check(module, name, True, invariant)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
