from __future__ import annotations

from pal.shared.tool_protocol import ToolCallIR, new_tool_call

import asyncio
import unittest

from tests.legacy_host.runtime import PalCore as _PalCoreBootstrap
from pal.execution.approval import ApprovalExecutionDecorator, ExecutionApprovalRequest
from pal.shared import ToolExecutionResult


class RecordingRuntime:
    def __init__(self) -> None:
        self.calls: list[ToolCallIR] = []

    async def execute_tool_async(self, call: ToolCallIR, **_kwargs) -> ToolExecutionResult:
        self.calls.append(call)
        return ToolExecutionResult(name=call.name, ok=True, text="ok", llm_text="ok", status="ok")


class ApprovalExecutionDecoratorTests(unittest.TestCase):
    def test_executes_delegate_after_acceptance(self) -> None:
        async def scenario() -> None:
            delegate = RecordingRuntime()
            requested: list[str] = []
            runtime = ApprovalExecutionDecorator(
                delegate=delegate,
                classify=lambda _call: ExecutionApprovalRequest(
                    title="Confirm",
                    risk="high",
                    impact="Changes external state",
                ),
                request=lambda request, _call: requested.append(request.risk) or "accept",
            )

            result = await runtime.execute_tool_async(new_tool_call(name="op_test", args={}))

            self.assertTrue(result.ok)
            self.assertEqual(requested, ["high"])
            self.assertEqual([call.name for call in delegate.calls], ["op_test"])

        asyncio.run(scenario())

    def test_rejection_does_not_execute_delegate(self) -> None:
        async def scenario() -> None:
            delegate = RecordingRuntime()
            runtime = ApprovalExecutionDecorator(
                delegate=delegate,
                classify=lambda _call: ExecutionApprovalRequest(
                    title="Confirm",
                    risk="high",
                    impact="Changes external state",
                ),
                request=lambda _request, _call: "reject",
            )

            result = await runtime.execute_tool_async(new_tool_call(name="op_test", args={}))

            self.assertFalse(result.ok)
            self.assertEqual(result.structured["reason"], "approval_not_accepted")
            self.assertEqual(delegate.calls, [])

        asyncio.run(scenario())


    def test_non_acceptance_receipts_never_execute_delegate(self) -> None:
        async def scenario() -> None:
            class InvalidReceipt:
                def __str__(self) -> str:
                    raise AssertionError("authorization receipt must not be coerced")

            class InvalidString(str):
                def strip(self, *_args):
                    raise AssertionError("authorization receipt must be a plain string")

            for decision, normalized in (
                (None, "timeout"), ("", "timeout"), ("timeout", "timeout"),
                ("cancelled", "cancelled"), ("reject", "reject"),
                ("accept_all", "accept_all"), (True, "invalid"),
                (InvalidReceipt(), "invalid"), (InvalidString("accept"), "invalid"),
            ):
                with self.subTest(decision_type=type(decision).__name__, normalized=normalized):
                    delegate = RecordingRuntime()
                    async def request(_request, _call):
                        await asyncio.sleep(0)
                        return decision
                    runtime = ApprovalExecutionDecorator(
                        delegate=delegate,
                        classify=lambda _call: ExecutionApprovalRequest(
                            title="Confirm", risk="high", impact="Synthetic test",
                        ),
                        request=request,
                    )
                    result = await runtime.execute_tool_async(new_tool_call(name="op_test", args={}))
                    self.assertFalse(result.ok)
                    self.assertEqual(result.structured["reason"], "approval_not_accepted")
                    self.assertEqual(result.structured["decision"], normalized)
                    self.assertEqual(delegate.calls, [])

        asyncio.run(scenario())

    def test_cancelled_pending_approval_never_executes_delegate(self) -> None:
        async def scenario() -> None:
            delegate = RecordingRuntime()
            waiting = asyncio.Event()
            blocked = asyncio.Event()

            async def request(_request, _call):
                waiting.set()
                await blocked.wait()
                return "accept"

            runtime = ApprovalExecutionDecorator(
                delegate=delegate,
                classify=lambda _call: ExecutionApprovalRequest(
                    title="Confirm", risk="high", impact="Synthetic test",
                ),
                request=request,
            )
            pending = asyncio.create_task(
                runtime.execute_tool_async(new_tool_call(name="op_test", args={}))
            )
            await waiting.wait()
            self.assertEqual(delegate.calls, [])
            pending.cancel()
            with self.assertRaises(asyncio.CancelledError):
                await pending
            self.assertEqual(delegate.calls, [])

        asyncio.run(scenario())

    def test_approval_callback_failure_is_not_success(self) -> None:
        async def scenario() -> None:
            delegate = RecordingRuntime()

            async def request(_request, _call):
                raise RuntimeError("approval provider unavailable")

            runtime = ApprovalExecutionDecorator(
                delegate=delegate,
                classify=lambda _call: ExecutionApprovalRequest(
                    title="Confirm", risk="high", impact="Synthetic test",
                ),
                request=request,
            )
            with self.assertRaisesRegex(RuntimeError, "approval provider unavailable"):
                await runtime.execute_tool_async(new_tool_call(name="op_test", args={}))
            self.assertEqual(delegate.calls, [])

        asyncio.run(scenario())


    def test_direct_approval_requires_exact_request_identity(self) -> None:
        from pal.bunshin.user_interaction import BunshinUserInteractionPort

        async def scenario() -> None:
            for identity, value, expected in (
                ("other", "accept", "invalid"),
                ("other", "accept_all", "invalid"),
                (None, "accept", "invalid"),
                ("exact", True, "invalid"),
                ("exact", "unexpected", "invalid"),
                ("exact", "reject", "reject"),
                ("exact", "accept", "accept"),
            ):
                events = []
                async def emit(kind, payload):
                    events.append((kind, payload))
                async def read(_timeout):
                    request_id = events[0][1]["approval_id"]
                    return {"decision": {
                        "approval_id": request_id if identity == "exact" else identity,
                        "decision": value,
                    }}
                port = BunshinUserInteractionPort(
                    emit_event=emit, read_response=read,
                    run_id="fixture", bunshin_id="fixture", invocation_id="fixture",
                )
                decision = await port.request_approval(
                    capability_name="fixture", args_summary={}, approval_policy={},
                )
                self.assertEqual(decision, expected)
                self.assertFalse(port.auto_accept_approvals)
                self.assertEqual(events[-1][1]["approval_id"], events[0][1]["approval_id"])

        asyncio.run(scenario())


    def test_exchange_receipt_shape_is_checked(self) -> None:
        from pal.bunshin.user_interaction import BunshinUserInteractionPort

        async def scenario() -> None:
            for receipt, expected in (
                ({"approval_id": "canonical-wait", "decision": "accept"}, "accept"),
                ({"approval_id": "", "decision": "accept_all"}, "invalid"),
                ({"approval_id": "canonical-wait", "decision": True}, "invalid"),
                (None, "invalid"),
            ):
                async def emit(_kind, _payload):
                    pass

                async def forbidden(_timeout):
                    raise AssertionError("exchange owns the interaction receipt")

                async def exchange(_kind, _request):
                    return {"decision": receipt}

                port = BunshinUserInteractionPort(
                    emit_event=emit, read_response=forbidden, exchange=exchange,
                    run_id="fixture", bunshin_id="fixture", invocation_id="fixture",
                )
                result = await port.request_approval(
                    capability_name="fixture", args_summary={}, approval_policy={},
                )
                self.assertEqual(result, expected)
                self.assertFalse(port.auto_accept_approvals)

        asyncio.run(scenario())


if __name__ == "__main__":
    unittest.main()
