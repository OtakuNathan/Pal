"""Model presentation of explicitly public execution facts, never the private result."""
from __future__ import annotations

import json
from typing import Any

META_BYTES = 16 * 1024
_EFFECT = {
    "not_started": "The operation did not start.",
    "not_applied": "The requested change was not applied.",
    "applied": "The operation took effect. Do not repeat applied steps.",
    "unknown": "Outcome unconfirmed. Check the affected state before retrying.",
}


def render_tail(fields: dict[str, Any], advice: str = "", *, captured: bool = False) -> str:
    lines: list[str] = []
    code = fields.get("error_code")
    if code:
        lines.append(f"[{code}]")
    effect = _EFFECT.get(str(fields.get("effect")), "")
    for text in (fields.get("error"), effect, fields.get("delivery_error"), fields.get("operation_result"),
                 fields.get("status_text"), advice.strip(), fields.get("recovery")):
        if text and text not in lines:
            lines.append(str(text))
    if fields.get("returncode") is not None:
        lines.append(f"Exit code: {fields['returncode']}")
    for key, value in fields.get("effect_receipt", {}).items():
        lines.append(f"{key}: {value}")
    for action in fields.get("affordances", ()):
        args = ", ".join(f"{k}={json.dumps(v, ensure_ascii=False, separators=(',', ':'))}"
                         for k, v in sorted(action["arguments"].items()))
        lines.append(f"{action['tool']}({args}) — {action['reason']}")
    retry = fields.get("retry")
    if retry == "do_not_retry":
        lines.append("Do not retry.")
    elif retry == "reconcile_first" and not effect:
        lines.append("Check the affected state before retrying.")
    text = "\n".join(lines)
    if len(text.encode()) > META_BYTES:
        if captured and fields.get("operation_result"):
            # A failed output validator retained the full operation body in a
            # diagnostic snapshot. Keep its recovery instructions visible.
            return render_tail({**fields, "operation_result": "See the captured failure diagnostic for the full result."}, advice)
        text = "[tool_meta_limit] Provider guidance exceeded 16 KiB. Inspect the provider before retrying."
        if effect:
            text += "\n" + effect
        if retry == "do_not_retry":
            text += "\nDo not retry."
    return "\n\n" + text if text else ""
