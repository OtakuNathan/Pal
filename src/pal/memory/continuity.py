"""One compact seed, owned by L1 and projected as historical user reference."""
from __future__ import annotations

from dataclasses import dataclass, replace
from typing import Any, Mapping

from pal.llm.ir import LLMMessageIR, MessageRole, PromptRegionIR, TextPartIR, ReplayEnvelope
from pal.llm.compaction import is_native_window, validate_native_window
from pal.memory.contracts import L1MessageKind, L2Entry
from pal.shared.json_values import thaw_json

ANCHOR_KEY = "continuity_anchor"
SUMMARY_CONTEXT_KEY = "reference:memory.prompt.default:memory_current_summary:Conversation summary"


def standalone_continuity_id(source_id: str) -> str:
    return f"continuity:{source_id}"


def is_summary_projection(message: LLMMessageIR) -> bool:
    return message.semantic_kind == L1MessageKind.RUNTIME_CONTEXT_SUMMARY or bool(
        message.semantic_kind == "pal_prompt_context"
        and message.metadata.get("pal_authored")
        and message.metadata.get("context_key") == SUMMARY_CONTEXT_KEY
    )


@dataclass(frozen=True)
class Continuity:
    source_id: str
    entry: L2Entry
    part: TextPartIR
    anchor: str = ""
    native_window: ReplayEnvelope | None = None

    @classmethod
    def from_message(cls, message: LLMMessageIR, metadata: Mapping[str, Any]) -> Continuity:
        if is_native_window(message):
            return cls.from_rendered(message.message_id, "", "", message.metadata, None, message.replay)
        text = message.text.strip()
        standalone = text
        if not standalone.startswith(("<conversation_summary", "<compact_context")):
            standalone = f"<conversation_summary>\n{standalone}\n</conversation_summary>"
        return cls.from_rendered(message.message_id, text, standalone + "\n\n", message.metadata, metadata.get(ANCHOR_KEY))

    @classmethod
    def from_rendered(cls, source_id: str, rendered: str, standalone: str,
                      metadata: Mapping[str, Any], anchor: Any,
                      native_window: ReplayEnvelope | None = None) -> Continuity:
        """Compatibility DTO over a selected, already-rendered summary."""
        payload = thaw_json(metadata)
        if native_window is not None:
            validate_native_window(native_window)
            entry = L2Entry(entry_id="memory_summary_current", kind="summary", scope="system",
                            title="Compacted history", summary="", rendered="", payload=payload)
            return cls(source_id, entry, TextPartIR(""), native_window=native_window)
        summary = payload.get("summary", {})
        summary = summary if isinstance(summary, dict) else {}
        entry = L2Entry(
            entry_id="memory_summary_current", kind="summary", scope="system",
            title="Conversation Summary", source_kind="l1_compaction", candidate_state="stable",
            summary=str(summary.get("summary") or rendered).strip(), rendered=rendered,
            search_text=str(summary.get("search_text") or summary.get("summary") or rendered).strip(),
            payload=payload,
        )
        return cls(source_id, entry, TextPartIR(standalone), str(anchor or ""))

    @property
    def standalone_id(self) -> str:
        return standalone_continuity_id(self.source_id)

    def standalone_message(self) -> LLMMessageIR:
        """The ONE model-view message this seed projects as (R3).

        Normal compiler injection, handoff, and the projection rebase seed
        all build the reference HERE, so every surface shares one identity
        and one canonical mapping (raw source id -> this message id).
        """

        if self.native_window is not None:
            return LLMMessageIR(role=MessageRole.ASSISTANT, replay=self.native_window,
                message_id=self.standalone_id, semantic_kind="conversation_continuity",
                prompt_region=PromptRegionIR.SETTLED_HISTORY,
                metadata={"continuity_id": self.source_id})
        return LLMMessageIR(
            role=MessageRole.USER, parts=(self.part,), message_id=self.standalone_id,
            semantic_kind="conversation_continuity", prompt_region=PromptRegionIR.SETTLED_HISTORY,
            metadata={"continuity_id": self.source_id, "continuity_part_index": 0})

    def project(self, messages: list[LLMMessageIR]) -> list[LLMMessageIR]:
        """Attach the seed to already-selected request messages, not raw L1."""
        if self.native_window is not None:
            return self.project_standalone(messages)
        messages = list(messages)
        for index, message in enumerate(messages):
            if message.message_id == self.anchor:
                if message.metadata.get("continuity_id") != self.source_id:
                    messages[index] = replace(message, parts=(self.part, *message.parts),
                                              metadata={**message.metadata, "continuity_id": self.source_id,
                                                        "continuity_part_index": 0})
                return messages
        # A request without the anchored input still needs its compact seed.
        # Keep tool call/result adjacency intact by inserting before all history.
        index = next((i for i, m in enumerate(messages)
                      if m.role not in {MessageRole.SYSTEM, MessageRole.DEVELOPER}), len(messages))
        messages.insert(index, self.standalone_message())
        return messages

    def project_standalone(self, messages: list[LLMMessageIR]) -> list[LLMMessageIR]:
        """L-owned placement (v3 N11, review NEXT_STEPS §3.2).

        When the cut already owns the summary seed — the two-segment state
        after an install — the seed rides as its OWN settled historical
        reference and is never bound into a right-side user message.  The
        model view of L is then the same message the handoff sends: one L
        projection shared by normal and handoff, no summary text parked in
        an R message identity, no second injection if a summary projection
        is already present.
        """

        from pal.memory.continuity import is_summary_projection

        messages = list(messages)
        if any(message.message_id == self.standalone_id for message in messages):
            return messages
        if any(is_summary_projection(message) for message in messages):
            return messages
        index = next((i for i, m in enumerate(messages)
                      if m.role not in {MessageRole.SYSTEM, MessageRole.DEVELOPER}), len(messages))
        messages.insert(index, self.standalone_message())
        return messages
