"""Typed fragment placement receipt; authored plugin text stays at the facade."""
from __future__ import annotations

from dataclasses import dataclass
from enum import IntEnum
from typing import Any, Callable, Protocol, Sequence, cast

from pal.foundation.native_contracts import bind_native_factory, require_native_version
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
L1SurfaceInput = tuple[tuple[tuple[FragmentRow, ...], tuple[SurfaceFacts, ...], bool], tuple[str, ...], bool]
L1SurfaceReceipt = tuple[LayoutReceipt, SurfaceReply, tuple[tuple[str, ...], ...],
                         tuple[tuple[int, str], ...], tuple[tuple[tuple[str, str], ...], ...]]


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


@dataclass(frozen=True, slots=True)
class L1PromptSurface:
    # Detached section identities and authored candidate blocks only.
    # No history blocks are reconstructed as Python IR. Cold epochs carry
    # only the actual rendered instruction documents.
    system: tuple[str, ...]
    developer: tuple[str, ...]
    user: tuple[str, ...]
    reminder: tuple[str, ...]
    history_states: dict[str, Any]
    surface: tuple[SurfacePlacement, ...]
    preamble: tuple[tuple[str, str], ...]

    def metadata(self) -> dict[str, Any]:
        return {
            "fragment_sections": [*self.system, *self.developer],
            "system_sections": list(self.system),
            "developer_sections": list(self.developer),
            "user_context_blocks": list(self.user),
            "reminder_sections": list(self.reminder),
            "history_states": self.history_states,
        }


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
    def compile_l1_surface(self, fragments: list[PromptFragment], overlays: list[PromptIRBlock],
                           *, freeze_persona: bool, project: Callable[[str], str] | None) -> L1PromptSurface: ...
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
    def compile_l1_surface(self, value: L1SurfaceInput) -> L1SurfaceReceipt: ...
    def compile(self, rows: tuple[FragmentRow, ...]) -> LayoutReceipt: ...
    def group(self, rows: tuple[tuple[str, str, str], ...]) -> tuple[tuple[str, str], ...]: ...
    def render(self, groups: tuple[tuple[str, str], ...]) -> tuple[int, int, str]: ...
    def render_reminder(self, body: str, priority: str) -> str: ...
    def render_context_text(self, value: tuple[str, str, str, str, bool, bool, bool]) -> tuple[str, ...]: ...
    def normalize_user_text(self, rows: UserTextRows) -> UserTextReceipt: ...


class NativeLayoutModule(Protocol):
    PROMPT_LAYOUT_ENABLED: int
    PROMPT_FRAGMENT_ORDER_ENABLED: int
    PROMPT_SURFACE_ENABLED: int
    PROMPT_TEXT_RENDER_ENABLED: int
    PromptLayout: Callable[[int], NativeLayoutBinding]


