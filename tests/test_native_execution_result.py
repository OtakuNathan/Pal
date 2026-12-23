"""Native result decision parity and real Execution effect/validation boundaries."""
from __future__ import annotations

import itertools
from dataclasses import replace
from types import SimpleNamespace
from typing import ClassVar

import pytest
from pydantic import field_validator

from pal.execution.contracts import CapabilityResult
from pal.execution.native_result_rules import native_result_rules
from pal.execution.result_rules import (
    PYTHON_RESULT_RULES, ResultFacts, ResultRoute, ResultRuleCode, ResultRuleError, ResultSource,
)
from pal.execution.runtime import ExecutionRuntime
from pal.execution.tool_facade import (
    CompleteResult, EffectKind, EffectOutcome, EffectReceipt, EmptyToolInput, EmptyToolOutput,
    FailedResult, Idempotency, RejectedResult, RetryDirective, RetryPolicy, StrictToolModel,
    ToolExecutionError, ToolHandlerResult,
)
from pal.execution.tool_semantics import DIRECT_NONE, DIRECT_LOCAL_WRITE
from pal.shared import RuntimeStatus
from pal.shared.tool_protocol import new_tool_call
from tests.capability_fixture import build_test_capability_handle, mount_test_capability
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def rules(native_module):
    if not getattr(native_module, "EXECUTION_RESULT_ENABLED", False):
        pytest.skip("result-enabled native extension required")
    return native_result_rules(native_module)


def facts_cases():
    effects = (None, *EffectOutcome)
    retries = (None, *RetryDirective)
    for effect in effects:
        yield ResultFacts(ResultSource.RETURNED, effect)
        for rejected, retry in itertools.product((False, True), retries):
            yield ResultFacts(ResultSource.OWNER_FAILURE, effect, rejected, retry)
        for retry in retries:
            yield ResultFacts(ResultSource.HANDLER_ERROR, effect, explicit_retry=retry)
    yield ResultFacts(ResultSource.BUILTIN)
    for effect in EffectOutcome:
        yield ResultFacts(ResultSource.PREVALIDATED_COMPLETE, effect)


def test_exhaustive_native_result_policy_parity(rules):
    count = 0
    for kind, idem, retry, required in itertools.product(EffectKind, Idempotency, RetryPolicy, (False, True)):
        if kind is EffectKind.NONE and idem is not Idempotency.IDEMPOTENT:
            continue
        if idem is Idempotency.NON_IDEMPOTENT and retry is RetryPolicy.AUTOMATIC:
            continue
        semantics = DIRECT_NONE(is_parallel_safe=False).model_copy(update={"effect_kind": kind, "idempotency": idem, "retry_policy": retry})
        rules.prepare(semantics, required)
        for facts in facts_cases():
            assert rules.decide(semantics, required, facts) == PYTHON_RESULT_RULES.decide(semantics, required, facts)
            count += 1
    assert count == 8772


def test_native_raw_policy_and_facts_refuse_invalid_contract(native_module, rules):
    bad = native_module.ExecutionResultPolicy((2, 2, 0, True))  # non-idempotent + automatic
    status = bad.status()
    assert status == ResultRuleCode.INVALID_POLICY
    assert bad.decide((1, None, False, None))[0] == ResultRuleCode.INVALID_POLICY
    policy = native_module.ExecutionResultPolicy((0, 0, 0, False))
    for facts in ((1, None, True, None), (4, 0, False, None), (5, None, False, None),
                  (1, None, False, 1)):
        receipt = policy.decide(facts)
        assert receipt[0] == ResultRuleCode.INVALID_FACTS
    for invalid in ((True, None, False, None), (9, None, False, None), (1, -1, False, None),
                    (1, True, False, None), (1, None, 0, None), (1, None, False, 4)):
        with pytest.raises((ValueError, TypeError, RuntimeError)):
            policy.decide(invalid)
    for invalid in ((True, 0, 0, False), (0, 0, 0, 1), (6, 0, 0, False)):
        with pytest.raises((ValueError, TypeError, RuntimeError)):
            native_module.ExecutionResultPolicy(invalid)
    with pytest.raises(ResultRuleError) as error:
        rules.decide(DIRECT_NONE(is_parallel_safe=False), False, ResultFacts(ResultSource.BUILTIN, EffectOutcome.NONE))
    assert error.value.code is ResultRuleCode.INVALID_FACTS


