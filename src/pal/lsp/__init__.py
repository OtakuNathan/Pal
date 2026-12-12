from __future__ import annotations

from typing import TYPE_CHECKING

from pal.lsp.config import LspServerConfig, LspServerFileConfig, load_builtin_lsp_templates, load_lsp_server_file
from pal.lsp.plugin import build_lsp_plugin

if TYPE_CHECKING:
    from pal.lsp.connector import AsyncLspConnector, LspProtocolError
    from pal.lsp.manager import LspManager

__all__ = [
    "AsyncLspConnector",
    "LspManager",
    "LspProtocolError",
    "LspServerConfig",
    "LspServerFileConfig",
    "build_lsp_plugin",
    "load_builtin_lsp_templates",
    "load_lsp_server_file",
]


def __getattr__(name: str):
    """Keep the server implementation out of clients importing the RPC facade."""
    if name == "LspManager":
        from pal.lsp.manager import LspManager

        return LspManager
    if name in {"AsyncLspConnector", "LspProtocolError"}:
        from pal.lsp.connector import AsyncLspConnector, LspProtocolError

        return AsyncLspConnector if name == "AsyncLspConnector" else LspProtocolError
    raise AttributeError(name)
