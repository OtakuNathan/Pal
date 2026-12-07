"""Typed fragment placement receipt; authored plugin text stays at the facade."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
from typing import Any, Callable, Protocol, cast

from pal.shared.prompting import PromptFragment, PromptIR, PromptIRBlock

FragmentRow = tuple[str, str, str, str, int, int, bool, bool, bool]
BlockReceipt = tuple[int, int, str, str]
Groups = tuple[tuple[PromptIRBlock, ...], tuple[PromptIRBlock, ...],
               tuple[PromptIRBlock, ...], tuple[PromptIRBlock, ...]]
UserContent = str | tuple[int | str, ...]
UserTextRows = tuple[tuple[bool, UserContent], ...]
UserTextReceipt = tuple[tuple[int, UserContent | None], ...]


SurfaceRow = tuple[int, str, str, str, str, bool]
SurfaceReceipt = tuple[int, int, str, str]
LayoutReceipt = tuple[int, int, tuple[BlockReceipt, ...]]
SurfaceReply = tuple[int, int, tuple[SurfaceReceipt, ...]]
SurfaceFacts = tuple[str, str, bool, bool]


class CandidateKind(IntEnum):
    INSTRUCTION = 1
    REFERENCE = 2
    RUNTIME = 3


@dataclass(frozen=True, slots=True)
class SurfacePlacement:
    kind: CandidateKind
    block: PromptIRBlock
    key: str
    reminder_tag: str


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
    supports_surface: bool
    def plan_surface(self, prompt_ir: PromptIR, *, freeze_persona: bool) -> tuple[SurfacePlacement, ...]: ...
    def compile_surface(self, fragments: list[PromptFragment], overlays: list[PromptIRBlock],
                        *, freeze_persona: bool) -> tuple[Groups, tuple[SurfacePlacement, ...]]: ...
    def compile(self, fragments: list[PromptFragment], overlays: list[PromptIRBlock]) -> Groups: ...
    def render_system(self, blocks: tuple[PromptIRBlock, ...], project: Callable[[str], str]) -> str: ...
    def render_sections(self, sections: tuple[tuple[str, str], ...]) -> str: ...
    def render_reminder(self, body: str, priority: str = "high") -> str: ...
    def render_context_text(self, title: str, body: str, update_kind: str, update_body: str,
                            *, has_body: bool, raw: bool, has_parts: bool) -> tuple[str, ...]: ...
    def normalize_messages(self, messages: list[dict[str, Any]]) -> list[dict[str, Any]]: ...


class NativeLayoutBinding(Protocol):
    def plan_surface(self, manifest: tuple[bool, tuple[SurfaceRow, ...]]) -> SurfaceReply: ...
    def compile_surface(self, manifest: tuple[tuple[FragmentRow, ...], tuple[SurfaceFacts, ...], bool]) -> tuple[LayoutReceipt, SurfaceReply]: ...
    def compile(self, rows: tuple[FragmentRow, ...]) -> LayoutReceipt: ...
    def group(self, rows: tuple[tuple[str, str, str], ...]) -> tuple[tuple[str, str], ...]: ...
    def render(self, groups: tuple[tuple[str, str], ...]) -> tuple[int, int, str]: ...
    def render_reminder(self, body: str, priority: str) -> str: ...
    def render_context_text(self, value: tuple[str, str, str, str, bool, bool, bool]) -> tuple[str, ...]: ...
    def normalize_user_text(self, rows: UserTextRows) -> UserTextReceipt: ...


class NativeLayoutModule(Protocol):
    PROMPT_LAYOUT_ENABLED: int
    PROMPT_SURFACE_ENABLED: int
    PROMPT_TEXT_RENDER_ENABLED: int
    PromptLayout: Callable[[int], NativeLayoutBinding]


class NativePromptLayout:
    def __init__(self, module: object) -> None:
        binding = cast(NativeLayoutModule, module)
        if binding.PROMPT_LAYOUT_ENABLED != 1:
            raise RuntimeError("native prompt layout capability unavailable")
        if getattr(binding, "PROMPT_TEXT_RENDER_ENABLED", 0) != 2:
            raise RuntimeError("native prompt text render contract unavailable")
        self._native = binding.PromptLayout(1)
        try:
            self.supports_surface = binding.PROMPT_SURFACE_ENABLED == 1
        except AttributeError:  # Older installed images only expose layout.
            self.supports_surface = False

    def plan_surface(self, prompt_ir: PromptIR, *, freeze_persona: bool) -> tuple[SurfacePlacement, ...]:
        if not self.supports_surface:
            raise RuntimeError("native prompt surface contract unavailable")
        blocks: list[tuple[int, PromptIRBlock]] = []
        rows: list[SurfaceRow] = []
        for region, group in ((2, prompt_ir.developer_blocks), (3, prompt_ir.user_context_blocks),
                              (4, prompt_ir.runtime_reminder_blocks)):
            for block in group:
                blocks.append((region, block))
                rows.append((region, block.block_id, block.title, str(block.metadata.get("source_provider", "")),
                             str(block.block_id or "runtime_guidance").strip() if region == 4 else "",
                             "history_state" in block.metadata))
        return self._decode_surface(self._native.plan_surface((freeze_persona, tuple(rows))), blocks)

    @staticmethod
    def _decode_surface(reply: SurfaceReply, blocks: list[tuple[int, PromptIRBlock]]) -> tuple[SurfacePlacement, ...]:
        raw_code, ordinal, entries = reply
        code = LayoutCode(raw_code)
        if code is not LayoutCode.OK:
            raise LayoutError(code, ordinal)
        result = []
        previous = -1
        for ordinal, raw_kind, key, tag in entries:
            if not previous < ordinal < len(blocks):
                raise RuntimeError("native prompt surface changed block order")
            kind = CandidateKind(raw_kind)
            if blocks[ordinal][0] != int(kind) + 1 or not key or bool(tag) != (kind is CandidateKind.RUNTIME):
                raise RuntimeError("native prompt surface changed block identity")
            result.append(SurfacePlacement(kind, blocks[ordinal][1], key, tag))
            previous = ordinal
        return tuple(result)

    @staticmethod
    def _compile_input(fragments: list[PromptFragment], overlays: list[PromptIRBlock],
                       *, surface: bool) -> tuple[list[FragmentRow], list[str], list[SurfaceFacts]]:
        rows: list[FragmentRow] = []
        bodies = []
        facts: list[SurfaceFacts] = []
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
            block_id = str(metadata.get("block_id") or "")
            rows.append((section, target, str(fragment.title or ""), block_id,
                         fragment.priority, reminder_priority, bool(body), keep_protocol, False))
            if surface:
                facts.append((str(metadata.get("source_provider", "")), block_id.strip(), bool(block_id),
                              "history_state" in metadata))
        rows.extend(("", "", block.title, block.block_id, 0, int(block.metadata.get("source_priority", 1000) or 1000),
                     True, False, True) for block in overlays)
        if surface:
            facts.extend((str(block.metadata.get("source_provider", "")), block.block_id.strip(), bool(block.block_id),
                          "history_state" in block.metadata) for block in overlays)
        return rows, bodies, facts

    @staticmethod
    def _decode_layout(reply: LayoutReceipt, fragments: list[PromptFragment], overlays: list[PromptIRBlock],
                       bodies: list[str]) -> tuple[Groups, list[tuple[int, PromptIRBlock]]]:
        raw_code, ordinal, placements = reply
        code = LayoutCode(raw_code)
        if code is not LayoutCode.OK:
            raise LayoutError(code, ordinal)
        groups: list[list[PromptIRBlock]] = [[], [], [], []]
        ordered: list[tuple[int, PromptIRBlock]] = []
        seen = set()
        for ordinal, region, block_id, title in placements:
            if ordinal in seen or not 0 <= ordinal < len(fragments) + len(overlays) or not 1 <= region <= 4:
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
            ordered.append((region, block))
        if any(len(fragments) + i not in seen for i in range(len(overlays))):
            raise RuntimeError("native prompt layout omitted an overlay")
        return (tuple(groups[0]), tuple(groups[1]), tuple(groups[2]), tuple(groups[3])), ordered

    def compile(self, fragments: list[PromptFragment], overlays: list[PromptIRBlock]) -> Groups:
        rows, bodies, _ = self._compile_input(fragments, overlays, surface=False)
        return self._decode_layout(self._native.compile(tuple(rows)), fragments, overlays, bodies)[0]

    def compile_surface(self, fragments: list[PromptFragment], overlays: list[PromptIRBlock],
                        *, freeze_persona: bool) -> tuple[Groups, tuple[SurfacePlacement, ...]]:
        if not self.supports_surface:
            raise RuntimeError("native prompt surface contract unavailable")
        rows, bodies, facts = self._compile_input(fragments, overlays, surface=True)
        layout, surface = self._native.compile_surface((tuple(rows), tuple(facts), freeze_persona))
        groups, ordered = self._decode_layout(layout, fragments, overlays, bodies)
        return groups, self._decode_surface(surface, ordered)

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

    def render_reminder(self, body: str, priority: str = "high") -> str:
        return self._native.render_reminder(body, priority)

    def render_context_text(self, title: str, body: str, update_kind: str, update_body: str,
                            *, has_body: bool, raw: bool, has_parts: bool) -> tuple[str, ...]:
        return self._native.render_context_text((title, body, update_kind, update_body, has_body, raw, has_parts))


    def normalize_messages(self, messages: list[dict[str, Any]]) -> list[dict[str, Any]]:
        authors = [dict(message) for message in messages if isinstance(message, dict)]
        opaque: list[tuple[int, dict[str, Any]]] = []
        rows: list[tuple[bool, UserContent]] = []
        for index, message in enumerate(authors):
            user = str(message.get("role") or "").strip() == "user"
            body: UserContent = ""
            if user:
                content = message.get("content")
                if isinstance(content, str):
                    body = content
                elif isinstance(content, list):
                    first = len(opaque)
                    opaque.extend((index, item) for item in content if isinstance(item, dict))
                    body = tuple(range(first, len(opaque)))
                else:
                    text = str(content or "")
                    body = (text,) if text else ()
            rows.append((user, body))
        output = []
        start = 0
        for count, merged in self._native.normalize_user_text(tuple(rows)):
            if type(count) is not int or count < 1:
                raise RuntimeError("native user-text receipt has invalid extent")
            end = start + count
            if end > len(authors) or ((merged is None) != (count == 1)):
                raise RuntimeError("native user-text receipt has invalid extent")
            message = authors[start]
            if isinstance(merged, str):
                message["content"] = merged
            elif isinstance(merged, tuple):
                parts = []
                for part in merged:
                    if isinstance(part, str):
                        parts.append({"type": "text", "text": part})
                    elif type(part) is int and 0 <= part < len(opaque) and start <= opaque[part][0] < end:
                        parts.append(dict(opaque[part][1]))
                    else:
                        raise RuntimeError("native user-text receipt has invalid part identity")
                message["content"] = parts
            elif merged is not None:
                raise RuntimeError("native user-text receipt has invalid content")
            output.append(message)
            start = end
        if start != len(authors):
            raise RuntimeError("native user-text receipt has incomplete extent")
        return output
