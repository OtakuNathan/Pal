"""One Bunshin attachment owns its Manager, scheduled API and event stream."""
import asyncio
import json
import socket
import os
from pathlib import Path
import sys

from pal.bunshin.ipc import BunshinManagerClient
from pal.plugins.tool_sidecar import ToolProcess, active_invocation, rpc
from pal.plugins_builtin.bunshin.native_tools import _mount_tools, register_owned_native_tools
from pal.plugins_builtin.bunshin.role_reads import ManagerReads, SERVICES


def capture(turn_id: str, requested: str = "") -> dict:
    request = active_invocation.get({})
    if request.get("turn") == turn_id and not requested and "destinations" not in request and "source_channel" in request:
        # Queries and workflow updates only read the actor's channel name.
        return {"channel_id": request["source_channel"]}
    if request.get("turn") != turn_id or "destinations" not in request:
        raise RuntimeError("turn delivery binding is unavailable")
    route, defaults = request["destinations"]
    if requested and requested != route[0]:
        route = next((r for r in defaults if r[0] == requested and r[3]), None)
        if route is None:
            raise ValueError("channel has no admitted default task destination")
    endpoint, channel, target, scope = route
    reply = json.loads(target)
    if not isinstance(reply, dict) or not reply:
        raise ValueError("turn reply target is unavailable")
    return {"channel_id": endpoint, "channel_kind": channel, "reply_target": reply, "control_scope_key": scope}


class Workflows(ToolProcess):
    reads: ManagerReads | None = None

    async def call(self, data, handler):
        # Manager can request a service while handling a synchronous command.
        # The SDK loop must remain available to serve the reverse RPC.
        async def worker(arguments, context):
            value = await asyncio.to_thread(handler, arguments, context)
            return await value if asyncio.iscoroutine(value) else value
        return await super().call(data, worker)

    async def close(self):
        if self.reads is not None:
            await self.reads.close()
        await super().close()

    async def probe_idle(self) -> bool:
        if not self.idle() or (self.reads and self.reads.pending):
            return False
        health = await BunshinManagerClient(self.root, request_timeout_seconds=1).request("health")
        return (health.get("ok") is True and health.get("shutdown_requested") is False
                and all(health.get(key) == 0 for key in (
                    "active_count", "background_count", "materialized_role_count", "inherited_role_count",
                )))

    async def operate(self, method: int, body: bytes) -> bytes | None:
        if method == rpc.Review:
            from pal.bunshin.native_memory_source_facade import review_source_facet
            return json.dumps(review_source_facet(str(self.root), body.decode())).encode()
        result = await super().operate(method, body)
        if method == rpc.Configure and result is not None and self.reads is not None:
            await self.reads.start(json.loads(body).get("authorized_services", ()))
        return result


def build(root: Path, *, describe: bool = False) -> ToolProcess:
    parent, manager = socket.socketpair()

    def register(add, state, policy):
        if describe:
            return _mount_tools(add, state, BunshinManagerClient(state), capture)
        from pal.foundation import PalV2Database
        from pal.skill.models import SkillModel
        from pal.bunshin.role_root import accept_model_catalogue
        from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
        db = PalV2Database(db_path=state / "pal.sqlite3")
        try:
            db.initialize((LLMEndpointModel, PalRuntimeSettingModel, SkillModel))
        finally:
            db.close()
        accept_model_catalogue(state)
        return register_owned_native_tools(add, state, policy, capture, role_reads_fd=manager.fileno())

    try:
        with manager:
            attachment = Workflows(
                "bunshin", root, register, continuous=True,
                destinations=("start_bunshin_workflow", "rebind_bunshin_task_delivery"),
            )
    except BaseException:
        parent.close()
        raise
    if describe:
        parent.close()
    else:
        attachment.reads = ManagerReads(parent, attachment.peers)
    attachment.peers.required.update(SERVICES.values())
    attachment.capabilities["post_events"] = "notice.v1"

    async def scheduled(_peer, body):
        action, value = json.loads(body)
        workflows = attachment.session.deadline_port[1]
        if action == "start" and type(value) is dict:
            result = await workflows.start_scheduled_run(value)
        elif action == "status" and type(value) is str and value:
            result = await workflows.scheduled_run_status(value)
        else:
            raise ValueError("Invalid scheduled operation")
        return json.dumps(result, allow_nan=False, ensure_ascii=False).encode()

    async def background(peer, body):
        if peer != "skill":
            raise ValueError("Unauthorized review source")
        action, data = json.loads(body)
        if action == "status" and isinstance(data, str):
            data = {"id": data}
        elif action != "start" or set(data) != {"id", "body", "intent"}:
            raise ValueError("Invalid review request")
        result = await attachment.session.deadline_port[1].background_review(data)
        return json.dumps(result, ensure_ascii=False, allow_nan=False).encode()

    attachment.peers.services["workflows.background.v1"] = background
    attachment.peers.services["workflows.scheduled.v1"] = scheduled
    return attachment


if __name__ == "__main__":
    build(Path(os.environ["PAL_PLUGIN_STATE"]), describe="--describe" in sys.argv).run()
