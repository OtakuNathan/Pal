"""What the facet makes of a handler's result: settled by the record's own rules and output contract, as the legacy runtime settles it."""
from __future__ import annotations

from tests import native_facet_calls as fixture_calls
import pytest

from pal.execution.contracts import CapabilityResult
from pal.execution.native_tool_facet import FacetToolDescriptor, FacetToolHandler, FacetToolOutcome
from pal.execution.tool_facade import EffectKind, EffectOutcome, EffectReceipt, EmptyToolInput, InvocationMode, StrictToolModel, StructuredToolOutput, ToolGuidance
from pal.execution.tool_semantics import DIRECT_EXTERNAL_READ, DIRECT_NONE
from pal.plugins_builtin.native_tool_support import NativeToolMountError, mount_native_tool_provider
from pal.shared import OPERATION_NAMESPACE, RuntimeStatus, capability_action, capability_node


READ_RECOVERY = "Check the fixture once, then say what it held."


def _guidance() -> ToolGuidance:
    return ToolGuidance(purpose="purpose", use_when="use", do_not_use_when="not")


class _Counted(StrictToolModel):
    count: int


@capability_node(namespace=OPERATION_NAMESPACE, scope="module", kind="module", source="test:native", target_kind="module")
class _Reads:
    module_id = "test"

    @capability_action(
        namespace=OPERATION_NAMESPACE, scope="module", family="test", action_name="read", guidance=_guidance(),
        InputModel=EmptyToolInput, OutputModel=StructuredToolOutput, aliases=("read_thing",), execution=DIRECT_EXTERNAL_READ(is_parallel_safe=False),
    )
    def read(self, call):  # noqa: ANN001, ANN201 - the compiler's handler signature
        return CapabilityResult(status=RuntimeStatus.OK, llm_text="read it", structured={"count": 1})

    @capability_action(
        namespace=OPERATION_NAMESPACE, scope="module", family="test", action_name="miss", guidance=_guidance(),
        InputModel=EmptyToolInput, OutputModel=StructuredToolOutput, aliases=("miss_thing",), execution=DIRECT_EXTERNAL_READ(is_parallel_safe=False),
    )
    def miss(self, call):  # noqa: ANN001, ANN201
        # Recovery belongs to this failure, independent of the registration.
        return CapabilityResult(status=RuntimeStatus.NOT_FOUND, text="no such thing", llm_text="no such thing", recovery_hint=READ_RECOVERY, structured={"reason": "thing_not_found"})

    @capability_action(
        namespace=OPERATION_NAMESPACE, scope="module", family="test", action_name="refuse", guidance=_guidance(),
        InputModel=EmptyToolInput, OutputModel=StructuredToolOutput, aliases=("refuse_thing",), execution=DIRECT_EXTERNAL_READ(is_parallel_safe=False),
    )
    def refuse(self, call):  # noqa: ANN001, ANN201
        return CapabilityResult(
            status=RuntimeStatus.INVALID, text="bad input", llm_text="bad input", structured={"kind": "rejected", "retry": "correct_input"},
            effect_receipt=EffectReceipt(outcome=EffectOutcome.NOT_STARTED), recovery_hint="Name the thing by its id.",
        )

    @capability_action(
        namespace=OPERATION_NAMESPACE, scope="module", family="test", action_name="break", guidance=_guidance(),
        InputModel=EmptyToolInput, OutputModel=_Counted, aliases=("break_contract",), execution=DIRECT_EXTERNAL_READ(is_parallel_safe=False),
    )
    def break_contract(self, call):  # noqa: ANN001, ANN201
        return CapabilityResult(status=RuntimeStatus.OK, llm_text="counted", structured={"items": []})

    @capability_action(
        namespace=OPERATION_NAMESPACE, scope="module", family="test", action_name="plain", guidance=_guidance(),
        InputModel=EmptyToolInput, OutputModel=StructuredToolOutput, aliases=("plain_thing",), execution=DIRECT_NONE(is_parallel_safe=False),
    )
    def plain(self, call):  # noqa: ANN001, ANN201
        return CapabilityResult(status=RuntimeStatus.OK, text="plain", llm_text="plain", structured={"note": "no effect at all"})


