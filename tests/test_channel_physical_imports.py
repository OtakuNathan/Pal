"""Physical channel adapters must load without composing a second runtime."""
from pathlib import Path
import subprocess
import sys


def test_physical_import_and_legacy_public_exports() -> None:
    subprocess.run(
        [sys.executable, "-I", "-c", """
import sys
from typing import get_type_hints
sys.path.insert(0, sys.argv[1])
import pal.channel as channel
from pal.channel.native_endpoint_adapter import NativeEndpointAdapter
from pal.channel import ChannelEndpointQueueBase
from pal.shared.agent_io import ChannelStreamUpdate

call_type = get_type_hints(ChannelStreamUpdate)["tool_call"]
for module in ("pal.channel.runtime", "pal.channel.provider_manager",
               "pal.channel.capabilities", "pal.llm.ir", "pal.execution.tool_facade",
               "pydantic_core", "jsonschema"):
    assert module not in sys.modules, module

from pal.shared.tool_protocol import ToolCallIR
assert call_type == ToolCallIR | None
from pal.channel import runtime, capabilities, provider_manager, source
for module in (runtime, capabilities, provider_manager, source):
    for name in channel.__all__:
        if name in vars(module):
            assert getattr(channel, name) is vars(module)[name], name
""", str(Path(__file__).resolve().parents[1] / "python")],
        check=True,
    )