def test_native_plan_cache_reuses_only_immutable_receipts(native_module):
    calls = []
    class Policy:
        def __init__(self, key):
            self.binding = native_module.ExecutionResultPolicy(key)
        def status(self):
            return self.binding.status()
        def decide(self, facts):
            calls.append(facts)
            return self.binding.decide(facts)
    rules = native_result_rules(SimpleNamespace(EXECUTION_RESULT_ENABLED=1, ExecutionResultPolicy=Policy))
    rules.prepare(DIRECT_NONE(is_parallel_safe=False), False)
    first = rules.decide(DIRECT_NONE(is_parallel_safe=False), False, ResultFacts(ResultSource.RETURNED))
    repeat = rules.decide(DIRECT_NONE(is_parallel_safe=False), False, ResultFacts(ResultSource.RETURNED))
    assert first is repeat and len(calls) == 1
    other = rules.decide(DIRECT_NONE(is_parallel_safe=False), False, ResultFacts(ResultSource.RETURNED, EffectOutcome.APPLIED))
    assert other.effect is EffectOutcome.APPLIED and len(calls) == 2

class CountedOutput(StrictToolModel):
    number: int
    validations: ClassVar[int] = 0

    @field_validator("number")
    @classmethod
    def count(cls, number):
        cls.validations += 1
        if number < 0:
            raise ValueError("negative output")
        return number


@pytest.fixture
def runtime(rules):
    instance = ExecutionRuntime(result_rules=rules)
    yield instance
    instance.shutdown()


def mount(runtime, handler, *, semantics=DIRECT_NONE(is_parallel_safe=False), output=CountedOutput):
    return mount_test_capability(runtime, alias="result_probe", canonical_path="op_result_probe",
        InputModel=EmptyToolInput, OutputModel=output, handler=handler, execution=semantics)


def call(runtime):
    return runtime.invoke_direct_tool(new_tool_call(name="result_probe", args={}))


@pytest.mark.parametrize("failure", [False, True])
def test_native_one_plan_per_validation_and_no_python_fallback(runtime, rules, monkeypatch, failure):
    decisions = []
    decide = rules.decide
    def record(*args):
        decisions.append(args[-1])
        return decide(*args)
    monkeypatch.setattr(rules, "decide", record)
    def no_fallback(*args):
        pytest.fail("selected native policy called portable reducer")
    monkeypatch.setattr(PYTHON_RESULT_RULES, "decide", no_fallback)
    CountedOutput.validations = 0
    receipt = EffectReceipt(outcome=EffectOutcome.APPLIED, receipt={"changed": True})
    mount(runtime, lambda _: ToolHandlerResult(output={"number": -1 if failure else 3},
          llm_text=" original text ", effect_receipt=receipt), semantics=DIRECT_LOCAL_WRITE(is_parallel_safe=False))
    result = call(runtime)
    assert CountedOutput.validations == 1 and len(decisions) == 1
    assert decisions[0].source is ResultSource.RETURNED
    if failure:
        assert isinstance(result, FailedResult)
        assert result.error_code == "output_validation_failed"
        assert result.effect is EffectOutcome.APPLIED
        assert result.effect_receipt == {"changed": True}
        assert result.operation_result == " original text "
    else:
        assert isinstance(result, CompleteResult)
        assert result.output == {"number": 3}
        assert result.llm_text == " original text "


def test_native_missing_receipt_never_runs_authored_output_validator(runtime):
    CountedOutput.validations = 0
    mount(runtime, lambda _: {"number": 3}, semantics=DIRECT_LOCAL_WRITE(is_parallel_safe=False))
    result = call(runtime)
    assert isinstance(result, FailedResult) and result.error_code == "missing_effect_receipt"
    assert result.effect is EffectOutcome.UNKNOWN
    assert CountedOutput.validations == 0


@pytest.mark.parametrize("effect,expected", [(EffectOutcome.NOT_STARTED, RejectedResult),
                                              (EffectOutcome.APPLIED, FailedResult)])
