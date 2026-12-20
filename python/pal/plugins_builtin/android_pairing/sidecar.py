"""Private android_pairing attachment. All capabilities share this process."""
import os
import json
from functools import partial
from pathlib import Path

from pal.plugins.tool_sidecar import ToolProcess
from pal.plugins_builtin.android_pairing.native_tools import register_service_native_tools


def build(root: Path) -> ToolProcess:
    async def pairing():
        return json.loads(await plugin.peers.call("android.pairing.v1", b"open"))

    plugin = ToolProcess("android_pairing", root, partial(register_service_native_tools, pairing=pairing))
    plugin.peers.required.add("android.pairing.v1")
    return plugin


if __name__ == "__main__":
    build(Path(os.environ["PAL_PLUGIN_STATE"])).run()
