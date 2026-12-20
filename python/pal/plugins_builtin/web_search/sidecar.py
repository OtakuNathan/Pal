"""Private web_search attachment. All capabilities share this process."""
import inspect
import json
import os
from pathlib import Path

from pal.plugins.tool_sidecar import ToolProcess
from pal.plugins_builtin.web_search.native_tools import register_native_tools


def build(root: Path) -> ToolProcess:
    plugin = ToolProcess("web_search", root, register_native_tools)

    async def search(_peer: str, data: bytes) -> bytes:
        args = json.loads(data)
        if not isinstance(args, dict):
            raise ValueError("Expected Web Search arguments")
        # Use the same typed binding as search_web. Credentials never leave
        # this process and the Manager cannot select arbitrary operations.
        result = plugin.bindings.tools["search_web"].handler(args, {})
        if inspect.isawaitable(result):
            result = await result
        if result.delivery is not None or result.captures:
            raise ValueError("Unexpected Search side effects")
        return json.dumps({"status": result.status, "llm_text": result.content, "text": result.content,
                           "structured": result.structured or {}}, allow_nan=False, ensure_ascii=False).encode()

    plugin.peers.services["web.search.v1"] = search
    return plugin


if __name__ == "__main__":
    build(Path(os.environ["PAL_PLUGIN_STATE"])).run()
