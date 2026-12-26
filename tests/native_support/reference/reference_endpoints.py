"""Offline model, tool and delivery endpoints of the reference oracle.

The production resident is unchanged: the model runs through the real
``ShapeEndpointInvoker``/wire codecs, tool calls run through the real execution
runtime and reply acceptance runs through the real channel port. Only the three
external ends are scripted, and each consumes exactly the verified fixture record
matching the actual boundary identity.
"""
from __future__ import annotations

import json
from collections.abc import Iterator, Mapping
from dataclasses import dataclass
from typing import Any

from pal.execution.contracts import CapabilityCall
from pal.llm.shapes.base import _JSONFrame
from pal.shared import EffectOutcome, FailedResult, RetryDirective

from reference_dependency import load_dependency, verified_legacy_revision
from reference_fixture import FixtureCorrelationError, FixtureStreams
from reference_schedule import ScheduleError


class EndpointError(RuntimeError):
    """A scripted endpoint could not honour the accepted resident contract."""


# ── wire framing ────────────────────────────────────────────────────────
def _frame_payloads(payload: Any) -> list[dict[str, Any]]:
    """Turn one verified fixture payload into ordered transport JSON frames."""
    if isinstance(payload, Mapping):
        return [dict(payload)]
    if isinstance(payload, list):
        if not all(isinstance(item, Mapping) for item in payload):
            raise EndpointError("structured fixture frame must be a JSON object")
        return [dict(item) for item in payload]
    if not isinstance(payload, (bytes, bytearray)):
        raise EndpointError("fixture frame payload is neither bytes nor JSON")
    try:
        text = bytes(payload).decode("utf-8")
    except UnicodeDecodeError as error:
        raise EndpointError(f"fixture wire bytes are not UTF-8: {error}") from error
    stripped = text.lstrip()
    if stripped.startswith("{") or stripped.startswith("["):
        value = json.loads(stripped)
        return _frame_payloads(value)
    frames: list[dict[str, Any]] = []
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith((":", "event:", "id:", "retry:")):
            continue
        if line.startswith("data:"):
            line = line[len("data:"):].strip()
        if not line or line == "[DONE]":
            continue
        value = json.loads(line)
        if not isinstance(value, Mapping):
            raise EndpointError("wire frame is not a JSON object")
        frames.append(dict(value))
    return frames


# ── model endpoint ──────────────────────────────────────────────────────
@dataclass
class ScriptedModelTransport:
    """``LLMJSONTransportPort`` returning the verified frame group for the send."""

    streams: FixtureStreams
    session: Any

    def frames(self, endpoint: Any, request: Any) -> Iterator[_JSONFrame]:
        try:
            if str(getattr(request, "operation", "generate")) != "generate":
                raise EndpointError(
                    f"fixture replay does not script the {request.operation!r} model operation"
                )
            request_ordinal = self.session.peek_model_request()
            payloads = self.streams.next_provider_group(
                self.session.incarnation, request_ordinal
            )
            self.session.commit_model_request()
            self.session.on_model_send(request)
            frames: list[dict[str, Any]] = []
            for payload in payloads:
                frames.extend(_frame_payloads(payload))
            if not frames:
                raise EndpointError("fixture model send produced no transport frames")
            for index, frame in enumerate(frames):
                yield _JSONFrame(index, frame)
            self.session.on_model_frames_consumed()
        except (FixtureCorrelationError, EndpointError) as error:
            self.session.fail_fatally(error)
            raise

    def activate_endpoint(self, endpoint_id: str) -> None:
        return None

    def close(self) -> None:
        return None


# ── tool endpoint ───────────────────────────────────────────────────────
_fixture_contract = load_dependency("pal_native_fixture_contract")


