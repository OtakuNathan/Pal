"""Assignment-scoped tool adapter. The whole process stays in the role sandbox."""
import os
import json
import sysconfig
from pathlib import Path

from pal.execution.native_tool_facet import FacetToolSession
from pal.plugins.tool_sidecar import ToolProcess


def register(add, root, policy):
    names = json.loads(os.environ["PAL_ROLE_SERVICES"])
    if names != ["skill"] and (
        os.environ.get("PAL_BUNSHIN_SANDBOXED") != "1" or not (root / "role_pack.json").is_file()
    ):
        raise ValueError("Role tools require the assignment sandbox")
    if "workspace" in names:
        if "PAL_BWRAP_COMPANION_FD" in os.environ:
            os.set_inheritable(int(os.environ["PAL_BWRAP_COMPANION_FD"]), False)
        # The read-only Git shim uses the system interpreter. Project only
        # the SDK root chosen by the Hub and the bound venv's dependencies.
        paths = [os.environ["PYTHONPATH"], sysconfig.get_path("purelib"), sysconfig.get_path("platlib")]
        os.environ["PYTHONPATH"] = os.pathsep.join(dict.fromkeys(paths))
    sessions = []
    records = {}
    guides = []

    def close():
        for item in reversed(sessions):
            if item.close:
                item.close()

    try:
        for name in names:
            if name == "workflow":
                from pal.bunshin.native_tools import register_native_tools
            elif name == "workspace":
                from pal.execution.native_tools import register_native_tools
            elif name == "skill":
                from pal.plugins_builtin.skill.native_tools import register_native_tools
            else:
                raise ValueError("Unknown assignment service")
            item = register_native_tools(add, root, policy)
            sessions.append(item)
            records.update(item.search_records)
            guides.extend(item.developer_guides)
        return FacetToolSession(close=close, search_records=records, developer_guides=tuple(guides))
    except BaseException:
        close()
        raise


if __name__ == "__main__":
    ToolProcess("role", Path(os.environ["PAL_PLUGIN_STATE"]), register).run()
