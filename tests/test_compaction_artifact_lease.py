"""Q12/R08: attachment leases across compaction.

Q12 — artifacts referenced by durably staged pending events survive the
reap ticks that run while a compaction holds the gate; the staging file
carries references only, never bytes.

R08 — artifacts referenced from the committed L1/seed state survive the
post-install cleanup tick and a restart (fresh manager over the same
repository) still finds the owner-scoped handle; an existing handle is
never re-requested as a new resource.
"""
from __future__ import annotations
from tests.core_factory import build_core

from tests.llm_fakes import NonStreamingLLM

from tests.turn_fakes import continuation as make_continuation

import asyncio
import tempfile
from pathlib import Path
from types import SimpleNamespace

from pal.artifact.models import (
    ArtifactHotStateModel,
    ArtifactRecordModel,
    ArtifactRepresentationModel,
)
from pal.artifact.service import ArtifactManager
from pal.artifact.repository import ArtifactRepository
from tests.legacy_host.runtime import PalCore
from pal.foundation import PalV2Database
from pal.llm.ir import ArtifactRefPartIR, LLMMessageIR, MessageRole, TextPartIR
from pal.memory.turn_ir import L1TurnIR, L1TurnState
from pal.shared import RuntimeStatus

from tests.test_compaction_gate import _BarrierEngine, _envelope
from tests.test_runtime_compaction import _memory_with_turns

SCOPE = "pal:resident"


def _ingest_artifact(manager: ArtifactManager, tmp: Path, name: str) -> str:
    path = tmp / name
    path.write_bytes(f"content-of-{name}".encode())
    ref = manager.register_ingested(
        path,
        scope_key=SCOPE,
        turn_id="t-lease",
        source_channel="test",
    )
    return str(ref.artifact_id)


def _compact_core(tmp: Path, engine_status: str = "compacted"):
    core = build_core()
    service = _memory_with_turns(2)
    database = PalV2Database(tmp / "artifacts.sqlite3")
    database.initialize([
        ArtifactRecordModel, ArtifactRepresentationModel, ArtifactHotStateModel,
    ])
    manager = ArtifactManager(
        runtime_root=tmp, repository=ArtifactRepository(),
    )
    core.context.port_registry["memory:memory"] = service
    core.context.port_registry["llm:llm"] = NonStreamingLLM()
    core.context.port_registry["artifact:artifact"] = manager
    core.turn_executor.compaction.engine = _BarrierEngine(status=engine_status)
    return core, service, manager


def _effect():
    from pal.core.turns import MemoryCompactEffect

    return MemoryCompactEffect(
        target_input_budget=8_192, reserved_output_tokens=2_048,
    )


def test_r08_seed_referenced_artifact_survives_cleanup_and_restart():
    async def scenario():
        with tempfile.TemporaryDirectory() as tmp_dir:
            tmp = Path(tmp_dir)
            core, service, manager = _compact_core(tmp)
            artifact_id = _ingest_artifact(manager, tmp, "lease-r08.txt")

            # The committed L1 (seed/active input shape) references the
            # artifact from a message part.
            service.l1_store.turns.append(L1TurnIR(
                turn_id="t-lease",
                state=L1TurnState.ACTIVE,
                messages=[LLMMessageIR(
                    role=MessageRole.USER,
                    parts=(
                        TextPartIR("run with the artifact"),
                        ArtifactRefPartIR(
                            artifact_id=artifact_id,
                            kind="file",
                            file_name="lease-r08.txt",
                        ),
                    ),
                    message_id="u1",
                )],
            ))
            continuation = make_continuation(
                turn_id="t-lease", waiting_effect_id=None,
                interrupted=False, interrupt_reason="",
                delivery_binding=None,
                pending_compact_memory_candidate_batches=[],
            )
            task = asyncio.ensure_future(
                core.turn_executor.execute_turn_effect_async(continuation, _effect())
            )
            engine = core.turn_executor.compaction.engine
            await asyncio.wait_for(engine.entered.wait(), timeout=5)
            engine.release.set()
            result = await task
            assert result.status == RuntimeStatus.OK, result

            # Post-install cleanup tick: the L1-referenced handle survives.
            assert manager.reap_expired()["retired"] == 0

            # Restart: a fresh database+repository over the same files
            # still finds the owner-scoped handle and never re-requests or
            # deletes it.
            restarted_db = PalV2Database(tmp / "artifacts.sqlite3")
            restarted_db.initialize([
                ArtifactRecordModel, ArtifactRepresentationModel, ArtifactHotStateModel,
            ])
            restarted = ArtifactManager(
                runtime_root=tmp, repository=ArtifactRepository(),
            )
            hot = restarted.select(artifact_id, SCOPE)
            assert hot["artifact"]["artifact_id"] == artifact_id
            records = [
                record for record in restarted.repository.list_records()
                if record.artifact_id == artifact_id
            ]
            assert len(records) == 1  # not re-registered as a new resource
    asyncio.run(scenario())


def test_failed_artifact_refresh_keeps_diagnostic_and_refreshes_other_ids(caplog):
    from tests.legacy_host.artifact_lease import touch_artifacts

    received = []

    def select(identity, scope):
        if identity == "a":
            raise RuntimeError("selection refused")
        received.append((identity, scope))

    context = SimpleNamespace(port_registry={"artifact:artifact": SimpleNamespace(select=select)})
    assert touch_artifacts(context, ("a", "b"), SCOPE) == 1
    assert received == [("b", SCOPE)]
    assert "artifact a" in caplog.text and "selection refused" in caplog.text
