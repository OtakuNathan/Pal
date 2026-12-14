from dataclasses import dataclass


@dataclass(frozen=True, eq=False)
class FacetPublication:
    """A reload-independent value owned by one service registration."""
    topic: str
    payload: str
