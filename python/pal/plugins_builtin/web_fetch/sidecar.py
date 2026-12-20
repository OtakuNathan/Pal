"""Private web_fetch attachment. All capabilities share this process."""
import os
from pathlib import Path

from pal.plugins.image_peer import IMAGE_SERVICE, ImagePeer
from pal.plugins.tool_sidecar import ToolProcess
from pal.plugins_builtin.web_fetch.native_tools import register_service_native_tools


class BrowserProcess(ToolProcess):
    async def call(self, data, handler):
        alias, bind = self.session.artifact_consumer
        if data["alias"] == alias:
            try:
                client = await self.peers.acquire(IMAGE_SERVICE)
            except LookupError:
                # Preserve the saved-only screenshot receipt when detached.
                pass
            else:
                port = ImagePeer(client, data["turn"]).port()
                handler = bind(port, self.bindings.tools[alias].descriptor)
        return await super().call(data, handler)


def build(root: Path) -> ToolProcess:
    service = BrowserProcess("web_fetch", root, register_service_native_tools, continuous=True)
    service.peers.required.add(IMAGE_SERVICE)
    return service


if __name__ == "__main__":
    build(Path(os.environ["PAL_PLUGIN_STATE"])).run()