def test_native_owner_failure_rejection_and_authored_retry(runtime, effect, expected):
    mount(runtime, lambda _: CapabilityResult(status=RuntimeStatus.ERROR, llm_text="owner reason",
          structured={"kind": "rejected", "retry": "do_not_retry", "error_code": "owner_refusal"},
          effect_receipt=EffectReceipt(outcome=effect)), semantics=DIRECT_LOCAL_WRITE(is_parallel_safe=False))
    result = call(runtime)
    assert isinstance(result, expected)
    assert result.effect is effect and result.retry is RetryDirective.DO_NOT_RETRY
    assert result.llm_text == "owner reason"


def test_native_handler_failure_preserves_explicit_receipt_and_retry(runtime):
    def fail(_):
        raise ToolExecutionError("owner failure", effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_APPLIED),
                                 retry=RetryDirective.RECONCILE_FIRST)
    mount(runtime, fail, semantics=DIRECT_LOCAL_WRITE(is_parallel_safe=False))
    result = call(runtime)
    assert isinstance(result, FailedResult)
    assert result.effect is EffectOutcome.NOT_APPLIED
    assert result.retry is RetryDirective.RECONCILE_FIRST


def test_native_prevalidated_complete_retains_payload_and_reports_actual_effect(runtime):
    payload = {"number": "authored result"}
    raw = CompleteResult(output=payload, effect=EffectOutcome.APPLIED, llm_text="raw")
    CountedOutput.validations = 0
    mount(runtime, lambda _: raw)
    result = call(runtime)
    assert isinstance(result, CompleteResult) and result.output == payload
    assert result.report_effect
    assert CountedOutput.validations == 0


def test_native_result_rules_follow_registry_and_reject_candidate_before_publish(runtime, rules, monkeypatch):
    old = mount(runtime, lambda _: {"number": 2})
    before = runtime.registry_generation
    assert before.result_rules is rules and before.record_for_alias("result_probe").result_rules is rules
    original_prepare = rules.prepare
    def refuse(*args):
        raise ResultRuleError(ResultRuleCode.INVALID_POLICY)
    monkeypatch.setattr(rules, "prepare", refuse)
    candidate = build_test_capability_handle(alias="result_replacement", canonical_path="op_result_replacement",
        InputModel=EmptyToolInput, OutputModel=EmptyToolOutput, handler=lambda _: {}, execution=DIRECT_NONE(is_parallel_safe=False))
    with pytest.raises(ResultRuleError):
        runtime.mount_subtree(candidate)
    assert runtime.registry_generation is before
    assert old.mounted_subtree.admission.live
    assert isinstance(call(runtime), CompleteResult)
    monkeypatch.setattr(rules, "prepare", original_prepare)
    runtime.mount_subtree(candidate)
    assert runtime.registry_generation.result_rules is rules
    runtime.unmount_subtree(candidate)
    assert runtime.registry_generation.result_rules is rules


def test_native_invalid_policy_rejects_candidate_without_retiring_old(runtime):
    old = mount(runtime, lambda _: {"number": 2})
    before = runtime.registry_generation
    invalid = DIRECT_LOCAL_WRITE(is_parallel_safe=False).model_copy(update={
        "idempotency": Idempotency.NON_IDEMPOTENT, "retry_policy": RetryPolicy.AUTOMATIC,
    })
    candidate = build_test_capability_handle(alias="result_probe", canonical_path="op_result_probe",
        InputModel=EmptyToolInput, OutputModel=CountedOutput, handler=lambda _: {"number": 3}, execution=invalid)
    with pytest.raises(ResultRuleError) as refused:
        runtime.mount_subtree(candidate)
    assert refused.value.code is ResultRuleCode.INVALID_POLICY
    assert runtime.registry_generation is before and old.mounted_subtree.admission.live
    assert call(runtime).output == {"number": 2}


def test_native_builtin_validation_branch_retains_known_effect(runtime):
    mount(runtime, lambda _: {}, semantics=DIRECT_LOCAL_WRITE(is_parallel_safe=False))
    record = runtime.registry_generation.record_for_alias("result_probe")
    result = ExecutionRuntime._complete_builtin(record, {"number": -1})
    assert isinstance(result, FailedResult)
    assert result.effect is EffectOutcome.NOT_APPLIED
    good = ExecutionRuntime._complete_builtin(record, {"number": 2})
    assert isinstance(good, CompleteResult) and good.effect is EffectOutcome.APPLIED


def test_native_result_capability_absence_is_explicit():
    with pytest.raises(RuntimeError, match="result-enabled"):
        native_result_rules(SimpleNamespace())
