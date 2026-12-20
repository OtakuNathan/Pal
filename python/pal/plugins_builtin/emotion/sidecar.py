"""Broadcast only to granted, published renderers in the calling generation."""
import asyncio
from functools import partial
import json
import os
from pathlib import Path

from pal.emotion.runtime import broadcast_result
from pal.plugins.tool_sidecar import ToolProcess, active_invocation
from pal.plugins_builtin.emotion.native_tools import register_service_native_tools
from pal.plugins_builtin.emotion_contract import TOPIC


def build(root: Path) -> ToolProcess:
    async def send(emotion: str):
        body = json.dumps(emotion).encode()

        async def deliver(name):
            try:
                receipt = json.loads(await plugin.peers.client(TOPIC, name).call(body, timeout=3.0))
                if (type(receipt) is not dict or receipt.keys() != {"accepted", "skipped", "failures"}
                        or any(type(names) is not list or len(names) > 256
                               or any(type(n) is not str or not 0 < len(n) <= 128 for n in names)
                               for names in receipt.values())):
                    raise ValueError("Invalid renderer receipt")
                return receipt
            except Exception:
                return {"accepted": [], "skipped": [], "failures": [name]}

        names = active_invocation.get()["peers"].get(TOPIC, ())
        receipts = await asyncio.gather(*(deliver(name) for name in names))
        return broadcast_result(
            emotion, [n for r in receipts for n in r["accepted"]],
            [{"renderer": n, "reason": "unsupported"} for r in receipts for n in r["skipped"]],
            [{"renderer": n, "reason": "delivery unconfirmed"} for r in receipts for n in r["failures"]],
        )

    plugin = ToolProcess("emotion", root, partial(register_service_native_tools, send=send))
    plugin.peers.required.add(TOPIC)
    return plugin


if __name__ == "__main__":
    build(Path(os.environ["PAL_PLUGIN_STATE"])).run()
