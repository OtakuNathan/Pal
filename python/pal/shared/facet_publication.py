from abc import ABC, abstractmethod
from dataclasses import dataclass


@dataclass(frozen=True, eq=False)
class FacetPublication:
    """A reload-independent value owned by one service registration."""
    topic: str
    payload: str


class FacetService(FacetPublication, ABC):
    """A typed receiver published by a process, separate from immutable values."""

    @abstractmethod
    async def serve(self, peer: str, payload: bytes) -> bytes: ...
