"""Private lsp attachment. All capabilities share this process."""
import os
from pathlib import Path

from pal.plugins.tool_sidecar import ToolProcess
from pal.plugins_builtin.lsp.native_tools import register_service_native_tools


def build(root: Path) -> ToolProcess:
    return ToolProcess("lsp", root, register_service_native_tools, continuous=True)


if __name__ == "__main__":
    build(Path(os.environ["PAL_PLUGIN_STATE"])).run()