def _mounted():
    handlers: dict[str, FacetToolHandler] = {}
    session = mount_native_tool_provider(
        lambda descriptor, handler: handlers.__setitem__(descriptor.alias, handler), _Reads(), module_id="test",
        lifecycle_scope="runtime", detachable=False, actions=("read_thing", "miss_thing", "refuse_thing", "break_contract", "plain_thing"),
    )
    return handlers, session


def test_an_external_read_mounts_and_its_result_is_settled_by_the_records_own_rules():
    handlers, session = _mounted()
    context = {"turn_id": "turn-1", "call_id": "c-1"}
    try:
        # A good read stands: its output is what its contract says it is.
        read = handlers["read_thing"]({}, context)
        assert isinstance(read, FacetToolOutcome) and (read.ok, read.status, read.content, read.structured) == (True, "ok", "read it", {"count": 1})
        assert read.receipt.as_tuple(read.ok) == ("complete", "applied", None)
        # A read that broke its output contract is a tool error, not an answer: the effect stays what the handler's completion made it.
        broken = handlers["break_contract"]({}, context)
        assert isinstance(broken, FacetToolOutcome) and broken.ok is False and broken.status == "error"
        assert broken.receipt.as_tuple(broken.ok) == ("failed", "applied", "safe")
        assert broken.content.startswith("Tool output contract error for break_contract; effect=applied.\nValidation error:\n")
        assert "do not repeat side effects to retrieve this output." in broken.content and '"items":[]' in broken.content.replace(" ", "")
        assert broken.structured == {"error": {"code": "output_validation_failed", "retry": "safe", "effect": "applied"}}
        # Recovery text belongs to the failed call. Structured output stays unchanged.
        missed = handlers["miss_thing"]({}, context)
        assert isinstance(missed, FacetToolOutcome) and missed.ok is False and missed.status == "error"
        assert missed.content == "no such thing" and missed.model_metadata["recovery"] == READ_RECOVERY and missed.structured == {"reason": "thing_not_found"}
        # Preserve both the rejection receipt and the handler's corrective instruction.
        refused = handlers["refuse_thing"]({}, context)
        assert isinstance(refused, FacetToolOutcome) and refused.ok is False and refused.status == "rejected"
        assert refused.receipt.as_tuple(refused.ok) == ("rejected", "not_started", "correct_input")
        assert refused.content == "bad input" and refused.model_metadata["recovery"] == "Name the thing by its id." and refused.structured == {"kind": "rejected", "retry": "correct_input"}
        # A tool with no effect needs no receipt and reports none.
        plain = handlers["plain_thing"]({}, context)
        assert isinstance(plain, FacetToolOutcome) and plain.ok is True and plain.content == "plain" and plain.structured == {"note": "no effect at all"}
    finally:
        session.close()