class ScriptedToolBox:
    """Fixture-declared tools mounted on the production execution runtime."""

    def __init__(self, runtime: Any, streams: FixtureStreams, session: Any) -> None:
        self._runtime = runtime
        self._streams = streams
        self._session = session
        self._handle: Any = None
        self._transport_lost = False

    def mount(self) -> None:
        records = self._streams.tool_schemas()
        self._handle = _fixture_contract.fixture_tool_handle(
            records, self._invoke_sync, self._invoke_async,
            legacy_reference=verified_legacy_revision() is not None,
        )
        self._runtime.mount_subtree(self._handle)
        self._session.verify_tool_publication(records)

    def unmount(self) -> None:
        if self._handle is not None:
            self._runtime.unmount_subtree(self._handle)
            self._handle = None

    def _issue(self, name: str, call: CapabilityCall) -> str:
        tool_call = (call.meta or {}).get("tool_call")
        call_id = str(getattr(tool_call, "call_id", "") or "")
        if not call_id:
            raise EndpointError("tool invocation carries no accepted call_id")
        self._session.on_tool_issue(call_id, name, dict(call.args))
        return call_id

    def _invoke_sync(self, name: str, call: CapabilityCall) -> Any:
        try:
            call_id = self._issue(name, call)
            self._session.tool_gate_sync()
            return self._complete(name, call_id)
        except (FixtureCorrelationError, EndpointError) as error:
            return self._fatal_result(error)

    async def _invoke_async(self, name: str, call: CapabilityCall) -> Any:
        try:
            call_id = self._issue(name, call)
            await self._session.tool_gate_async()
            return self._complete(name, call_id)
        except (FixtureCorrelationError, EndpointError) as error:
            return self._fatal_result(error)

    def _fatal_result(self, error: BaseException) -> Any:
        """A defect must fail the child, even when first seen in a worker."""
        self._session.fail_fatally(error)
        return FailedResult(
            kind="failed",
            error_code="reference_replay",
            error=f"{type(error).__name__}: {error}",
            effect=EffectOutcome.UNKNOWN,
            retry=RetryDirective.RECONCILE_FIRST,
            llm_text="reference replay correlation failed",
        )

    def _complete(self, name: str, call_id: str) -> Any:
        armed = self._streams.fault_for("authority_check", self._session.incarnation)
        if armed is not None:
            return self._session.authority_result(name, call_id, armed)
        # The armed stage is inspected before a body record is claimed: a lost
        # confirmation owns no published result and must not consume one.
        after = self._streams.fault_for("tool_after_issue", self._session.incarnation)
        if after == "transport" or self._transport_lost:
            self._transport_lost = True
            self._session.on_tool_fault(
                name, call_id, "tool_after_issue", after or "transport"
            )
            self._session.request_stop_after_uncertain_issue()
            return FailedResult(
                kind="failed",
                error_code="transport",
                error="tool issue lost its confirmation; the effect is uncertain",
                effect=EffectOutcome.UNKNOWN,
                retry=RetryDirective.RECONCILE_FIRST,
                llm_text="tool issue lost its confirmation; do not repeat the effect",
            )
        response = self._streams.tool_response(self._session.incarnation, call_id)
        result = _fixture_contract.fixture_tool_result(response)
        self._session.on_tool_result(name, call_id, response)
        return result


# ── delivery endpoint ───────────────────────────────────────────────────
class OfflineDeliveryEndpoint:
    """Channel port of the reference resident.

    ``queue_reply`` is real local outbox acceptance. Preamble text that the
    production executor marks as continuing is a presentation update on the
    opening binding: it is neither a local acceptance nor a delivery event.
    Remote delivery is a later, distinct stage driven by the verified transport
    record bound to the actual accepted receipt id.
    """

    def __init__(self, streams: FixtureStreams, session: Any) -> None:
        self._streams = streams
        self._session = session
        self._pending: list[tuple[Any, str, str]] = []

    def get_endpoint(self, binding: Any) -> None:
        return None

    def supports_stream_delivery(self, binding: Any) -> bool:
        return False

    def queue_reply(self, binding: Any, message: Any) -> str | None:
        text = str(getattr(message, "text", message) or "")
        if _turn_continues(binding) or self._session.is_secondary_scope(binding):
            self._session.on_present_update(binding)
            return None
        try:
            return self._accept(binding, text)
        except (FixtureCorrelationError, EndpointError) as error:
            self._session.fail_fatally(error)
            return None

    def _accept(self, binding: Any, text: str) -> str | None:
        self._session.on_delivery_pending()
        armed = self._streams.fault_for("outbox_before_accept", self._session.incarnation)
        if armed in ("outbox_rejected", "revoked"):
            self._session.on_outbox_rejected(armed, text)
            return None
        if not text:
            self._session.on_outbox_rejected("empty", text)
            return None
        receipt = self._session.next_reply_receipt()
        self._streams.bind_accepted_reply(self._session.incarnation, receipt)
        self._pending.append((binding, receipt, text))
        self._session.on_outbox_accepted(receipt, text)
        return receipt

    def queue_status(self, binding: Any, kind: str, *, payload: Any = None) -> None:
        return None

    def queue_stream_update(self, binding: Any, update: Any) -> None:
        return None

    def abort_stream(self, binding: Any, *, reason: str = "interrupted") -> None:
        return None

    def flush_deliveries(self) -> None:
        """Settle remote outcomes after local acceptance, one record each."""
        pending, self._pending = self._pending, []
        for binding, receipt, _text in pending:
            try:
                armed = self._streams.fault_for("remote_delivery", self._session.incarnation)
                if armed in ("transport", "unavailable"):
                    self._session.on_delivery(
                        receipt, "uncertain", "transport lost after acceptance"
                    )
                    continue
                record = self._streams.transport_response(self._session.incarnation, receipt)
                outcome = str(record.get("outcome"))
                if outcome == "delivered":
                    self._session.on_delivery(receipt, "delivered", "")
                else:
                    diagnostic = str(record.get("diagnostic") or outcome)
                    self._session.on_delivery(receipt, outcome, diagnostic)
            except (FixtureCorrelationError, EndpointError) as error:
                self._session.fail_fatally(error)
                return


def _turn_continues(binding: Any) -> bool:
    handle = getattr(binding, "response_handle", None)
    reply_target = getattr(handle, "reply_target", None)
    return bool(
        isinstance(reply_target, Mapping) and reply_target.get("_pal_turn_continues")
    )


__all__ = [
    "EndpointError",
    "OfflineDeliveryEndpoint",
    "ScriptedModelTransport",
    "ScriptedToolBox",
    "FixtureCorrelationError",
    "ScheduleError",
]
