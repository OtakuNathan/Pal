"""Native output geometry, Unicode parity and conservative delivery proofs."""
from __future__ import annotations

import itertools
from dataclasses import replace
from pathlib import Path
from types import SimpleNamespace

import pytest

from pal.execution.contracts import ToolCallBudget
from pal.execution.native_output_rules import native_output_rules
from pal.execution.native_result_rules import native_result_rules
from pal.execution.output_rules import (
    MetadataField, OMISSION_MARKER, OutputCode, OutputRuleError, PresentationFacts, PresentationKind,
    PreviewKind, PYTHON_OUTPUT_RULES, render_preview,
)
from pal.execution.runtime import ExecutionRuntime
from pal.execution.session_state import FileDeliveryManifest, FileDeliverySpan
from pal.execution.tool_facade import CompleteResult, EffectOutcome, EmptyToolInput, EmptyToolOutput
from pal.execution.tool_semantics import DIRECT_NONE
from pal.shared.tool_protocol import new_tool_call
from tests.capability_fixture import mount_test_capability
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def rules(native_module):
    if not getattr(native_module, "EXECUTION_OUTPUT_ENABLED", False):
        pytest.skip("output-enabled native extension required")
    return native_output_rules(native_module)


def test_native_head_tail_exhaustive_codepoint_layout(rules):
    # UTF-8 byte lengths differ from code-point offsets. Include combining
    # marks, astral codepoints, BOM, CRLF and a lone surrogate in pure text.
    source = ("\ufeff你🙂e\u0301\r\n\ud800" * 12)
    count = 0
    for length, budget in itertools.product(range(81), range(81)):
        text = source[:length]
        expected = PYTHON_OUTPUT_RULES.head_tail(len(text), budget)
        actual = rules.head_tail(len(text), budget)
        assert actual == expected
        assert render_preview(text, actual) == render_preview(text, expected)
        assert len(render_preview(text, actual)) <= budget
        count += 1
    assert count == 6561


def test_native_spill_matches_legacy_projection_for_valid_spans(rules):
    text = "你🙂x\n" * 80
    spans = tuple(FileDeliverySpan(i * 4, i * 4 + 3, i + 1, i + 1, 0, 3, 3) for i in range(80))
    manifest = FileDeliveryManifest("file", "digest", 80, spans=spans, complete_file=True)
    for limit, cap, hint in itertools.product((1, 24, 80, 160, 319), (0, 24, 50, 300), (0, 10, 60, 400)):
        plan = rules.spill(len(text), limit, cap, hint, spans)
        assert plan == PYTHON_OUTPUT_RULES.spill(len(text), limit, cap, hint, spans)
        preview = render_preview(text, plan.preview)
        expected = []
        for segment in plan.preview.segments:
            part = manifest.slice(segment.begin, segment.end)
            if part:
                expected.extend(replace(span, start_offset=span.start_offset + segment.display_begin,
                    end_offset=span.end_offset + segment.display_begin) for span in part.spans)
        assert tuple(expected) == plan.spans
        for span in plan.spans:
            assert preview[span.start_offset:span.end_offset] == ("你🙂x")[span.visible_start_in_line:span.visible_end_in_line]


def test_native_metadata_all_valid_facts(rules):
    count = 0
    for kind, effect, values in itertools.product(PresentationKind, EffectOutcome, itertools.product((False, True), repeat=6)):
        facts = PresentationFacts(kind, effect, *values)
        try:
            expected = PYTHON_OUTPUT_RULES.metadata(facts)
        except OutputRuleError:
            with pytest.raises(OutputRuleError):
                rules.metadata(facts)
        else:
            assert rules.metadata(facts) == expected
            count += 1
    assert count > 100
    assert not rules.metadata(PresentationFacts(PresentationKind.COMPLETE, EffectOutcome.NONE))
    assert rules.metadata(PresentationFacts(PresentationKind.COMPLETE, EffectOutcome.APPLIED, recovery=True)) == (
        MetadataField.EFFECT | MetadataField.RECOVERY)


def test_native_projection_invalid_proof_has_no_partial_grant(rules, native_module):
    valid = FileDeliverySpan(0, 10, 1, 1, 0, 10, 10)
    for bad in (
        FileDeliverySpan(90, 101, 2, 2, 0, 11, 11),
        FileDeliverySpan(90, 100, 2, 2, 0, 9, 9),
        FileDeliverySpan(90, 100, 2, 2, 0, 10, 9),
        FileDeliverySpan(90, 100, 2, 2, 0, 10, 1 << 80),
    ):
        plan = rules.spill(100, 70, 60, 5, (valid, bad))
        assert plan.proof is OutputCode.INVALID_SPAN and plan.spans == ()
        assert plan.preview.kind is PreviewKind.EDGES
    raw = native_module.ExecutionOutputRules(1)
    for invalid in ((-1, 30, 24), (True, 30, 24), (1 << 64, 30, 24)):
        with pytest.raises((TypeError, ValueError, RuntimeError)):
            raw.head_tail(invalid)
    assert raw.spill((10, 10, 10, 0, 24, ()))[0] == OutputCode.INVALID_REQUEST
    maximum = (1 << 64) - 1
    receipt = raw.head_tail((maximum, maximum - 1, 24))
    assert receipt[0] == OutputCode.OK and receipt[2] == maximum - 1
    assert raw.project_metadata((2, 3, False, False, False, False, False, False))[0] == OutputCode.INVALID_REQUEST


