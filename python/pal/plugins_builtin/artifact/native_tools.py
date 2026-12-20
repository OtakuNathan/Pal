"""Native tool facet provider for the artifact module.

The module owns its data. The provider opens the runtime root's database,
makes the artifact tables there when they are missing, and runs the plugin's
own service: an import registers a file as the legacy runtime does, a search
or a lookup reads what the scope has. The scope is the facet's for a turn it
is running, as the legacy resident's is its execution lifetime.

``import_artifact`` writes without idempotency, so it mounts with delivery
custody: the kernel commits the delivery once the result is in the
conversation, and the provider takes the artifact back when it is not. Its
handler is a coroutine, as the two reads are, and runs on the facet's loop.
"""
from __future__ import annotations

from collections.abc import Callable
from dataclasses import replace
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import Any

from pal.artifact.capabilities import ArtifactIntrospectionProvider
from pal.artifact.models import ArtifactHotStateModel, ArtifactRecordModel, ArtifactRepresentationModel
from pal.artifact.native_repository import installed_artifact_factory
from pal.artifact.service import ArtifactManager
from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution import native_tool_facet
from pal.execution.contracts import CapabilityResult
from pal.execution.native_tool_facet import FacetApprovalPolicy, FacetDeliveryHandle, FacetToolDescriptor, FacetToolHandler, FacetToolSession
from pal.execution.tool_facade import EffectOutcome
from pal.foundation import PalV2Database
from pal.foundation.artifact import ArtifactIngestor, StoredArtifact
from pal.artifact.contracts import ARTIFACT_STATUS_PARTIAL, ARTIFACT_STATUS_READY
from pal.plugins_builtin.native_tool_support import FacetCustodyFactory, NativeToolMountError, mount_native_tool_provider


NATIVE_ARTIFACT_ALIASES = ("import_artifact", "inspect_artifact_info", "inspect_artifact_state", "search_artifacts")


class _TurnHost:
    """What the artifact tools ask of a turn's host: the scope its artifacts live under."""

    def __init__(self, root: str) -> None:
        self.turn_io = self
        self._root = root

    def artifact_scope_for_turn(self, turn_id: str | None) -> str | None:
        return native_tool_facet.turn_scope(self._root, turn_id)


def _import_custody(service: ArtifactManager) -> FacetCustodyFactory:
    def custody(result: CapabilityResult) -> FacetDeliveryHandle | None:
        receipt = result.effect_receipt
        # A result that says it never started has nothing to settle; any other import is held until the kernel says which way.
        if receipt is not None and receipt.outcome is EffectOutcome.NOT_STARTED:
            return None
        artifact_id = str((result.structured or {}).get("artifact_id") or "")
        if not artifact_id:
            return None
        def abort() -> None:
            # The result never entered the conversation: the artifact leaves with it.
            service.retire(artifact_id, reason="tool_delivery_aborted")

        return FacetDeliveryHandle(commit=lambda: True, abort=abort, acknowledge=lambda: None)

    return custody


PAL_TOOL_FACET_API = 2


def register_native_tools(
    register: Callable[[FacetToolDescriptor, FacetToolHandler], None],
    runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None],
) -> FacetToolSession:
    """Mount the artifact module's import, lookup and search for one runtime root."""
    root = Path(runtime_root)
    try:
        factory = installed_artifact_factory()
        path = root / "pal.sqlite3"
        _prepare_tables(path)
        service = ArtifactManager(runtime_root=root, repository=factory(path))
        service.recover_lifecycle()
    except BaseException as error:
        raise NativeToolMountError(f"artifact: its tables are not usable under {runtime_root}: {error}") from error
    host = _TurnHost(str(root))
    provider = ArtifactIntrospectionProvider(service=service, execution_runtime=host)
    custody = _import_custody(service)

    async def import_stored(stored: StoredArtifact, turn_id: str, channel: str) -> CapabilityResult:
        if not host.artifact_scope_for_turn(turn_id):
            raise RuntimeError("artifact import outside active turn")
        result = await service.import_local_for_turn(stored, runtime=host, turn_id=turn_id, source_channel=channel)
        if not isinstance(result, CapabilityResult):
            raise NativeToolMountError("artifact: invalid stored import result")
        return result

    def receive(scope: str, channel: str, name: str, mime: str, data: bytes) -> native_tool_facet.IncomingArtifact:
        if len(data) > service.policy.limits.max_original_bytes:
            raise ValueError("artifact size limit")
        # The manager retains its own original. Discard the private download
        # after registration, including on a processing or storage failure.
        with TemporaryDirectory(dir=root) as staging:
            stored = ArtifactIngestor(Path(staging)).store_bytes(
                channel_kind=channel, bucket_id="inbox", file_name=name, content=data, mime_type=mime,
            )
            ref = service.register_ingested(stored, scope_key=scope, turn_id="", source_channel=channel)

        def abort() -> bool:
            return service.retire(ref.artifact_id, reason="channel_ingress_refused", scope_key=scope)

        if ref.status not in (ARTIFACT_STATUS_READY, ARTIFACT_STATUS_PARTIAL):
            if not abort():
                raise RuntimeError("channel artifact cleanup pending")
            raise RuntimeError("channel artifact processing failed")
        return native_tool_facet.IncomingArtifact(ref.artifact_id, ref.file_name, len(data), abort)

    def info_for_turn(artifact_id: str, turn_id: str) -> dict[str, Any]:
        scope = host.artifact_scope_for_turn(turn_id)
        if not scope:
            raise ValueError("artifact_scope_unavailable")
        return service.info(artifact_id, scope)

    session = mount_native_tool_provider(
        register, provider, module_id="artifact", lifecycle_scope=MODULE_TIER_DETACHABLE, detachable=True,
        actions=NATIVE_ARTIFACT_ALIASES, run_coroutines=True, custody={"import_artifact": custody},
    )
    return replace(session, artifacts=native_tool_facet.FacetArtifactPort(import_stored, custody, info_for_turn, receive))


def _prepare_tables(path: Path) -> None:
    # Provision the existing plugin schema without rebinding any live model.
    # All subsequent reads, writes and cleanup receipts belong to Portal.
    owner = PalV2Database(path)
    try:
        class Record(ArtifactRecordModel):
            class Meta:
                database = owner.peewee_db
                table_name = "artifact_records"

        class Representation(ArtifactRepresentationModel):
            class Meta:
                database = owner.peewee_db
                table_name = "artifact_representations"

        class HotState(ArtifactHotStateModel):
            class Meta:
                database = owner.peewee_db
                table_name = "artifact_hot_states"

        owner.peewee_db.create_tables((Record, Representation, HotState), safe=True)
    finally:
        owner.close()
