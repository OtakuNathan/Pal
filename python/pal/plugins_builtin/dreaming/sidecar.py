"""Private dreaming attachment. All capabilities share this process."""
import os
from pathlib import Path

from pal.plugins_builtin.dreaming.reminders import ReminderClient
from pal.plugins.tool_sidecar import ToolProcess
from pal.plugins_builtin.dreaming.native_tools import register_service_native_tools


def build(root: Path) -> ToolProcess:
    plugin = ToolProcess("dreaming", root, register_service_native_tools)
    plugin.deadline_binding("schedule.silent.v1", ReminderClient)
    return plugin


if __name__ == "__main__":
    build(Path(os.environ["PAL_PLUGIN_STATE"])).run()