class NativePromptLayout:
    def __init__(self, module: object) -> None:
        binding = cast(NativeLayoutModule, module)
        require_native_version(lambda: binding.PROMPT_LAYOUT_ENABLED, 1, "native prompt layout capability unavailable")
        require_native_version(lambda: binding.PROMPT_TEXT_RENDER_ENABLED, 2, "native prompt text render contract unavailable")
        require_native_version(lambda: binding.PROMPT_SURFACE_ENABLED, 2, "native prompt surface contract unavailable")
        require_native_version(lambda: binding.PROMPT_FRAGMENT_ORDER_ENABLED, 1, "native prompt fragment order contract unavailable")
        factory = bind_native_factory(lambda: ((), binding.PromptLayout), (), "native prompt layout capability unavailable")
        self._native = factory(1)
        self.supports_surface = True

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
    def _surface_entries(reply: SurfaceReply, regions: Sequence[int]) -> tuple[tuple[int, CandidateKind, str, str], ...]:
        raw_code, ordinal, entries = reply
        code = LayoutCode(raw_code)
        if code is not LayoutCode.OK:
            raise LayoutError(code, ordinal)
        result = []
        previous = -1
        for ordinal, raw_kind, key, tag in entries:
            if not previous < ordinal < len(regions):
                raise RuntimeError("native prompt surface changed block order")
            kind = CandidateKind(raw_kind)
            if regions[ordinal] != int(kind) + 1 or not key or bool(tag) != (kind is CandidateKind.RUNTIME):
                raise RuntimeError("native prompt surface changed block identity")
            result.append((ordinal, kind, key, tag))
            previous = ordinal
        return tuple(result)

    @classmethod
    def _decode_surface(cls, reply: SurfaceReply, blocks: list[tuple[int, PromptIRBlock]]) -> tuple[SurfacePlacement, ...]:
        return tuple(SurfacePlacement(kind, blocks[ordinal][1], key, tag)
                     for ordinal, kind, key, tag in cls._surface_entries(reply, [region for region, _ in blocks]))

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
    def _validate_layout(reply: LayoutReceipt, fragment_count: int, overlay_count: int) -> tuple[BlockReceipt, ...]:
        raw_code, ordinal, placements = reply
        code = LayoutCode(raw_code)
        if code is not LayoutCode.OK:
            raise LayoutError(code, ordinal)
        seen = set()
        for ordinal, region, _, _ in placements:
            if ordinal in seen or not 0 <= ordinal < fragment_count + overlay_count or not 1 <= region <= 4:
                raise RuntimeError("native prompt layout receipt has invalid identities")
            seen.add(ordinal)
            if ordinal >= fragment_count and region != 4:
                raise RuntimeError("native prompt overlay changed target")
        if any(fragment_count + i not in seen for i in range(overlay_count)):
            raise RuntimeError("native prompt layout omitted an overlay")
        return placements

    @staticmethod
    def _block_from_placement(placement: BlockReceipt, fragments: list[PromptFragment],
                              overlays: list[PromptIRBlock], bodies: list[str]) -> PromptIRBlock:
        ordinal, region, block_id, title = placement
        if ordinal >= len(fragments):
            return overlays[ordinal - len(fragments)]
        fragment = fragments[ordinal]
        metadata = {**fragment.metadata, "source_section": fragment.section, "source_title": fragment.title}
        if region in (1, 2):
            metadata["source_priority"] = fragment.priority
        return PromptIRBlock(block_id=block_id, title=title, content=bodies[ordinal], metadata=metadata)

    @classmethod
    def _decode_layout(cls, reply: LayoutReceipt, fragments: list[PromptFragment], overlays: list[PromptIRBlock],
                       bodies: list[str]) -> tuple[Groups, list[tuple[int, PromptIRBlock]]]:
        placements = cls._validate_layout(reply, len(fragments), len(overlays))
        groups: list[list[PromptIRBlock]] = [[], [], [], []]
        ordered: list[tuple[int, PromptIRBlock]] = []
        for placement in placements:
            region = placement[1]
            block = cls._block_from_placement(placement, fragments, overlays, bodies)
            groups[region - 1].append(block)
            ordered.append((region, block))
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

    def compile_l1_surface(self, fragments: list[PromptFragment], overlays: list[PromptIRBlock],
                           *, freeze_persona: bool, project: Callable[[str], str] | None) -> L1PromptSurface:
        if not self.supports_surface:
            raise RuntimeError("native prompt surface contract unavailable")
        rows, bodies, facts = self._compile_input(fragments, overlays, surface=True)
        cold = project is not None
        instruction_bodies = (*bodies, *("" for _ in overlays)) if cold else ()
        layout, surface, sections, state_rows, instructions = self._native.compile_l1_surface(
            ((tuple(rows), tuple(facts), freeze_persona), instruction_bodies, cold))
        placements = self._validate_layout(layout, len(fragments), len(overlays))
        entries = self._surface_entries(surface, [placement[1] for placement in placements])
        if len(sections) != 4 or len(instructions) != 2 or (not cold and any(instructions)):
            raise RuntimeError("invalid native L1 prompt surface inventory")
        # Only opaque author-owned values cross back by their exact ordinal.
        # Native owns whether and where a state appears in the section ledger.
        history_states: dict[str, Any] = {}
        for ordinal, block_id in state_rows:
            if type(ordinal) is not int or not 0 <= ordinal < len(rows):
                raise RuntimeError("invalid native prompt state ordinal")
            metadata = (fragments[ordinal].metadata if ordinal < len(fragments)
                        else overlays[ordinal - len(fragments)].metadata)
            if "history_state" not in metadata:
                raise RuntimeError("native prompt state omitted its authored value")
            history_states[block_id] = metadata["history_state"]
        preamble = []
        if project is not None:
            for role, groups in zip(("system", "developer"), instructions):
                text = self.render_sections(tuple((tag, project(body)) for tag, body in groups))
                if text:
                    preamble.append((role, text))
        candidates = tuple(SurfacePlacement(kind, self._block_from_placement(placements[ordinal], fragments, overlays, bodies), key, tag)
                           for ordinal, kind, key, tag in entries)
        return L1PromptSurface(sections[0], sections[1], sections[2], sections[3],
                               history_states, candidates, tuple(preamble))

    def render_sections(self, sections: tuple[tuple[str, str], ...]) -> str:
        normalized = tuple((str(tag or "").strip(), str(body or "").strip()) for tag, body in sections)
        code, ordinal, text = self._native.render(normalized)
        if code != 0:
            if code == 1 and 0 <= ordinal < len(normalized):
                raise ValueError(f"invalid XML prompt tag: {normalized[ordinal][0]!r}")
            raise RuntimeError("invalid native prompt render receipt")
        return text

    def render_system(self, blocks: tuple[PromptIRBlock, ...], project: Callable[[str], str]) -> str:
        return self._render_instruction_rows(tuple((block.block_id, str(block.block_id or "").strip() or "system_context", block.content.strip())
                                                   for block in blocks), project)

    def _render_instruction_rows(self, rows: tuple[tuple[str, str, str], ...], project: Callable[[str], str]) -> str:
        groups = self._native.group(rows)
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
