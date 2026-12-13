"""Production-Python resident assembly of the reference oracle child.

Nothing here re-implements the resident: the real ``PalCore``, turn executor,
execution runtime, memory service, prompt/codec pipeline, resident history owner,
checkpoint store and restore run unchanged. This module supplies the offline
model/tool/delivery ends, drives the verified ingress and schedule programs at
their actual gate occurrences, and records what the resident actually did.
"""
from __future__ import annotations

import asyncio
import sys
from pathlib import Path
from concurrent.futures import Future
import signal
import threading
from collections.abc import Mapping
from dataclasses import dataclass, field
from typing import Any

from pal.channel.contracts import ChannelEnvelope, EndpointConfig, ResponseHandle
from pal.core.main_context import MainContext
from pal.core.runtime_config import RuntimeConfig
from pal.core.runtime_state import RuntimeSnapshotCoordinator, runtime_spec_hash
from pal.core.scheduling import ResidentTurnKind
from pal.execution.backend import build_execution_runtime
from pal.failure import FailureRuntime, register_with_core as register_failure
from pal.foundation import EventEnvelope, PalV2Database
from pal.llm import EndpointResolver, LLMRuntime
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.repository import PalRuntimeSettingModel, RuntimeSettingRepository
from pal.memory import MemoryService, register_with_core as register_memory
from pal.memory.persistence.checkpoint import RESIDENT_LOGICAL_COROUTINE_ID
from pal.memory.persistence.contracts import RESIDENT_HISTORY
from pal.memory.persistence.owner import ResidentHistory, ResidentHistoryPromptProvider
from pal.shared import EventKind, SourceKind
from pal.shared.tool_protocol import ToolCallIR, ToolResultIR

from reference_dependency import load_dependency, verified_legacy_revision

LEGACY_REVISION = verified_legacy_revision()
if LEGACY_REVISION is not None:
    # The child has already authenticated the legacy source. Never load
    # the current checkout's fixture to repair a missing pinned import.
    from pal.llm import register_with_core as register_llm
    from pal.core.capabilities import register_with_core as register_core_capabilities
    from pal.core.runtime import PalCore
    from pal.core.scheduling import CoreTurnPhase, SchedulingEvent, TurnLease, reduce_scheduling
else:
    # The isolated demo omits the checkout root. Load only its test package here.
    _checkout = str(Path(__file__).resolve().parents[3])
    sys.path.insert(0, _checkout)
    try:
        import tests.legacy_host
    finally:
        sys.path.remove(_checkout)
    from tests.legacy_host.llm_registration import register_with_core as register_llm
    from tests.legacy_host.capabilities import register_with_core as register_core_capabilities
    from tests.legacy_host.runtime import PalCore
    from tests.legacy_host.scheduling import CoreTurnPhase, SchedulingEvent, TurnLease, reduce_scheduling

from reference_arguments import ReferenceArguments
from reference_endpoints import (
    EndpointError,
    OfflineDeliveryEndpoint,
    ScriptedModelTransport,
    ScriptedToolBox,
)
from reference_evidence import EvidenceSession, jsonable
from reference_fixture import FixtureCorrelationError, FixtureStreams
from reference_restart import RestartMarkerError, publish_restart_ready
from reference_schedule import GateStep, ScheduleError

_fixture_contract = load_dependency("pal_native_fixture_contract")
_provider_observation = load_dependency("pal_native_provider_observation").provider_observation
_ROUND_POINT_REASONS = frozenset({"round", "turn", "interrupted", "aborted"})
_EXIT_KINDS = {"success": "completed", "interrupted": "interrupted", "failed": "aborted"}


class ReferenceRunError(RuntimeError):
    """The isolated reference run cannot continue; no successful comparison."""


class _Terminated(BaseException):
    """The supervised restart cut was reached; unwind without a final manifest."""


@dataclass
class _TurnState:
    turn_id: str
    round: int = 0
    status: str = ""
    effects: int = 0
    pending_effects: dict[str, int] = field(default_factory=dict)
    lease: TurnLease | None = None
    gate_rows: tuple[GateStep, ...] = field(default_factory=tuple)
    failure_kind: str = "unsupported"


