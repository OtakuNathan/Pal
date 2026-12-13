"""Cold binding of the resident's native History and checkpoint data owners."""
from __future__ import annotations

from dataclasses import dataclass
from typing import cast

from tests.legacy_host.native_profile import NativeCompositionProfile
from pal.foundation.native_contracts import require_native_version
from pal.memory.history_owner import HistoryOwnerFactory, native_history_owner_factory
from pal.memory.native_checkpoint_metadata import NativeMemoryCheckpointMetadata
from pal.memory.native_turn_storage import NativeTableModule, native_turn_table_factory
from pal.memory.turn_ir import L1TurnStore


@dataclass(frozen=True, slots=True)
class NativeHistoryBindings:
    history_owner_factory: HistoryOwnerFactory | None
    turns: L1TurnStore
    checkpoint_metadata: NativeMemoryCheckpointMetadata | None

    @classmethod
    def bind(cls, module: object, profile: NativeCompositionProfile) -> NativeHistoryBindings:
        if profile.mode not in {"default", "pilot"}:
            raise RuntimeError("native history binding requires a native composition profile")
        strict = profile.mode == "default"
        if strict and not (profile.history_cut and profile.history_payload):
            raise RuntimeError("native resident requires the complete history cut and payload contract")
        if profile.history_payload and not profile.history_cut:
            raise RuntimeError("native history payload requires the cut owner")
        if profile.history_payload:
            binding = cast(NativeTableModule, module)
            require_native_version(lambda: binding.HISTORY_CONVERSATION_STAMPS_ENABLED, 1,
                                   "native conversation stamp owner contract unavailable")
        owner_factory = native_history_owner_factory(module) if profile.history_cut else None
        table_factory = (native_turn_table_factory(module, require_passive_contract=strict)
                         if profile.history_payload else None)
        metadata = (NativeMemoryCheckpointMetadata(module, retire_legacy_projection=True)
                    if profile.history_payload else None)
        # Construct and validate the actual initial table before storage
        # reconciliation. Later owners receive this same L1 store.
        return cls(owner_factory, L1TurnStore(table_factory=table_factory), metadata)
