"""Private mcp attachment. All capabilities share this process."""
import os
import json
from functools import partial
from pathlib import Path

from pal.plugins.tool_sidecar import ToolProcess
from pal.plugins_builtin.mcp.native_tools import register_service_native_tools


def build(root: Path) -> ToolProcess:
    async def read(reference: str, representation: str, turn: str):
        client = service.peers.client("artifact.read.v1")
        payload = json.dumps([reference, representation, turn]).encode()
        return (await client.call(payload)).decode()
    service = ToolProcess("mcp", root, partial(register_service_native_tools, reader=read), continuous=True)
    service.peers.required.add("artifact.read.v1")
    return service


if __name__ == "__main__":
    build(Path(os.environ["PAL_PLUGIN_STATE"])).run()
