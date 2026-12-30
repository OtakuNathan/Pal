"""Private skill attachment. All capabilities share this process."""
from functools import partial
import inspect
import json
import os
from pathlib import Path

from pal.plugins.tool_sidecar import ToolProcess
from pal.plugins_builtin.skill.native_tools import register_service_native_tools


def build(root: Path) -> ToolProcess:
    owners = []
    plugin = ToolProcess("skill", root, partial(register_service_native_tools, bind=owners.append),
                         destinations=("prepare_skill_candidate", "inspect_skill_state"))
    plugin.peers.required.add("workflows.background.v1")
    plugin.capabilities["reopen_card"] = "task_card_skill_list"
    plugin.event_port.started = lambda: owners[0].start(plugin.peers)

    async def inject(_peer: str, data: bytes) -> bytes:
        args = json.loads(data)
        if (not isinstance(args, dict) or set(args) != {"name"}
                or not isinstance(args["name"], str) or not args["name"].strip()):
            raise ValueError("Expected one skill name")
        result = plugin.bindings.tools["inject_skill"].handler(args, {})
        if inspect.isawaitable(result):
            result = await result
        if not result.ok or len(result.contexts) != 1 or result.delivery is not None:
            raise ValueError("Skill unavailable for injection")
        context = result.contexts[0]
        skill = context.metadata.get("skill_id")
        if not skill or context.semantic_kind != "runtime_context_skill" or not context.content:
            raise ValueError("Invalid Skill content")
        return json.dumps({"skill_id": skill, "user_context": context.content}, ensure_ascii=False).encode()

    async def role_view(_peer: str, data: bytes) -> bytes:
        from pal.skill.role_view import active_rows
        if data != b"{}":
            raise ValueError("Unexpected role view selection")
        return json.dumps({"rows": active_rows(root / "pal.sqlite3")}, ensure_ascii=False).encode()

    plugin.peers.services["skill.role_view.v1"] = role_view
    plugin.peers.services["skill.inject.v1"] = inject
    return plugin


if __name__ == "__main__":
    build(Path(os.environ["PAL_PLUGIN_STATE"])).run()