@pytest.fixture
def runtime(native_module, tmp_path):
    if not getattr(native_module, "EXECUTION_OUTPUT_ENABLED", False):
        pytest.skip("output-enabled native extension required")
    instance = ExecutionRuntime(runtime_root=tmp_path, result_rules=native_result_rules(native_module, output=True))
    try:
        yield instance
    finally:
        instance.shutdown()


def mount_body(runtime, text, spans=()):
    manifest = FileDeliveryManifest("file", "digest", 100, spans=tuple(spans), complete_file=True,
                                    inherited_ranges=((1, 100),), parent_result_ids=("old",))
    raw = CompleteResult(output={}, effect=EffectOutcome.APPLIED, llm_text=text,
                         context_delivery=manifest.to_dict(), recovery_hint="owner recovery")
    mount_test_capability(runtime, alias="output_probe", canonical_path="op_output_probe",
                          InputModel=EmptyToolInput, OutputModel=EmptyToolOutput,
                          handler=lambda _: raw, execution=DIRECT_NONE(is_parallel_safe=False))


def invoke(runtime, limit, cap=200):
    return runtime.execute_tool(new_tool_call(name="output_probe", args={}, call_id="test"),
        budget=ToolCallBudget(max_output_chars=limit, preview_chars=cap), turn_id="t")


def test_native_runtime_uses_native_geometry_and_metadata(runtime, monkeypatch):
    body = "你🙂x\n" * 500
    spans = tuple(FileDeliverySpan(i * 4, i * 4 + 3, i + 1, i + 1, 0, 3, 3) for i in range(500))
    mount_body(runtime, body, spans)
    owner = runtime.registry_generation.result_rules.output_rules
    calls = []
    spill, metadata = owner.spill, owner.metadata
    def native_spill(*args):
        calls.append("spill")
        return spill(*args)
    def native_metadata(*args):
        calls.append("metadata")
        return metadata(*args)
    monkeypatch.setattr(owner, "spill", native_spill)
    monkeypatch.setattr(owner, "metadata", native_metadata)
    def no_fallback(*args):
        pytest.fail("selected native output consulted portable reducer")
    monkeypatch.setattr(PYTHON_OUTPUT_RULES, "spill", no_fallback)
    monkeypatch.setattr(PYTHON_OUTPUT_RULES, "metadata", no_fallback)
    result = invoke(runtime, 800, 300)
    assert result.ok and calls == ["spill", "metadata"]
    assert "Tool result metadata:" not in result.llm_text and "owner recovery" in result.llm_text
    assert isinstance(result.invocation_result, CompleteResult)
    assert result.invocation_result.effect is EffectOutcome.APPLIED
    assert Path(result.snapshot_refs[0].path).read_text() == body
    manifest = FileDeliveryManifest.from_dict(result.context_delivery)
    assert manifest and manifest.spans
    assert not manifest.complete_file and not manifest.inherited_ranges and not manifest.parent_result_ids
    for span in manifest.spans:
        assert result.invocation_result.llm_text[span.start_offset:span.end_offset] == (
            "你🙂x"[span.visible_start_in_line:span.visible_end_in_line])


def test_native_minimum_envelope_has_no_file_proof(runtime):
    fact = '{"status":"complete","count":2}'
    body = "\n" + fact + "\n" + ("x" * 2000)
    mount_body(runtime, body, (FileDeliverySpan(0, 10, 1, 1, 0, 10, 10),))
    result = invoke(runtime, 20)
    assert result.ok and result.llm_text.startswith(fact)
    assert Path(result.snapshot_refs[0].path).read_text() == body
    manifest = FileDeliveryManifest.from_dict(result.context_delivery)
    assert manifest and not manifest.spans and not manifest.complete_file


def test_native_invalid_proof_retains_output_and_refuses_authority(runtime):
    body = "x" * 2000
    spans = (FileDeliverySpan(0, 10, 1, 1, 0, 10, 10),
             FileDeliverySpan(1995, 2001, 2, 2, 0, 6, 6))
    mount_body(runtime, body, spans)
    result = invoke(runtime, 800)
    assert result.ok and "invalid_span" in result.llm_text
    assert result.invocation_result.effect is EffectOutcome.APPLIED
    assert Path(result.snapshot_refs[0].path).read_text() == body
    manifest = FileDeliveryManifest.from_dict(result.context_delivery)
    assert manifest and not manifest.spans and not manifest.complete_file and not manifest.inherited_ranges


def test_native_preview_failure_retains_full_output_and_receipt(runtime, monkeypatch):
    body = "x" * 2000
    mount_body(runtime, body, (FileDeliverySpan(0, 10, 1, 1, 0, 10, 10),))
    def refusal(*args):
        raise OutputRuleError(OutputCode.INVALID_REQUEST)
    monkeypatch.setattr(runtime.registry_generation.result_rules.output_rules, "spill", refusal)
    result = invoke(runtime, 800)
    assert result.ok and result.llm_text.startswith(body)
    assert "Output preview unavailable" in result.llm_text and "invalid_request" in result.llm_text
    assert result.invocation_result.effect is EffectOutcome.APPLIED
    assert Path(result.snapshot_refs[0].path).read_text() == body
    assert result.context_delivery is None


def test_native_output_capability_absence_is_explicit():
    with pytest.raises(RuntimeError, match="output-enabled"):
        native_result_rules(SimpleNamespace(EXECUTION_RESULT_ENABLED=1, ExecutionResultPolicy=lambda _: None), output=True)
