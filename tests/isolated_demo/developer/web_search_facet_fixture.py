"""A tool provider module for tests: the real web search provider on a loopback search runtime.

Named in a runtime root's ``config/native_tool_providers.json`` in place of
the real module. Everything is the real module's, but a query goes to the
loopback server whose address ``PAL_WEB_SEARCH_FIXTURE_URL`` names, in the
DuckDuckGo JSON format the module's own runtime reads.
"""
from __future__ import annotations

from collections.abc import Callable
import os
from pathlib import Path
from typing import Any

from pal.execution.native_tool_facet import FacetApprovalPolicy, FacetToolDescriptor, FacetToolHandler, FacetToolSession
from pal.plugins_builtin.web_search import native_tools
from pal.web_search.service import DuckDuckGoSearchProvider


PAL_TOOL_FACET_API = 2

def register_native_tools(
    register: Callable[[FacetToolDescriptor, FacetToolHandler], None], runtime_root: Path,
    set_approval_policy: Callable[[FacetApprovalPolicy], None],
) -> FacetToolSession:
    base = os.environ["PAL_WEB_SEARCH_FIXTURE_URL"].rstrip("/")

    # The module's own runtime, told where to ask. It is a dataclass: the address is its field, not a class attribute.
    native_tools.provider_ports = lambda: {"duckduckgo_search": DuckDuckGoSearchProvider(base_url=base)}
    return native_tools.register_native_tools(register, runtime_root, set_approval_policy)
