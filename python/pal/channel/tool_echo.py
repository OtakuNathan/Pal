"""Shared display for detached tool facts. No registry, plugin imports or routing."""

from __future__ import annotations

import re
from collections.abc import Mapping
from dataclasses import dataclass
from typing import Any

from pal.shared.agent_io import ChannelMessage


@dataclass(frozen=True, slots=True)
class ToolEcho:
    """Public facts detached from the original receipt and its reply route."""

    tool_name: str
    ok: bool
    elapsed_ms: int
    tag: str
    payload: Mapping[str, Any]


def show_tool_activity(name: str, args: object = None) -> bool:
    """Keep shell commands quiet, including legacy Socket op_tool_call frames."""
    name = name.strip()
    if name == "call_tool" and isinstance(args, Mapping):
        return args.get("alias") != "run_shell" and args.get("name") != "run_shell"
    return name != "run_shell"


class BaseToolRenderer:
    """Channels override render_tool, return None to ignore, or call super()."""

    def render(self, frame: Mapping[str, Any]) -> ChannelMessage | None:
        activity = frame.get("activity")
        if isinstance(activity, dict) and activity.get("phase") == "started":
            return None
        payload = frame.get("payload")
        tag = frame.get("tag")
        if not isinstance(payload, dict) or type(tag) is not str:
            return None
        # Also support the original Checklist declaration before transport.
        if "tool_name" not in frame and "ok" not in frame and "elapsed_ms" not in frame:
            if tag != "checklist":
                return None
            return self.render_tool(ToolEcho("", True, 0, tag, payload))
        name, ok, elapsed = frame.get("tool_name"), frame.get("ok"), frame.get("elapsed_ms")
        if (type(name) is not str or not re.fullmatch(r"[A-Za-z0-9_.:-]{1,256}", name)
                or type(ok) is not bool or type(elapsed) is not int or not 0 <= elapsed < 1 << 64
                or not re.fullmatch(r"[a-z0-9_.-]{0,64}", tag)):
            return None
        return self.render_tool(ToolEcho(name, ok, elapsed, tag, payload))

    def render_tool(self, echo: ToolEcho) -> ChannelMessage | None:
        if not show_tool_activity(echo.tool_name):
            return None
        if echo.tag == "checklist":
            return render_checklist(echo.payload) if echo.ok else None
        # Never dump arbitrary payloads or render a tool-supplied template.
        status = "ok" if echo.ok else "failed"
        return ChannelMessage(text=f"[tool] {echo.tool_name} · {status} · {echo.elapsed_ms} ms")


_BASE_RENDERER = BaseToolRenderer()


def render_tool_echo(frame: Mapping[str, Any]) -> ChannelMessage | None:
    """Apply the shared policy for a channel that needs no overrides."""
    return _BASE_RENDERER.render(frame)


def render_checklist(data: Mapping[str, Any]) -> ChannelMessage | None:
    action = data.get("action")
    if action == "clear" and data.get("active") is False:
        return ChannelMessage(text="Checklist cleared.", tag="checklist", payload={"action": "clear", "active": False})
    if action not in ("upsert", "check") or data.get("active") is not True:
        return None
    done, total, first = data.get("done"), data.get("total"), data.get("first")
    steps = data.get("steps")
    if (type(done) is not int or type(total) is not int or type(first) is not int
            or not 0 <= done < total <= 64 or not 0 <= first < total
            or not isinstance(steps, list) or len(steps) != min(8, total - first)):
        return None
    lines = [f"Checklist progress {done}/{total}"]
    if first:
        lines.append(f"… {first} earlier steps")
    for item in steps:
        if not isinstance(item, dict) or item.get("status") not in ("completed", "pending", "in_progress"):
            return None
        step = item.get("step")
        if not isinstance(step, str) or not 1 <= len(step) <= 160 or type(item.get("clipped", False)) is not bool:
            return None
        # Don't pass control characters or terminal escape sequences to a TTY.
        step = "".join(ch if ch.isprintable() else " " for ch in step)
        if item.get("clipped"):
            step = step[:159] + "…"
        mark = "✅" if item["status"] == "completed" else "⬜"
        lines.append(f"{mark} {step}")
    remaining = total - first - len(steps)
    if remaining:
        lines.append(f"… {remaining} more steps")
    return ChannelMessage(text="\n".join(lines), tag="checklist",
                          payload={"action": action, "active": True, "done": done, "total": total})
