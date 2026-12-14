"""Pure output geometry and presentation contract; never owns text or file I/O."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum, IntFlag
from typing import Protocol

from pal.execution.session_state import FileDeliverySpan
from pal.shared.tool_protocol import EffectOutcome

OMISSION_MARKER = "\n... [output omitted] ...\n"


class OutputCode(IntEnum):
    OK = 0
    INVALID_REQUEST = 1
    INVALID_SPAN = 2


class OutputRuleError(RuntimeError):
    def __init__(self, code: OutputCode) -> None:
        super().__init__(f"output projection refused: {code.name.lower()}")
        self.code = code


class PreviewKind(IntEnum):
    FULL = 1
    EDGES = 2
    EMPTY = 3
    PREFIX_OR_FACT = 4


@dataclass(frozen=True, slots=True)
class PreviewSegment:
    begin: int
    end: int
    display_begin: int


@dataclass(frozen=True, slots=True)
class PreviewLayout:
    kind: PreviewKind
    characters: int
    segments: tuple[PreviewSegment, ...] = ()


@dataclass(frozen=True, slots=True)
class SpillPlan:
    preview: PreviewLayout
    proof: OutputCode = OutputCode.OK
    spans: tuple[FileDeliverySpan, ...] = ()


class PresentationKind(IntEnum):
    COMPLETE = 1
    REJECTED = 2
    FAILED = 3


class MetadataField(IntFlag):
    FAILURE_CORE = 1
    EFFECT = 2
    OPERATION_RESULT = 4
    EFFECT_RECEIPT = 8
    DELIVERY_ERROR = 16
    RECOVERY = 32
    AFFORDANCES = 64


@dataclass(frozen=True, slots=True)
class PresentationFacts:
    kind: PresentationKind
    effect: EffectOutcome
    report_effect: bool = False
    delivery_error: bool = False
    recovery: bool = False
    affordances: bool = False
    operation_result: bool = False
    effect_receipt: bool = False

    def __post_init__(self) -> None:
        if (type(self.kind) is not PresentationKind or type(self.effect) is not EffectOutcome
                or any(type(value) is not bool for value in (
                    self.report_effect, self.delivery_error, self.recovery,
                    self.affordances, self.operation_result, self.effect_receipt,
                ))):
            raise OutputRuleError(OutputCode.INVALID_REQUEST)


class OutputRulesPort(Protocol):
    def head_tail(self, text_chars: int, allowance: int) -> PreviewLayout: ...
    def spill(self, text_chars: int, limit: int, preview_cap: int, hint_chars: int,
              spans: tuple[FileDeliverySpan, ...]) -> SpillPlan: ...
    def metadata(self, facts: PresentationFacts) -> MetadataField: ...


def render_preview(text: str, layout: PreviewLayout, *, fact_block: str | None = None) -> str:
    """Apply native code-point intervals with CPython's own Unicode slicing.

    The full text is never encoded or copied to obtain a geometry receipt.
    Prefix/fact envelopes deliberately carry no delivery proof.
    """
    if layout.kind is PreviewKind.PREFIX_OR_FACT:
        if layout.segments or not 0 <= layout.characters <= len(text):
            raise OutputRuleError(OutputCode.INVALID_REQUEST)
        return fact_block if fact_block is not None else text[:layout.characters]
    if layout.kind is PreviewKind.EMPTY:
        if layout.characters or layout.segments:
            raise OutputRuleError(OutputCode.INVALID_REQUEST)
        return ""
    segments = layout.segments
    if not segments or any(not 0 <= segment.begin <= segment.end <= len(text) for segment in segments):
        raise OutputRuleError(OutputCode.INVALID_REQUEST)
    if layout.kind is PreviewKind.FULL:
        if segments != (PreviewSegment(0, len(text), 0),) or layout.characters != len(text):
            raise OutputRuleError(OutputCode.INVALID_REQUEST)
        return text
    if layout.kind is not PreviewKind.EDGES or len(segments) != 2:
        raise OutputRuleError(OutputCode.INVALID_REQUEST)
    head, tail = segments
    if (head.begin != 0 or head.display_begin != 0 or tail.end != len(text) or head.end > tail.begin
            or tail.display_begin != head.end + len(OMISSION_MARKER)):
        raise OutputRuleError(OutputCode.INVALID_REQUEST)
    rendered = text[head.begin:head.end] + OMISSION_MARKER + text[tail.begin:tail.end]
    if len(rendered) != layout.characters:
        raise OutputRuleError(OutputCode.INVALID_REQUEST)
    return rendered


def valid_span(span: FileDeliverySpan, text_chars: int) -> bool:
    return (0 <= span.start_offset <= span.end_offset <= text_chars
            and 0 < span.start_line <= span.end_line
            and 0 <= span.visible_start_in_line <= span.visible_end_in_line <= span.line_length
            and span.end_offset - span.start_offset == span.visible_end_in_line - span.visible_start_in_line)


class PythonOutputRules:
    """Explicit portable rollback, with the same conservative proof invariant."""

    def head_tail(self, text_chars: int, allowance: int) -> PreviewLayout:
        if text_chars < 0 or allowance < 0:
            raise OutputRuleError(OutputCode.INVALID_REQUEST)
        if text_chars <= allowance:
            return PreviewLayout(PreviewKind.FULL, text_chars, (PreviewSegment(0, text_chars, 0),))
        if allowance < len(OMISSION_MARKER):
            return PreviewLayout(PreviewKind.EMPTY, 0)
        usable = allowance - len(OMISSION_MARKER)
        head, tail = (usable + 1) // 2, usable // 2
        return PreviewLayout(PreviewKind.EDGES, allowance, (
            PreviewSegment(0, head, 0),
            PreviewSegment(text_chars - tail, text_chars, head + len(OMISSION_MARKER)),
        ))

    def spill(self, text_chars: int, limit: int, preview_cap: int, hint_chars: int,
              spans: tuple[FileDeliverySpan, ...]) -> SpillPlan:
        if not 0 < limit < text_chars or preview_cap < 0 or hint_chars < 0:
            raise OutputRuleError(OutputCode.INVALID_REQUEST)
        allowance = max(0, min(preview_cap, limit - hint_chars - 4))
        if allowance < len(OMISSION_MARKER):
            return SpillPlan(PreviewLayout(PreviewKind.PREFIX_OR_FACT, allowance))
        preview = self.head_tail(text_chars, allowance)
        if any(not valid_span(span, text_chars) for span in spans):
            return SpillPlan(preview, OutputCode.INVALID_SPAN)
        projected = []
        for segment in preview.segments:
            for span in spans:
                begin, end = max(span.start_offset, segment.begin), min(span.end_offset, segment.end)
                if end <= begin:
                    continue
                projected.append(FileDeliverySpan(
                    segment.display_begin + begin - segment.begin,
                    segment.display_begin + end - segment.begin,
                    span.start_line, span.end_line,
                    span.visible_start_in_line + begin - span.start_offset,
                    span.visible_start_in_line + end - span.start_offset,
                    span.line_length,
                ))
        return SpillPlan(preview, spans=tuple(projected))

    def metadata(self, facts: PresentationFacts) -> MetadataField:
        if (not isinstance(facts.kind, PresentationKind) or not isinstance(facts.effect, EffectOutcome)
                or (facts.kind is not PresentationKind.COMPLETE and (facts.report_effect or facts.delivery_error))
                or (facts.kind is not PresentationKind.FAILED and (facts.operation_result or facts.effect_receipt))
                or (facts.kind is PresentationKind.REJECTED and facts.effect is not EffectOutcome.NOT_STARTED)):
            raise OutputRuleError(OutputCode.INVALID_REQUEST)
        fields = MetadataField(0)
        if facts.kind is not PresentationKind.COMPLETE:
            fields |= MetadataField.FAILURE_CORE
            if facts.operation_result:
                fields |= MetadataField.OPERATION_RESULT
            if facts.effect_receipt:
                fields |= MetadataField.EFFECT_RECEIPT
        else:
            if (facts.report_effect or facts.delivery_error or facts.effect not in {EffectOutcome.NONE, EffectOutcome.APPLIED}
                    or (facts.recovery and facts.effect is EffectOutcome.APPLIED)):
                fields |= MetadataField.EFFECT
            if facts.delivery_error:
                fields |= MetadataField.DELIVERY_ERROR
        if facts.recovery:
            fields |= MetadataField.RECOVERY
        if facts.affordances:
            fields |= MetadataField.AFFORDANCES
        return fields


PYTHON_OUTPUT_RULES = PythonOutputRules()
