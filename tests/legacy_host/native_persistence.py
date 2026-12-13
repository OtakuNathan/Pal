"""Cold resident persistence binding, with no disk/key mutation on admission."""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

from tests.legacy_host.native_profile import NativeCompositionProfile
from pal.core.native_resident_manifest import NativeResidentManifest
from pal.memory.persistence.checkpoint import RESIDENT_LOGICAL_COROUTINE_ID
from pal.memory.persistence.native_archive_outbox import NativeArchiveOutbox
from pal.memory.persistence.native_archive_plan import NativeArchivePlanner
from pal.memory.persistence.native_archive_range import NativeArchiveBatchWriter
from pal.memory.persistence.native_journal import NativeJournalContract
from pal.memory.persistence.reply_stream import ReplyStreamPort, native_reply_stream


@dataclass(frozen=True, slots=True)
class NativePersistenceBindings:
    manifest: NativeResidentManifest
    reply_stream: ReplyStreamPort
    archive_planner: NativeArchivePlanner
    archive_range_writer: NativeArchiveBatchWriter
    archive_outbox: NativeArchiveOutbox
    journal: NativeJournalContract | None

    @classmethod
    def bind(cls, module: object, root: Path, profile: NativeCompositionProfile) -> NativePersistenceBindings:
        if profile.mode not in {"default", "pilot"}:
            raise RuntimeError("native persistence binding requires a native composition profile")
        strict = profile.mode == "default"
        if strict and not profile.persistence:
            if profile.persistence_reason == "legacy_requires_explicit_migration":
                raise RuntimeError("native resident requires explicit legacy journal migration")
            raise RuntimeError("native resident requires the complete journal contract")
        journal = (NativeJournalContract.bind(module, history_delta=profile.history_payload,
                                               async_mode=True, require_archive_lane=strict)
                   if profile.persistence else None)
        return cls(NativeResidentManifest(module, host=RESIDENT_LOGICAL_COROUTINE_ID,
                                          require_detached_recovery=journal is not None and journal.history_delta),
                   native_reply_stream(module), NativeArchivePlanner(module),
                   NativeArchiveBatchWriter(root, module), NativeArchiveOutbox(root, module), journal)
