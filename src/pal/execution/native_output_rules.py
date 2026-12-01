"""Portal numeric geometry adapter. No text, snapshot path or payload crosses it."""
from __future__ import annotations

from functools import lru_cache
from typing import Callable, Protocol, TypeAlias, cast

from pal.execution.output_rules import (
    MetadataField, OMISSION_MARKER, OutputCode, OutputRuleError, PresentationFacts,
    PresentationKind, PreviewKind, PreviewLayout, PreviewSegment, SpillPlan, valid_span,
)
from pal.execution.session_state import FileDeliverySpan
from pal.shared.tool_protocol import EffectOutcome

SpanTuple: TypeAlias = tuple[int, int, int, int, int, int, int]
Segments: TypeAlias = tuple[tuple[int, int, int], ...]
PreviewReceipt: TypeAlias = tuple[int, int, int, Segments]
SpillRequest: TypeAlias = tuple[int, int, int, int, int, tuple[SpanTuple, ...]]
SpillReceipt: TypeAlias = tuple[int, int, int, Segments, int, tuple[SpanTuple, ...]]
MetadataRequest: TypeAlias = tuple[int, int, bool, bool, bool, bool, bool, bool]

_EFFECTS = (EffectOutcome.NONE, EffectOutcome.NOT_STARTED, EffectOutcome.NOT_APPLIED,
            EffectOutcome.APPLIED, EffectOutcome.UNKNOWN)
_U64_MAX = (1 << 64) - 1


class NativeOutputBinding(Protocol):
    def status(self) -> int: ...
    def head_tail(self, facts: tuple[int, int, int]) -> PreviewReceipt: ...
    def spill(self, facts: SpillRequest) -> SpillReceipt: ...
    def project_metadata(self, facts: MetadataRequest) -> tuple[int, int]: ...


class NativeOutputModule(Protocol):
    EXECUTION_OUTPUT_ENABLED: int
    ExecutionOutputRules: Callable[[int], NativeOutputBinding]


def _status(value: int) -> OutputCode:
    try:
        return OutputCode(value)
    except ValueError as error:
        raise RuntimeError("unknown native output status") from error


def _check(value: int) -> None:
    code = _status(value)
    if code is not OutputCode.OK:
        raise OutputRuleError(code)


def _layout(receipt: PreviewReceipt) -> PreviewLayout:
    code, kind, characters, segments = receipt
    _check(code)
    return PreviewLayout(PreviewKind(kind), characters, tuple(PreviewSegment(*segment) for segment in segments))


def _span_values(span: FileDeliverySpan) -> SpanTuple:
    return (span.start_offset, span.end_offset, span.start_line, span.end_line,
            span.visible_start_in_line, span.visible_end_in_line, span.line_length)


class NativeOutputRules:
    def __init__(self, constructor: Callable[[int], NativeOutputBinding]) -> None:
        self._native = constructor(1)
        _check(self._native.status())

        @lru_cache(maxsize=128)
        def presentation(request: MetadataRequest) -> MetadataField:
            code, fields = self._native.project_metadata(request)
            _check(code)
            if not 0 <= fields < 128:
                raise RuntimeError("native output metadata receipt has unknown flags")
            return MetadataField(fields)

        self._presentation = presentation

    def head_tail(self, text_chars: int, allowance: int) -> PreviewLayout:
        return _layout(self._native.head_tail((text_chars, allowance, len(OMISSION_MARKER))))

    def spill(self, text_chars: int, limit: int, preview_cap: int, hint_chars: int,
              spans: tuple[FileDeliverySpan, ...]) -> SpillPlan:
        values = tuple(_span_values(span) for span in spans)
        # Legacy Python parsing accepts arbitrary-sized integers. An invalid
        # proof outside the native counter domain is refused, never truncated.
        invalid_counter = any(type(n) is not int or not 0 <= n <= _U64_MAX for item in values for n in item)
        code, kind, chars, segments, raw_proof, projected = self._native.spill((
            text_chars, limit, preview_cap, hint_chars, len(OMISSION_MARKER),
            () if invalid_counter else values,
        ))
        layout = _layout((code, kind, chars, segments))
        proof = OutputCode.INVALID_SPAN if invalid_counter and layout.segments else _status(raw_proof)
        if proof not in {OutputCode.OK, OutputCode.INVALID_SPAN} or (proof is not OutputCode.OK and projected):
            raise RuntimeError("native output proof receipt is inconsistent")
        spans_out = tuple(FileDeliverySpan(*item) for item in projected)
        if any(not valid_span(span, layout.characters) for span in spans_out):
            raise RuntimeError("native output receipt carries an invalid projected span")
        return SpillPlan(layout, proof, spans_out)

    def metadata(self, facts: PresentationFacts) -> MetadataField:
        if type(facts.kind) is not PresentationKind or type(facts.effect) is not EffectOutcome:
            raise OutputRuleError(OutputCode.INVALID_REQUEST)
        return self._presentation((
            int(facts.kind), _EFFECTS.index(facts.effect), facts.report_effect, facts.delivery_error,
            facts.recovery, facts.affordances, facts.operation_result, facts.effect_receipt,
        ))


def native_output_rules(module: object) -> NativeOutputRules:
    binding = cast(NativeOutputModule, module)
    try:
        enabled, constructor = binding.EXECUTION_OUTPUT_ENABLED, binding.ExecutionOutputRules
    except AttributeError as error:
        raise RuntimeError("native output pilot requires an output-enabled native extension") from error
    if enabled != 1 or not callable(constructor):
        raise RuntimeError("native output pilot requires an output-enabled native extension")
    return NativeOutputRules(constructor)
