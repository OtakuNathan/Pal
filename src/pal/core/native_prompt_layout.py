"""Typed fragment placement receipt; authored plugin text stays at the facade."""
from __future__ import annotations

from enum import IntEnum
from typing import Callable, Protocol, cast

from pal.shared.prompting import PromptFragment, PromptIRBlock

FragmentRow = tuple[str, str, str, str, int, int, bool, bool, bool]
BlockReceipt = tuple[int, int, str, str]
Groups = tuple[tuple[PromptIRBlock, ...], tuple[PromptIRBlock, ...],
               tuple[PromptIRBlock, ...], tuple[PromptIRBlock, ...]]


class LayoutCode(IntEnum):
    OK = 0
    UNKNOWN_SECTION = 1
    INVALID_TARGET = 2
    INVALID_MANIFEST = 3


class LayoutError(ValueError):
    def __init__(self, code: LayoutCode, ordinal: int) -> None:
        super().__init__(f"native prompt layout refused: {code.name.lower()} at fragment {ordinal}")
        self.code, self.ordinal = code, ordinal


class PromptLayoutPort(Protocol):
    def compile(self, fragments: list[PromptFragment], overlays: list[PromptIRBlock]) -> Groups: ...
    def render_system(self, blocks: tuple[PromptIRBlock, ...], project: Callable[[str], str]) -> str: ...
    def render_sections(self, sections: tuple[tuple[str, str], ...]) -> str: ...


class NativeLayoutBinding(Protocol):
    def compile(self, rows: tuple[FragmentRow, ...]) -> tuple[int, int, tuple[BlockReceipt, ...]]: ...
    def group(self, rows: tuple[tuple[str, str, str], ...]) -> tuple[tuple[str, str], ...]: ...
    def render(self, groups: tuple[tuple[str, str], ...]) -> tuple[int, int, str]: ...


class NativeLayoutModule(Protocol):
    PROMPT_LAYOUT_ENABLED: int
    PromptLayout: Callable[[int], NativeLayoutBinding]


class NativePromptLayout:
    def __init__(self, module: object) -> None:
        binding = cast(NativeLayoutModule, module)
        if binding.PROMPT_LAYOUT_ENABLED != 1:
            raise RuntimeError("native prompt layout capability unavailable")
        self._native = binding.PromptLayout(1)

    def compile(self, fragments: list[PromptFragment], overlays: list[PromptIRBlock]) -> Groups:
        rows: list[FragmentRow] = []
        bodies = []
        for fragment in fragments:
            metadata = fragment.metadata or {}
            section = str(fragment.section or "").strip().lower()
            target = str(metadata.get("prompt_target") or "").strip().lower()
            body = str(fragment.content).strip()
            bodies.append(body)
            role = str(metadata.get("role") or "").strip()
            keep_protocol = ((role == "assistant" and bool(metadata.get("tool_calls"))) or
                             (role == "tool" and bool(str(metadata.get("tool_call_id") or "").strip())))
            reminder_priority = int(metadata.get("source_priority", 1000) or 1000) if target == "runtime_reminder" and (body or keep_protocol) else 1000
            rows.append((section, target, str(fragment.title or ""), str(metadata.get("block_id") or ""),
                         fragment.priority, reminder_priority, bool(body), keep_protocol, False))
        rows.extend(("", "", block.title, block.block_id, 0, int(block.metadata.get("source_priority", 1000) or 1000),
                     True, False, True) for block in overlays)
        raw_code, ordinal, placements = self._native.compile(tuple(rows))
        code = LayoutCode(raw_code)
        if code is not LayoutCode.OK:
            raise LayoutError(code, ordinal)
        groups: list[list[PromptIRBlock]] = [[], [], [], []]
        seen = set()
        for ordinal, region, block_id, title in placements:
            if ordinal in seen or not 0 <= ordinal < len(rows) or not 1 <= region <= 4:
                raise RuntimeError("native prompt layout receipt has invalid identities")
            seen.add(ordinal)
            if ordinal >= len(fragments):
                if region != 4:
                    raise RuntimeError("native prompt overlay changed target")
                block = overlays[ordinal - len(fragments)]
            else:
                fragment = fragments[ordinal]
                metadata = {**fragment.metadata, "source_section": fragment.section, "source_title": fragment.title}
                if region in (1, 2):
                    metadata["source_priority"] = fragment.priority
                block = PromptIRBlock(block_id=block_id, title=title, content=bodies[ordinal], metadata=metadata)
            groups[region - 1].append(block)
        if any(len(fragments) + i not in seen for i in range(len(overlays))):
            raise RuntimeError("native prompt layout omitted an overlay")
        return tuple(groups[0]), tuple(groups[1]), tuple(groups[2]), tuple(groups[3])

    def render_sections(self, sections: tuple[tuple[str, str], ...]) -> str:
        normalized = tuple((str(tag or "").strip(), str(body or "").strip()) for tag, body in sections)
        code, ordinal, text = self._native.render(normalized)
        if code != 0:
            if code == 1 and 0 <= ordinal < len(normalized):
                raise ValueError(f"invalid XML prompt tag: {normalized[ordinal][0]!r}")
            raise RuntimeError("invalid native prompt render receipt")
        return text

    def render_system(self, blocks: tuple[PromptIRBlock, ...], project: Callable[[str], str]) -> str:
        groups = self._native.group(tuple((block.block_id, str(block.block_id or "").strip() or "system_context", block.content.strip())
                                          for block in blocks))
        return self.render_sections(tuple((tag, project(body)) for tag, body in groups))