def test_an_effect_without_idempotency_mounts_only_with_its_custody_whatever_it_touched():
    """An external write or control is settled by the same rules; what it cannot undo is its retry, not a rollback."""
    from pal.execution.native_tool_facet import FacetDeliveryHandle
    from pal.execution.tool_facade import Idempotency, RetryPolicy
    from pal.execution.tool_semantics import DIRECT_CONTROL, DIRECT_EXTERNAL_WRITE, execution_semantics

    @capability_node(namespace=OPERATION_NAMESPACE, scope="module", kind="module", source="test:native", target_kind="module")
    class _Acts:
        module_id = "test"

        @capability_action(
            namespace=OPERATION_NAMESPACE, scope="module", family="test", action_name="send", guidance=_guidance(),
            InputModel=EmptyToolInput, OutputModel=StructuredToolOutput, aliases=("send_thing",), execution=DIRECT_EXTERNAL_WRITE(is_parallel_safe=False),
        )
        def send(self, call):  # noqa: ANN001, ANN201
            return CapabilityResult(status=RuntimeStatus.OK, llm_text="sent", structured={"sent": True})

        @capability_action(
            namespace=OPERATION_NAMESPACE, scope="module", family="test", action_name="steer", guidance=_guidance(),
            InputModel=EmptyToolInput, OutputModel=StructuredToolOutput, aliases=("steer_thing",), execution=DIRECT_CONTROL(is_parallel_safe=False),
        )
        def steer(self, call):  # noqa: ANN001, ANN201
            # A control step that failed without saying whether it took.
            return CapabilityResult(status=RuntimeStatus.ERROR, text="the page did not answer", llm_text="the page did not answer")

        @capability_action(
            namespace=OPERATION_NAMESPACE, scope="module", family="test", action_name="poke", guidance=_guidance(),
            InputModel=EmptyToolInput, OutputModel=StructuredToolOutput, aliases=("poke_thing",),
            execution=execution_semantics(is_parallel_safe=False, invocation_mode=InvocationMode.DIRECT, effect_kind=EffectKind.EXTERNAL_WRITE, idempotency=Idempotency.IDEMPOTENT, retry_policy=RetryPolicy.AUTOMATIC),
        )
        def poke(self, call):  # noqa: ANN001, ANN201
            return CapabilityResult(status=RuntimeStatus.OK, llm_text="poked", structured={"poked": True})

    registered: list[FacetToolDescriptor] = []
    for alias, effect in (("send_thing", "external_write"), ("steer_thing", "control")):
        with pytest.raises(NativeToolMountError, match=f"{alias}: a non-idempotent {effect} needs delivery custody"):
            mount_native_tool_provider(
                lambda descriptor, _handler: registered.append(descriptor), _Acts(), module_id="test", lifecycle_scope="runtime", detachable=False,
                actions=(alias,),
            )
    assert registered == []

    held: list[tuple[str, object]] = []
    def undo(result):  # noqa: ANN001 - a custody factory as the adapter calls it
        return FacetDeliveryHandle(
            commit=lambda: (held.append(("commit", result.status)), True)[1], abort=lambda: held.append(("abort", result.status)), acknowledge=lambda: None,
        )

    handlers: dict[str, FacetToolHandler] = {}
    session = mount_native_tool_provider(
        lambda descriptor, handler: handlers.__setitem__(descriptor.alias, handler), _Acts(), module_id="test", lifecycle_scope="runtime", detachable=False,
        actions=("send_thing", "steer_thing", "poke_thing"), custody={"send_thing": undo, "steer_thing": undo},
    )
    context = {"turn_id": "turn-1", "call_id": "c-1"}
    try:
        sent = handlers["send_thing"]({}, context)
        assert isinstance(sent, FacetToolOutcome) and sent.ok is True and sent.delivery is not None
        # The compiler's completion receipt makes a good write applied: repeating it is the one thing not to do.
        assert sent.content == "sent" and held == []
        # The kernel commits once the result is in the conversation; the test stands in for it.
        assert sent.delivery.commit() is True and held == [("commit", RuntimeStatus.OK)]
        # A control step that failed without a receipt is of unknown extent: reconcile before repeating.
        steered = handlers["steer_thing"]({}, context)
        assert isinstance(steered, FacetToolOutcome) and steered.ok is False and steered.status == "error"
        assert steered.content == "the page did not answer" and steered.structured is None
        # What it may have touched is held: this test's custody holds every result, and offers the undo for it.
        assert steered.delivery is not None and steered.delivery.abort is not None
        # An idempotent external write holds nothing.
        poked = handlers["poke_thing"]({}, context)
        assert isinstance(poked, FacetToolOutcome) and poked.ok is True and poked.delivery is None and poked.structured == {"poked": True}
    finally:
        session.close()


