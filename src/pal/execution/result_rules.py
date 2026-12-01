"""Typed result reduction contract, independent of callback payload and validation."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
from typing import Protocol

from pal.execution.output_rules import OutputRulesPort, PYTHON_OUTPUT_RULES
from pal.execution.tool_facade import EffectKind, ToolExecutionSemantics, derive_retry_directive
from pal.shared.tool_protocol import EffectOutcome, RetryDirective


class ResultSource(IntEnum):
    RETURNED = 1
    OWNER_FAILURE = 2
    HANDLER_ERROR = 3
    BUILTIN = 4
    PREVALIDATED_COMPLETE = 5


class ResultRoute(IntEnum):
    VALIDATE = 1
    MISSING_RECEIPT = 2
    FAILED = 3
    REJECTED = 4
    PREVALIDATED = 5


class ResultRuleCode(IntEnum):
    OK = 0
    INVALID_POLICY = 1
    INVALID_FACTS = 2


class ResultRuleError(RuntimeError):
    def __init__(self, code: ResultRuleCode) -> None:
        super().__init__(f"tool result reduction refused: {code.name.lower()}")
        self.code = code


@dataclass(frozen=True, slots=True)
class ResultFacts:
    source: ResultSource
    receipt: EffectOutcome | None = None
    requested_rejection: bool = False
    explicit_retry: RetryDirective | None = None

    def __post_init__(self) -> None:
        if (type(self.source) is not ResultSource or type(self.requested_rejection) is not bool
                or (self.receipt is not None and type(self.receipt) is not EffectOutcome)
                or (self.explicit_retry is not None and type(self.explicit_retry) is not RetryDirective)):
            raise ResultRuleError(ResultRuleCode.INVALID_FACTS)


@dataclass(frozen=True, slots=True)
class ResultPlan:
    route: ResultRoute
    effect: EffectOutcome
    validation_failure_effect: EffectOutcome
    failure_retry: RetryDirective
    report_effect: bool


class ResultRulesPort(Protocol):
    @property
    def output_rules(self) -> OutputRulesPort: ...
    def prepare(self, semantics: ToolExecutionSemantics, requires_receipt: bool) -> None: ...
    def decide(self, semantics: ToolExecutionSemantics, requires_receipt: bool, facts: ResultFacts) -> ResultPlan: ...


class PythonResultRules:
    """Portable rollback relation, never consulted by the selected native path."""

    output_rules: OutputRulesPort = PYTHON_OUTPUT_RULES

    def prepare(self, semantics: ToolExecutionSemantics, requires_receipt: bool) -> None:
        # The portable semantics class already validates its contract.
        pass

    def decide(self, semantics: ToolExecutionSemantics, requires_receipt: bool, facts: ResultFacts) -> ResultPlan:
        source = facts.source
        if (not isinstance(source, ResultSource)
                or (facts.requested_rejection and source is not ResultSource.OWNER_FAILURE)
                or (facts.explicit_retry is not None and source not in {ResultSource.OWNER_FAILURE, ResultSource.HANDLER_ERROR})
                or (source is ResultSource.BUILTIN and facts.receipt is not None)
                or (source is ResultSource.PREVALIDATED_COMPLETE and facts.receipt is None)):
            raise ResultRuleError(ResultRuleCode.INVALID_FACTS)

        no_effect = semantics.effect_kind is EffectKind.NONE
        route = ResultRoute.VALIDATE
        if source is ResultSource.RETURNED:
            if facts.receipt is not None:
                effect = facts.receipt
            elif no_effect:
                effect = EffectOutcome.NONE
            elif requires_receipt:
                route, effect = ResultRoute.MISSING_RECEIPT, EffectOutcome.UNKNOWN
            else:
                effect = EffectOutcome.APPLIED
            failure = effect
        elif source in {ResultSource.OWNER_FAILURE, ResultSource.HANDLER_ERROR}:
            effect = facts.receipt if facts.receipt is not None else (EffectOutcome.NONE if no_effect else EffectOutcome.UNKNOWN)
            route = (ResultRoute.REJECTED if facts.requested_rejection and effect is EffectOutcome.NOT_STARTED
                     else ResultRoute.FAILED)
            failure = effect
        elif source is ResultSource.BUILTIN:
            effect = EffectOutcome.NONE if no_effect else EffectOutcome.APPLIED
            failure = EffectOutcome.NONE if no_effect else EffectOutcome.NOT_APPLIED
        else:
            assert facts.receipt is not None
            route, effect = ResultRoute.PREVALIDATED, facts.receipt
            failure = effect
        retry = facts.explicit_retry if facts.explicit_retry is not None else derive_retry_directive(semantics, failure)
        report = route in {ResultRoute.VALIDATE, ResultRoute.PREVALIDATED} and no_effect and effect is EffectOutcome.APPLIED
        return ResultPlan(route, effect, failure, retry, report)


PYTHON_RESULT_RULES = PythonResultRules()
