"""Load the WebSocket bridge exclusively from its external provider source."""

from __future__ import annotations

import sys
from pathlib import Path


_WORKSPACE = Path(__file__).resolve().parents[2]
_SRC = _WORKSPACE / "python"
_PROVIDERS = _WORKSPACE / "providers"

if str(_SRC) not in sys.path:
    sys.path.insert(0, str(_SRC))
# Resolve only the bridge here. Leaving providers/ ahead of site-packages
# shadows python-telegram-bot with the local Telegram provider during CI.
sys.path.insert(0, str(_PROVIDERS))
try:
    import websocket_bridge
    assert Path(websocket_bridge.__file__).resolve().parent == _PROVIDERS / "websocket_bridge"
finally:
    sys.path.remove(str(_PROVIDERS))
