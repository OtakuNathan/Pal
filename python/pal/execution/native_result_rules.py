"""Portal adapter for immutable native result policies and typed branch receipts."""
from __future__ import annotations

from functools import lru_cache
from typing import Callable, Protocol, TypeAlias, cast

from pal.execution.native_output_rules import native_output_rules
from pal.execution.output_rules import OutputRulesPort, PYTHON_OUTPUT_RULES
from pal.execution.result_rules import ResultFacts, ResultPlan, ResultRoute, ResultRuleCode, ResultRuleError
from pal.execution.tool_facade import EffectKind, Idempotency, RetryPolicy, ToolExecutionSemantics
from pal.shared.tool_protocol import EffectOutcome, RetryDirective

PolicyTuple: TypeAlias = tuple[int, int, int, bool]
FactsTuple: TypeAlias = tuple[int, int | None, bool, int | None]
ReceiptTuple: TypeAlias = tuple[int, int, int, int, int, bool]

# Explicit wire enum order, shared Effect ordinals with native Prompt IR.
_KINDS = (EffectKind.NONE, EffectKind.LOCAL_READ, EffectKind.LOCAL_WRITE,
          EffectKind.EXTERNAL_READ, EffectKind.EXTERNAL_WRITE, EffectKind.CONTROL)
_IDEMPOTENCIES = (Idempotency.IDEMPOTENT, Idempotency.KEYED_IDEMPOTENT, Idempotency.NON_IDEMPOTENT)
_POLICIES = (RetryPolicy.AUTOMATIC, RetryPolicy.RECONCILE_FIRST, RetryPolicy.NEVER_AUTOMATIC)
_EFFECTS = (EffectOutcome.NONE, EffectOutcome.NOT_STARTED, EffectOutcome.NOT_APPLIED,
            EffectOutcome.APPLIED, EffectOutcome.UNKNOWN)
_RETRIES = (RetryDirective.CORRECT_INPUT, RetryDirective.SAFE, RetryDirective.RECONCILE_FIRST, RetryDirective.DO_NOT_RETRY)


class NativeResultPolicyBinding(Protocol):
    def status(self) -> int: ...
    def decide(self, facts: FactsTuple) -> ReceiptTuple: ...


class NativeResultModule(Protocol):
    EXECUTION_RESULT_ENABLED: int
    ExecutionResultPolicy: Callable[[PolicyTuple], NativeResultPolicyBinding]


def _check(code: int) -> None:
    try:
        status = ResultRuleCode(code)
    except ValueError as error:
        raise RuntimeError("unknown native tool result status") from error
    if status is not ResultRuleCode.OK:
        raise ResultRuleError(status)


class NativeResultRules:
    """The cache contains only immutable semantic combinations, not per-call data."""

    def __init__(self, constructor: Callable[[PolicyTuple], NativeResultPolicyBinding],
                 output_rules: OutputRulesPort = PYTHON_OUTPUT_RULES) -> None:
        self.output_rules = output_rules
        @lru_cache(maxsize=128)
        def compile_policy(key: PolicyTuple) -> NativeResultPolicyBinding:
            policy = constructor(key)
            _check(policy.status())
            return policy
        self._compile = compile_policy

        @lru_cache(maxsize=256)
        def reduce(key: PolicyTuple, facts: FactsTuple) -> ResultPlan:
            # Only discrete, immutable policy facts enter this cache. It
            # contains native receipts, never handler payloads or effects.
            policy = compile_policy(key)
            code, route, effect, validation_effect, retry, report = policy.decide(facts)
            _check(code)
            if not (0 <= effect < len(_EFFECTS) and 0 <= validation_effect < len(_EFFECTS)
                    and 0 <= retry < len(_RETRIES) and type(report) is bool):
                raise RuntimeError("native tool result receipt has invalid fields")
            return ResultPlan(ResultRoute(route), _EFFECTS[effect], _EFFECTS[validation_effect], _RETRIES[retry], report)

        self._reduce = reduce

    @staticmethod
    def _key(semantics: ToolExecutionSemantics, requires_receipt: bool) -> PolicyTuple:
        if (type(semantics.effect_kind) is not EffectKind or type(semantics.idempotency) is not Idempotency
                or type(semantics.retry_policy) is not RetryPolicy or type(requires_receipt) is not bool):
            raise ResultRuleError(ResultRuleCode.INVALID_POLICY)
        return (_KINDS.index(semantics.effect_kind), _IDEMPOTENCIES.index(semantics.idempotency),
                _POLICIES.index(semantics.retry_policy), requires_receipt)

    def prepare(self, semantics: ToolExecutionSemantics, requires_receipt: bool) -> None:
        self._compile(self._key(semantics, requires_receipt))

    def decide(self, semantics: ToolExecutionSemantics, requires_receipt: bool, facts: ResultFacts) -> ResultPlan:
        return self._reduce(self._key(semantics, requires_receipt), (
            int(facts.source),
            _EFFECTS.index(facts.receipt) if facts.receipt is not None else None,
            facts.requested_rejection,
            _RETRIES.index(facts.explicit_retry) if facts.explicit_retry is not None else None,
        ))

def native_result_rules(module: object, *, output: bool = False) -> NativeResultRules:
    binding = cast(NativeResultModule, module)
    try:
        enabled = binding.EXECUTION_RESULT_ENABLED
        constructor = binding.ExecutionResultPolicy
    except AttributeError as error:
        raise RuntimeError("native result pilot requires a result-enabled native extension") from error
    if enabled != 1 or not callable(constructor):
        raise RuntimeError("native result pilot requires a result-enabled native extension")
    return NativeResultRules(constructor, native_output_rules(module) if output else PYTHON_OUTPUT_RULES)
