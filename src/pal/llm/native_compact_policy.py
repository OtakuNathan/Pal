"""Native resident semantic checkpoint validation; portable policy remains the reference."""
from __future__ import annotations

from dataclasses import dataclass
import json
from types import ModuleType
from typing import Protocol

from pal.foundation import utc_now
from pal.llm.compaction_engine import CompactionSnapshot
from pal.llm.resident_compaction import PalCompactionPolicy
from pal.memory.compact import SUMMARY_ENTRY_ID, SUMMARY_TITLE
from pal.memory.contracts import L2Entry
from pal.memory.proposals import normalize_memory_candidates


class NativeCheckpointPort(Protocol):
    def validate(self, raw: str, policy: str, kind: str, candidates: bool,
                 references: str) -> tuple[int, str, str, str, str, str, str]: ...


@dataclass(frozen=True, kw_only=True)
class NativePalCompactionPolicy(PalCompactionPolicy):
    validator: NativeCheckpointPort

    def validate_checkpoint(self, raw_text: str, snapshot: CompactionSnapshot) -> L2Entry:
        references = []
        for transcript in (snapshot.memory_items if snapshot is not None else ()):
            for message in transcript:
                meta = dict(message.payload or {})
                for ref in (*meta.get("result_snapshots", ()), *dict(meta.get("_pal_result_state") or {}).get("snapshot_refs", ())):
                    references.append(dict(ref))
        code, diagnostic, summary, core, raw_candidates, retained, rendered = self.validator.validate(
            str(raw_text or ""), self.policy_id, self.kind, self.accepts_memory_candidates,
            json.dumps(references, separators=(",", ":"), allow_nan=False))
        if code == 1:
            raise ValueError(diagnostic)
        if code != 0:
            raise RuntimeError(diagnostic or "native checkpoint validation receipt refused")
        payload = json.loads(core)
        if self.accepts_memory_candidates:
            payload["memory_candidates"], diagnostics = normalize_memory_candidates(json.loads(raw_candidates))
            if diagnostics:
                payload["compaction_diagnostics"] = diagnostics
        selected = json.loads(retained)
        if selected:
            payload["result_snapshots"] = selected
        return L2Entry(
            entry_id=SUMMARY_ENTRY_ID, kind="summary", scope="system", title=SUMMARY_TITLE,
            summary=summary, search_text=summary, source_kind="l1_compaction", candidate_state="stable",
            touched_at=utc_now(), payload=payload, rendered=rendered,
        )


def bind_native_compaction_policy(module: ModuleType) -> PalCompactionPolicy:
    if module.__dict__.get("COMPACT_CHECKPOINT_ENABLED", 0) != 1:
        return PalCompactionPolicy()
    return NativePalCompactionPolicy(validator=module.CompactCheckpoint(0))
