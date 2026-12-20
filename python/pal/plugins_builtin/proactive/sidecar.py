"""Private proactive attachment. All capabilities share this process."""
import os
import json
from pathlib import Path

from pal.plugins.tool_sidecar import ToolProcess
from pal.plugins_builtin.proactive.native_tools import register_service_native_tools


class WorkflowClient:
    def __init__(self, link):
        self.link = link

    async def _call(self, method, value):
        data = json.dumps([method, value], allow_nan=False, ensure_ascii=False).encode()
        return json.loads(await self.link.call(data))

    async def start_scheduled_run(self, request):
        return await self._call("start", request)

    async def scheduled_run_status(self, workflow_id):
        return await self._call("status", workflow_id)


def build(root: Path) -> ToolProcess:
    plugin = ToolProcess("proactive", root, register_service_native_tools, destinations=("upsert_proactive_task", "set_proactive_destination"))

    async def schedule(peer, data):
        request = json.loads(data)
        if (not isinstance(request, dict) or set(request) != {"proactive_id", "goal", "method"}
                or not all(isinstance(value, str) and value.strip() for value in request.values())):
            raise ValueError("Invalid silent reminder")
        receipt = plugin.session.deadline_port[1].ensure_silent_once(**request)
        return json.dumps(receipt).encode()

    plugin.deadline_binding("workflows.scheduled.v1", WorkflowClient)
    plugin.peers.services["schedule.silent.v1"] = schedule
    return plugin


if __name__ == "__main__":
    build(Path(os.environ["PAL_PLUGIN_STATE"])).run()
