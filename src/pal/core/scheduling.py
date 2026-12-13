"""Turn kind shared by plugin notifications and control contracts."""

from enum import Enum


class ResidentTurnKind(str, Enum):
    CHAT = "chat"
    BACKGROUND = "background"
