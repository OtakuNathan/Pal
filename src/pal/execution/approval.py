from __future__ import annotations

from pal.shared.tool_protocol import ToolCallIR

import inspect
from dataclasses import dataclass, field
from typing import Any, Awaitable, Callable

from pal.shared import ToolExecutionResult


@dataclass(frozen=True)
class ExecutionApprovalRequest:
    title: str
    risk: str
    impact: str
    approval_kind: str = "high_risk"
    metadata: dict[str, Any] = field(default_factory=dict)


ApprovalClassifier = Callable[
    [ToolCallIR],
    ExecutionApprovalRequest | None | Awaitable[ExecutionApprovalRequest | None],
]
ApprovalRequester = Callable[
    [ExecutionApprovalRequest, ToolCallIR],
    str | Awaitable[str],
]


@dataclass
class ApprovalExecutionDecorator:
    delegate: Any
    classify: ApprovalClassifier
    request: ApprovalRequester

    def __getattr__(self, name: str) -> Any:
        return getattr(self.delegate, name)

    async def execute_tool_async(
        self,
        call: ToolCallIR,
        *,
        allow_tools: bool = True,
        budget: Any = None,
        turn_id: str | None = None,
    ) -> ToolExecutionResult:
        request = self.classify(call)
        if inspect.isawaitable(request):
            request = await request
        if request is not None:
            decision = self.request(request, call)
            if inspect.isawaitable(decision):
                decision = await decision
            # Approval is an authorization receipt, not a coercible display
            # value. Only the declared string type can convey acceptance.
            if decision is None:
                normalized = "timeout"
            elif type(decision) is str:
                normalized = decision.strip().lower() or "timeout"
            else:
                normalized = "invalid"
            if normalized != "accept":
                text = f"approval {normalized}"
                return ToolExecutionResult(
                    name=call.name,
                    ok=False,
                    text=text,
                    structured={
                        "reason": "approval_not_accepted",
                        "decision": normalized,
                        "capability": call.name,
                        "risk": request.risk,
                    },
                    call_id=call.call_id,
                    llm_text=text,
                    status="error",
                )
        execute = getattr(self.delegate, "execute_tool_async")
        return await execute(
            call,
            allow_tools=allow_tools,
            budget=budget,
            turn_id=turn_id,
        )