@pytest.mark.parametrize("issue", ["structured", "content", "context", "abort", "retired", "receipt"])
def test_unpublishable_reply_releases_delivery_once(tmp_path, monkeypatch, issue):
    from pal.execution import native_tool_facet as facet

    root = str(tmp_path)
    calls = []

    def abort():
        calls.append("abort")
        if issue == "abort":
            raise RuntimeError("private provider detail")

    def handler(args, context):
        if issue == "retired":
            assert facet.close_tool_facet(root) == 0
        return FacetToolOutcome(
            True, "\ud800" if issue == "content" else "text",
            structured={"value": float("nan")} if issue == "structured" else {},
            contexts=(facet.FacetToolContext("body", "reference", {"bad": object()}),) if issue in {"context", "abort"} else (),
            delivery=facet.FacetDeliveryHandle(abort=abort),
            receipt=facet.FacetReceipt("failed", EffectOutcome.UNKNOWN) if issue == "receipt" else None,
        )

    def load(session):
        descriptor = FacetToolDescriptor("read", "fixture.read", "read", {}, is_parallel_safe=False)
        session.tools["read"] = facet._RegisteredTool(descriptor, handler)

    monkeypatch.setattr(facet, "_load_declared_providers", load)
    assert facet.open_tool_facet(root) == 0
    try:
        reply = fixture_calls.invoke_tool_facet(root, ("turn", "call", "read", "fixture.read", "{}", "direct", 0, 0, 1))
        assert reply[0] is False and reply[11] is None
        assert ("abort failed" in reply[6]) == (issue == "abort")
        assert "private provider detail" not in reply[6]
        assert calls == ["abort"]
    finally:
        assert facet.close_tool_facet(root) == 0
    assert calls == ["abort"]


@pytest.mark.parametrize("effect,retry", [
    ("not_started", "safe"), ("unknown", "reconcile_first"), ("applied", "do_not_retry"),
])
def test_handler_error_keeps_owner_effect_retry_and_public_reason(effect, retry):
    from pal.execution.tool_facade import RetryDirective, ToolExecutionError

    @capability_node(namespace=OPERATION_NAMESPACE, scope="module", kind="module", source="test:native", target_kind="module")
    class Provider:
        module_id = "fixture"

        @capability_action(
            namespace=OPERATION_NAMESPACE, scope="module", family="test", action_name="probe", guidance=_guidance(),
            InputModel=EmptyToolInput, OutputModel=StructuredToolOutput, aliases=("probe_fixture",), execution=DIRECT_EXTERNAL_READ(is_parallel_safe=False),
        )
        def probe(self, call):
            raise ToolExecutionError(
                "Probe unavailable", error_code="probe_failed", recovery_hint="Inspect its state.",
                effect_receipt=EffectReceipt(outcome=EffectOutcome(effect)), retry=RetryDirective(retry),
                details={"error": {"reason": "offline"}},
            ) from RuntimeError("private exception chain")

    handlers = {}
    session = mount_native_tool_provider(
        lambda descriptor, handler: handlers.__setitem__(descriptor.alias, handler), Provider(), module_id="fixture",
        lifecycle_scope="runtime", detachable=False, actions=("probe_fixture",),
    )
    try:
        outcome = handlers["probe_fixture"]({}, {"turn_id": "turn", "call_id": "call"})
        assert not outcome.ok and outcome.status == "error"
        assert outcome.receipt.as_tuple(False) == ("failed", effect, retry)
        assert outcome.structured["error"] == {"code": "probe_failed", "effect": effect, "retry": retry}
        assert outcome.structured["details"]["error"]["reason"] == "offline"
        assert "Probe unavailable" in outcome.content and "Inspect its state." == outcome.model_metadata["recovery"] and "Inspect its state." not in outcome.content
        assert "private exception chain" not in str(outcome)
    finally:
        if session.close:
            session.close()