class _RoundPointHistory:
    """Observe the production round/turn checkpoints through the history port."""

    def __init__(self, inner: Any, session: "ReferenceSession") -> None:
        self._inner = inner
        self._session = session

    async def checkpoint_async(self, reason: str, *, rebase: bool = False) -> bool:
        return await self._session.checkpoint_async(self._inner, reason, rebase=rebase)

    def __getattr__(self, name: str) -> Any:
        return getattr(self._inner, name)


class ReferenceSession:
    """One child invocation of the production resident under a verified fixture."""

    def __init__(
        self,
        arguments: ReferenceArguments,
        streams: FixtureStreams,
        evidence: EvidenceSession,
        *,
        incarnation: int,
        resume: bool,
    ) -> None:
        self._arguments = arguments
        self._streams = streams
        self._evidence = evidence
        self.incarnation = incarnation
        self._resume = resume
        self._config = RuntimeConfig(runtime_root=arguments.recovery_root)
        self._database: PalV2Database | None = None
        self._context: MainContext | None = None
        self._core: PalCore | None = None
        self._memory: MemoryService | None = None
        self._llm: LLMRuntime | None = None
        self._history: ResidentHistory | None = None
        self._tools: ScriptedToolBox | None = None
        self._delivery: OfflineDeliveryEndpoint | None = None
        self._loop: asyncio.AbstractEventLoop | None = None
        self._turn = _TurnState(turn_id="")
        self._model_requests = 0
        self._reply_receipts = 0
        self._point_status = "not_attempted"
        self._point_error = ""
        self._restart_cut_requested = False
        self._restart_cut_done = False
        self._stop_requested = False
        self._interrupt_receipts: list[Future[Any]] = []
        self._admission_recorded = False
        self._closed = False
        self._ingress_records: list[Any] = []
        self._retained_lease: TurnLease | None = None
        self._turn_lease: TurnLease | None = None
        self._interjection_message_id: str = ""
        self._interjection_posted = False
        self._fatal: BaseException | None = None

    # ── lifecycle ───────────────────────────────────────────────────────
    def run(self) -> int:
        self._assemble()
        try:
            self._drive()
        finally:
            self.shutdown()
        return 0

    def _assemble(self) -> None:
        arguments = self._arguments
        arguments.recovery_root.mkdir(parents=True, exist_ok=True)
        arguments.evidence_dir.mkdir(parents=True, exist_ok=True)
        self._database = PalV2Database(arguments.recovery_root / "runtime.sqlite3")
        self._database.initialize([PalRuntimeSettingModel])
        settings = RuntimeSettingRepository()
        self._model_transport = ScriptedModelTransport(self._streams, self)
        endpoint = _fixture_contract.endpoint_model(arguments.wire)
        self._llm = LLMRuntime(
            EndpointResolver(endpoints=(endpoint,)),
            settings,
            endpoint_invoker=ShapeEndpointInvoker(transport=self._model_transport),
            config=self._config,
        )
        self._llm.refresh_runtime_settings()
        self._llm.refresh_llm_endpoints()
        self._llm.set_active_endpoint(endpoint.endpoint_id)
        self._memory = MemoryService()
        context = MainContext(execution_runtime=build_execution_runtime())
        context.execution_runtime.runtime_root = arguments.recovery_root
        register_memory(context, self._memory)
        register_llm(context, self._llm)
        core = PalCore(context=context, config=self._config)
        register_core_capabilities(core)
        register_failure(core, FailureRuntime())
        self._delivery = OfflineDeliveryEndpoint(self._streams, self)
        context.port_registry["channel:channel"] = self._delivery
        self._context = context
        self._core = core
        self._tools = ScriptedToolBox(context.execution_runtime, self._streams, self)
        self._tools.mount()
        # The same production durable-point owner the resident app composes: the
        # proxy only observes the round/turn saves the resident already performs.
        self._history = ResidentHistory(
            arguments.recovery_root,
            context,
            core.state.diagnostics,
            coordinator=RuntimeSnapshotCoordinator(context.module_registry),
            spec_hash=self._runtime_spec_hash,
            timezone_name="UTC",
        )
        context.port_registry.register(
            RESIDENT_HISTORY, _RoundPointHistory(self._history, self)
        )
        context.prompt_fragment_registry.register(
            ResidentHistoryPromptProvider(arguments.recovery_root)
        )
        self._subscribe()
        if self._resume:
            self._restore_for_resume()

    def _runtime_spec_hash(self) -> str:
        assert self._context is not None
        return runtime_spec_hash(
            self._context.module_registry,
            identity_parts={"host": RESIDENT_LOGICAL_COROUTINE_ID},
        )

    def _subscribe(self) -> None:
        bus = self._context.core_event_bus  # type: ignore[union-attr]
        bus.subscribe("turn.start", self._on_turn_start)
        bus.subscribe("turn.end", self._on_turn_end)

    # ── restore (incarnation 2 is restore-only) ─────────────────────────
    def _restore_for_resume(self) -> None:
        assert self._history is not None
        assert self._context is not None
        history = self._history
        snapshot = history.store.read()
        if snapshot is None:
            raise ReferenceRunError("restart resume requires a durable round point")
        if str(snapshot.get("runtime_spec_hash") or "") != self._runtime_spec_hash():
            raise ReferenceRunError("restored point does not belong to this resident")
        history.protect(snapshot)
        # Existing restore normalizes an in-flight resident turn to interrupted;
        # it never resumes that continuation.
        if LEGACY_REVISION is not None:
            from pal.runtime_app import _interrupt_active_resident_turns as interrupt_active_resident_turns
        else:
            from pal.core.runtime_state import interrupt_active_resident_turns
        prepared = interrupt_active_resident_turns(snapshot)
        asyncio.run(
            RuntimeSnapshotCoordinator(self._context.module_registry).restore(prepared)
        )
        saved = asyncio.run(history.checkpoint_async("restore", rebase=True))
        if not saved:
            raise ReferenceRunError(str(history.last_error) or "restore failed")
        self._point_status = "saved"
        self._verify_restored_history()
        self._evidence.history((None, None, None), "restore", self._l1_turns())

    def _verify_restored_history(self) -> None:
        """Interrupted history must keep the original ordered tool pairs."""
        assert self._memory is not None
        expected = list(self._streams.fixture_tool_call_ids(1))
        observed: list[str] = []
        turns = tuple(self._memory.l1_store.turns.turns)
        if not turns:
            raise ReferenceRunError("restore produced no canonical L1 turns")
        for turn in turns:
            state = str(getattr(getattr(turn, "state", None), "value", turn.state))
            if state != "interrupted":
                raise ReferenceRunError(
                    f"restored turn {turn.turn_id!r} is {state!r}, not interrupted"
                )
            open_calls: list[str] = []
            for message in turn.messages:
                for part in message.parts:
                    if isinstance(part, ToolCallIR):
                        open_calls.append(part.call_id)
                        observed.append(part.call_id)
                    elif isinstance(part, ToolResultIR):
                        if not open_calls or open_calls.pop(0) != part.call_id:
                            raise ReferenceRunError(
                                "restored tool result does not pair with its ordered call"
                            )
            if open_calls:
                raise ReferenceRunError(
                    f"restored turn {turn.turn_id!r} has an unpaired tool call"
                )
        if observed != expected:
            raise ReferenceRunError(
                "restored tool pairs do not match the fixture's ordered call ids"
            )

    def shutdown(self) -> None:
        """Idempotent: release this child's handles, never the driver's."""
        if self._closed:
            return
        self._closed = True
        if self._tools is not None:
            try:
                self._tools.unmount()
            except Exception:
                pass
        if self._llm is not None:
            try:
                self._llm.close()
            except Exception:
                pass
        if self._core is not None:
            try:
                self._core.close()
            except Exception:
                pass
        if self._context is not None:
            try:
                self._context.execution_runtime.shutdown()
            except Exception:
                pass
        if self._database is not None:
            try:
                self._database.peewee_db.close()
            except Exception:
                pass
        self._delivery = None

    # ── driving ─────────────────────────────────────────────────────────
    def _drive(self) -> None:
        assert self._core is not None
        self._loop = asyncio.new_event_loop()
        asyncio.set_event_loop(self._loop)
        try:
            self._drive_loop()
        except _Terminated:
            pass
        finally:
            asyncio.set_event_loop(None)
            self._loop.close()
            self._loop = None

    def _read_ingress(self) -> list[Any]:
        records: list[Any] = []
        while True:
            record = self._streams.next_ingress()
            if record is None:
                return records
            records.append(record)

    def _drive_loop(self) -> None:
        core = self._core
        loop = self._loop
        assert core is not None and loop is not None
        self._ingress_records = self._read_ingress()
        script = self._arguments.script
        if self._resume:
            self._streams.assert_no_orphan_rows(self.incarnation)
            self._streams.schedule.assert_consumed(self.incarnation)
            self._evidence.finish()
            return
        if not self._ingress_records:
            raise ReferenceRunError("verified slice has no ingress")
        if script == "priority_and_barriers":
            self._priority_startup(self._ingress_records[0])
            self.raise_if_failed()
            if not self._interjection_posted:
                raise ReferenceRunError(
                    "the first_tool_in_flight hold did not see the interjection post"
                )
        elif script == "stale_teardown":
            self._run_ingress(self._ingress_records[0])
            self.raise_if_failed()
            self._retained_lease = self._turn_lease
            if self._retained_lease is None:
                raise ReferenceRunError("first turn left no released lease to retain")
            self._run_ingress(self._ingress_records[1])
            self.raise_if_failed()
        else:
            for record in self._ingress_records:
                self._run_ingress(record)
                self.raise_if_failed()
        self.raise_if_failed()
        if script == "restart" and not self._restart_cut_done:
            raise ScheduleError("restart replay reached ingress end before its restart cut")
        self._streams.schedule.assert_consumed(self.incarnation)
        self._evidence.finish()

    def _run_ingress(self, record: Any) -> None:
        self._run_turn(
            str(record["message_id"]),
            str(record["text"]),
            str(record["binding"]),
            queued=True,
        )

    def _run_turn(
        self, turn_id: str, text: str, binding: str, *, queued: bool, posted: bool = False
    ) -> None:
        core = self._core
        loop = self._loop
        assert core is not None and loop is not None
        self._turn = _TurnState(turn_id=turn_id)
        self._stop_requested = False
        self._admission_recorded = False
        if queued:
            self._evidence.resident([turn_id, None, None, "queued_user", None, None, turn_id])
        if not posted:
            core.receive_event(self._envelope_for(turn_id, text, binding))
        loop.run_until_complete(core.run_until_idle_async(max_iterations=256))
        loop.run_until_complete(self._settle_turn(turn_id))

    def _envelope_for(self, turn_id: str, text: str, binding: str) -> EventEnvelope:
        endpoint = EndpointConfig(
            endpoint_id=binding, channel_kind="offline", binding_key=binding
        )
        event = EventEnvelope(
            event_kind=EventKind.USER_MESSAGE,
            source_kind=SourceKind.CHANNEL,
            payload={"text": text},
            correlation_id=turn_id,
            event_id=turn_id,
        )
        return EventEnvelope(
            event_kind=EventKind.USER_MESSAGE,
            source_kind=SourceKind.CHANNEL,
            payload=ChannelEnvelope(
                event=event,
                endpoint=endpoint,
                response_handle=ResponseHandle(
                    endpoint_id=binding, reply_target={"message_id": turn_id}
                ),
            ),
            correlation_id=turn_id,
            event_id=turn_id,
        )

    # ── priority_and_barriers startup ───────────────────────────────────
    def _priority_startup(self, record: Any) -> None:
        core = self._core
        loop = self._loop
        assert core is not None and loop is not None
        scheduler = core.state.scheduler
        scheduler.set_barrier("quiescing:reset", True)
        scheduler.set_barrier("quiescing:shutdown", True)
        message_id = str(record["message_id"])
        self._turn = _TurnState(turn_id=message_id)
        self._stop_requested = False
        self._admission_recorded = False
        self._evidence.resident([message_id, None, None, "queued_user", None, None, message_id])
        core.receive_event(
            self._envelope_for(message_id, str(record["text"]), str(record["binding"]))
        )
        loop.run_until_complete(core.run_until_idle_async(max_iterations=8))
        if scheduler.state.owner is not None:
            raise ReferenceRunError("barrier did not hold the post from taking a lease")
        if not self._is_queued(message_id):
            raise ReferenceRunError("barrier post was not queued for this resident")
        self._probe_background_admission()
        scheduler.set_barrier("quiescing:reset", False)
        self._probe_background_admission()
        scheduler.set_barrier("quiescing:shutdown", False)
        core.notify_ready()
        loop.run_until_complete(core.run_until_idle_async(max_iterations=256))
        loop.run_until_complete(self._settle_turn(message_id))

    def _probe_background_admission(self) -> None:
        core = self._core
        assert core is not None
        decision = reduce_scheduling(
            core.state.scheduler.state,
            SchedulingEvent.ADMIT,
            kind=ResidentTurnKind.BACKGROUND,
            pending_users=True,
        )
        if decision.accepted or decision.reason != "barrier":
            raise ReferenceRunError(
                f"background admission probe observed {decision.reason!r}, not a barrier"
            )
        self._evidence.resident(
            [
                None,
                None,
                None,
                "admission_refused",
                None,
                None,
                [ResidentTurnKind.BACKGROUND.value, decision.reason],
            ]
        )

    def _is_queued(self, message_id: str) -> bool:
        assert self._core is not None
        return any(
            str(getattr(getattr(envelope, "event", None), "event_id", "")) == message_id
            for envelope in self._core.state.pending_channel_turns
        )

    # ── interjection hold (priority_and_barriers) ───────────────────────
    async def _priority_interjection_async(self) -> None:
        core = self._core
        if core is None:
            raise ReferenceRunError("interjection reached before the resident was driven")
        if self._interjection_posted:
            return
        if len(self._ingress_records) < 2:
            raise ReferenceRunError("priority replay has no successor ingress to interject")
        record = self._ingress_records[1]
        message_id = str(record["message_id"])
        self._interjection_message_id = message_id
        core.receive_event(
            self._envelope_for(message_id, str(record["text"]), str(record["binding"]))
        )
        for _ in range(20_000):
            if self._is_queued(message_id):
                self._interjection_posted = True
                return
            await asyncio.sleep(0)
        raise ReferenceRunError("interjection post did not reduce into this chat's queue")

    # ── stale_teardown task receipt ─────────────────────────────────────
    def _duplicate_task_finished(self) -> None:
        core = self._core
        old = self._retained_lease
        if core is None or old is None:
            raise ReferenceRunError("no retained lease for the duplicate task receipt")
        scheduler = core.state.scheduler
        phase_before = scheduler.state.phase.value
        decision = scheduler.transition(
            SchedulingEvent.TASK_FINISHED, turn_id=old.turn_id, lease=old
        )
        live = scheduler.state.owner
        if decision.accepted:
            raise ReferenceRunError("stale task receipt released the successor")
        if live is None or live.turn_id != self._turn.turn_id:
            raise ReferenceRunError("successor does not own the resident while held")
        self._evidence.resident(
            [
                old.turn_id,
                old.generation,
                None,
                "stale",
                None,
                None,
                [
                    SchedulingEvent.TASK_FINISHED.value,
                    self._lease_identity(old),
                    self._lease_identity(live),
                    phase_before,
                ],
            ]
        )

    @staticmethod
    def _lease_identity(lease: TurnLease) -> list[Any]:
        return [lease.turn_id, lease.kind.value, lease.generation]

    # ── durable point and the restart cut ───────────────────────────────
    async def checkpoint_async(self, inner: Any, reason: str, *, rebase: bool = False) -> bool:
        if reason in _ROUND_POINT_REASONS:
            armed = self._streams.fault_for("close_checkpoint", self.incarnation)
            if armed in ("unavailable", "closure_pending", "transport"):
                self._observe_point("degraded")
                return False
        saved = bool(await inner.checkpoint_async(reason, rebase=rebase))
        if reason in _ROUND_POINT_REASONS:
            self._observe_point("saved" if saved else "degraded")
        return saved

    def _observe_point(self, status: str) -> None:
        self._point_status = status
        self._evidence.resident(
            [
                self._turn.turn_id,
                self._turn.lease.generation if self._turn.lease else None,
                self._turn.round or None,
                "point_saved" if status == "saved" else "point_degraded",
                None,
                None,
                status,
            ]
        )
        self._apply_stimuli(self._streams.reach("accepted_round_saved", self.incarnation))
        if self._restart_cut_requested and not self._restart_cut_done:
            self._perform_restart_cut()

    def _perform_restart_cut(self) -> None:
        self._evidence.seal_restart_cut()
        # Close only the sealed evidence writer before the driver can crash us.
        self._evidence.abort()
        self._publish_restart_and_wait()
        raise _Terminated()

    def _publish_restart_and_wait(self) -> None:
        """Publish readiness only after the supervising driver's signal is armed."""
        released = threading.Event()

        def _release(_signum: int, _frame: Any) -> None:
            released.set()

        previous: dict[int, Any] = {}
        try:
            for number in (signal.SIGTERM, signal.SIGINT):
                try:
                    previous[number] = signal.signal(number, _release)
                except (ValueError, OSError) as error:
                    raise ReferenceRunError("restart signal handler unavailable") from error
            # A driver may send SIGTERM immediately after observing the marker.
            # Publish only after both handlers can settle that notification.
            try:
                publish_restart_ready(self._arguments.evidence_dir, self._arguments.sha256)
            except RestartMarkerError as error:
                raise ReferenceRunError(str(error)) from error
            self._restart_cut_done = True
            released.wait()
        finally:
            for number, handler in previous.items():
                try:
                    signal.signal(number, handler)
                except (ValueError, OSError):
                    pass

    # ── observed boundaries ─────────────────────────────────────────────
    def _on_turn_start(self, topic: str, payload: dict[str, Any]) -> None:
        assert self._core is not None
        lease = self._core.state.scheduler.state.owner
        if lease is not None:
            self._turn_lease = lease
            self._turn.lease = lease
        self._evidence.resident(
            [
                self._turn.turn_id,
                lease.generation if lease else None,
                None,
                "reserved",
                None,
                None,
                "chat",
            ]
        )

    def _on_turn_end(self, topic: str, payload: dict[str, Any]) -> None:
        status = str(payload.get("status") or "")
        self._turn.status = status
        generation = self._turn.lease.generation if self._turn.lease else None
        exit_kind = _EXIT_KINDS.get(status, "aborted")
        if status == "failed":
            self._evidence.resident(
                [
                    self._turn.turn_id,
                    generation,
                    self._turn.round or None,
                    "failure",
                    None,
                    None,
                    [self._turn.failure_kind, "uncertain"],
                ]
            )
        self._evidence.resident(
            [
                self._turn.turn_id,
                generation,
                self._turn.round or None,
                "program_finished",
                None,
                None,
                exit_kind,
            ]
        )

    def _l1_turns(self) -> Any:
        if self._memory is None:
            return []
        return jsonable(tuple(self._memory.l1_store.turns.turns))

    async def _settle_turn(self, turn_id: str) -> None:
        # A gate can post an asynchronous control interrupt while the model
        # worker exits. Observe the real control operation's completion (and
        # its checkpoint) rather than racing it when capturing close evidence.
        receipts, self._interrupt_receipts = self._interrupt_receipts, []
        for receipt in receipts:
            await asyncio.wrap_future(receipt)
        delivery = self._delivery
        if delivery is not None:
            delivery.flush_deliveries()
        generation = self._turn.lease.generation if self._turn.lease else None
        subject = (turn_id, generation, self._turn.round or None)
        self._evidence.history(subject, "close", self._l1_turns())
        status = self._turn.status or "failed"
        exit_kind = _EXIT_KINDS.get(status, "aborted")
        # Closure extent describes the observed memory settlement, not
        # whether the *turn* completed. An interrupted turn can have a
        # perfectly successful close. Use the same receipt semantics as the
        # native edge and do not infer authority from the exit label.
        record = self._memory.l1_store.turns.get(turn_id) if self._memory is not None else None
        if record is None:
            memory, extent = "unconfirmed", "uncertain"
        elif self._memory.active_l1_turn(turn_id) is not None:
            memory, extent = "pending", "not_applied"
        else:
            memory, extent = "closed", "applied"
        self._evidence.closure(
            subject, exit_kind, memory, self._point_status, None, extent, memory == "unconfirmed"
        )
        if self._turn.lease is not None and self._core is not None:
            if self._core.state.scheduler.state.phase == CoreTurnPhase.IDLE:
                self._evidence.resident(
                    [
                        turn_id,
                        generation,
                        self._turn.round or None,
                        "released",
                        None,
                        None,
                        self._turn.lease.kind.value,
                    ]
                )

    # ── endpoint callbacks ──────────────────────────────────────────────
    def peek_model_request(self) -> int:
        return self._model_requests + 1

    def commit_model_request(self) -> None:
        self._model_requests += 1
        self._turn.round += 1

    def on_model_send(self, request: Any) -> None:
        if not self._admission_recorded:
            self._evidence.history(
                (self._turn.turn_id, None, None), "admission", self._l1_turns()
            )
            self._admission_recorded = True
        self._apply_stimuli(self._streams.reach("model_stream_open", self.incarnation))
        self._resident_effect("effect_submitted", "generate")
        fields = _provider_observation(
            getattr(self._llm, "last_request", None), request,
            getattr(self._llm, "active_endpoint_id", None),
        )
        self._evidence.provider(
            (self._turn.turn_id, None, self._turn.round or None),
            fields["body"], fields["prefix"], fields["tools"], fields["replay"], fields["route"],
        )

    def on_model_frames_consumed(self) -> None:
        self._resident_effect("effect_completed", "generate")

    def on_present_update(self, binding: Any) -> None:
        """Continuing pre-tool text presents on the opening binding; nothing else."""
        self._resident_effect("effect_submitted", "present_update")
        self._resident_effect("effect_completed", "present_update")

    def _resident_effect(self, mark: str, effect_kind: str) -> None:
        if mark == "effect_submitted":
            self._turn.effects += 1
            sequence = self._turn.effects
            self._turn.pending_effects[effect_kind] = sequence
            status = "queued"
        else:
            sequence = self._turn.pending_effects.pop(effect_kind)
            status = "ok"
        self._evidence.resident(
            [
                self._turn.turn_id,
                self._turn.lease.generation if self._turn.lease else None,
                self._turn.round or None,
                mark,
                effect_kind,
                sequence,
                status,
            ]
        )

    def verify_tool_publication(self, records: Any) -> None:
        assert self._context is not None
        runtime = self._context.execution_runtime
        for record in records:
            name = str(record["name"])
            spec = runtime.get_tool_spec(name)
            if spec is None:
                raise EndpointError(f"production resident did not publish tool {name!r}")
            if _normalize_json(spec.get("input_schema")) != _normalize_json(
                dict(record["input_schema"])
            ):
                raise EndpointError(
                    f"tool {name!r} published a different input schema than the fixture"
                )

    def on_tool_issue(self, call_id: str, name: str, arguments: Any) -> None:
        self._turn.gate_rows = self._streams.reach(
            "first_tool_in_flight", self.incarnation
        )
        self._evidence.tool(
            (self._turn.turn_id, None, self._turn.round or None),
            "issue",
            call_id,
            name,
            jsonable(arguments),
        )

    async def tool_gate_async(self) -> None:
        """Apply the held-gate stimulus before the tool body is claimed."""
        rows, self._turn.gate_rows = self._turn.gate_rows, ()
        for row in rows:
            if row.stimulus == "stop_after_accept":
                self._latch_stop_after_batch()
                await self._post_interrupt_async()
            elif row.stimulus == "priority_and_barriers":
                await self._priority_interjection_async()
            else:
                self._apply_stimulus(row)

    def tool_gate_sync(self) -> None:
        """Synchronous fallback for a tool boundary that cannot await."""
        rows, self._turn.gate_rows = self._turn.gate_rows, ()
        for row in rows:
            self._apply_stimulus(row)

    def authority_result(self, name: str, call_id: str, armed: str) -> Any:
        from pal.shared import RejectedResult, RetryDirective

        result = RejectedResult(
            kind="rejected",
            error_code=armed,
            error=f"tool {name} was refused at the authority check",
            retry=RetryDirective.DO_NOT_RETRY,
            llm_text=f"tool {name} was refused at the authority check",
        )
        self.on_tool_fault(name, call_id, "authority_check", armed)
        return result

    def on_tool_fault(self, name: str, call_id: str, stage: str, fault: str) -> None:
        self._turn.failure_kind = fault
        self._evidence.tool(
            (self._turn.turn_id, None, self._turn.round or None),
            "fault",
            call_id,
            name,
            {"stage": stage, "fault": fault},
        )

    def on_tool_result(self, name: str, call_id: str, response: Any) -> None:
        self._evidence.tool(
            (self._turn.turn_id, None, self._turn.round or None),
            "result",
            call_id,
            name,
            jsonable(response),
        )

    def request_stop_after_uncertain_issue(self) -> None:
        if self._stop_requested:
            return
        self._stop_requested = True
        self._latch_stop_after_batch()
        self._post_interrupt()

    def on_delivery_pending(self) -> None:
        self._apply_stimuli(self._streams.reach("delivery_pending", self.incarnation))

    def next_reply_receipt(self) -> str:
        self._reply_receipts += 1
        return f"reference-outbox:{self.incarnation}:{self._reply_receipts}"

    def on_outbox_accepted(self, receipt: str, text: str) -> None:
        self._evidence.outbox(
            (self._turn.turn_id, None, self._turn.round or None),
            "accepted",
            receipt,
            {"endpoint": "reference-offline"},
            text,
        )
        self._evidence.resident(
            [
                self._turn.turn_id,
                self._turn.lease.generation if self._turn.lease else None,
                self._turn.round or None,
                "local_reply_accepted",
                None,
                None,
                receipt,
            ]
        )

    def on_outbox_rejected(self, reason: str, text: str) -> None:
        self._evidence.outbox(
            (self._turn.turn_id, None, self._turn.round or None),
            "rejected",
            None,
            {"reason": reason, "endpoint": "reference-offline"},
            text,
        )

    def on_delivery(self, receipt: str, outcome: str, diagnostic: str) -> None:
        stage = "delivered" if outcome == "delivered" else outcome
        status: Any = (
            {"diagnostic": diagnostic} if diagnostic else {"endpoint": "reference-offline"}
        )
        self._evidence.delivery(
            (self._turn.turn_id, None, self._turn.round or None), stage, receipt, status
        )

    # ── stimuli ─────────────────────────────────────────────────────────
    def _apply_stimuli(self, rows: tuple[GateStep, ...]) -> None:
        for row in rows:
            self._apply_stimulus(row)

    def _apply_stimulus(self, row: GateStep) -> None:
        if row.stimulus == "stop_before_accept":
            self._latch_interrupt()
            self._post_interrupt()
        elif row.stimulus == "stop_after_accept":
            self._latch_stop_after_batch()
            self._post_interrupt()
        elif row.stimulus == "restart":
            self._restart_cut_requested = True
        elif row.stimulus == "stale_teardown":
            self._duplicate_task_finished()

    def _active_continuation(self) -> Any:
        core = self._core
        if core is None:
            raise ReferenceRunError("interrupt reached before the resident was driven")
        return core.state.active_turns.get(self._turn.turn_id)

    def is_secondary_scope(self, binding: Any) -> bool:
        """True for a presentation on a different conversation scope.

        The production interjection acknowledgment replies on the queued
        message's own binding; that scope is not this turn's opening delivery
        authority, so it presents rather than accepting an outbox reply.
        """
        core = self._core
        if core is None:
            return False
        continuation = core.state.active_turns.get(self._turn.turn_id)
        active = getattr(continuation, "delivery_binding", None)
        active_scope = getattr(active, "control_scope_key", None)
        reply_scope = getattr(binding, "control_scope_key", None)
        return bool(active_scope and reply_scope and active_scope != reply_scope)

    def _latch_stop_after_batch(self) -> None:
        """The production normal stop of an already accepted tool batch."""
        continuation = self._active_continuation()
        if continuation is not None:
            continuation.stop_after_tool_batch = True

    def _latch_interrupt(self) -> None:
        """The production interrupt decision for a not-yet-accepted draft."""
        continuation = self._active_continuation()
        if continuation is not None:
            continuation.interrupted = True
            continuation.interrupt_reason = "interrupted"

    def _post_interrupt(self) -> None:
        core = self._core
        loop = self._loop
        if core is None or loop is None:
            raise ReferenceRunError("interrupt reached before the resident was driven")
        coroutine = core.turn_manager.interrupt_active_turn(reason="interrupted")
        if loop.is_running():
            future = asyncio.run_coroutine_threadsafe(coroutine, loop)
            self._interrupt_receipts.append(future)
        else:
            loop.run_until_complete(coroutine)

    async def _post_interrupt_async(self) -> None:
        core = self._core
        if core is None:
            raise ReferenceRunError("interrupt reached before the resident was driven")
        await core.turn_manager.interrupt_active_turn(reason="interrupted")

    # ── fatal endpoint/correlation failures ──────────────────
    def fail_fatally(self, error: BaseException) -> None:
        """A correlation/body defect must fail the child, even from a worker."""
        if self._fatal is None:
            self._fatal = error

    def raise_if_failed(self) -> None:
        if self._fatal is not None:
            raise ReferenceRunError(
                f"{type(self._fatal).__name__}: {self._fatal}"
            ) from self._fatal




def _normalize_json(value: Any) -> Any:
    if isinstance(value, dict):
        return {str(key): _normalize_json(item) for key, item in value.items()}
    if isinstance(value, (list, tuple)):
        return [_normalize_json(item) for item in value]
    return value


__all__ = [
    "ReferenceRunError",
    "ReferenceSession",
    "FixtureCorrelationError",
    "ScheduleError",
    "EndpointError",
]
