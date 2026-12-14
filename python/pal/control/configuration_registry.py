"""Typed passive configuration publication; callback execution stays outside."""
from __future__ import annotations

from collections.abc import Iterator, Mapping
from typing import cast

from pal.control.configuration_contracts import ConfigurationOperation, ConfigurationPublication
from pal.shared.ports import PortRegistry


class ConfigurationRoster(Mapping[str, ConfigurationOperation]):
    """A separate roster namespace for human configuration operations.

    The module lifecycle already serializes publication and withdrawal.
    The selected PortRegistry owns membership and exact payload identity;
    no second operation-name dictionary is kept here.
    """

    def __init__(self, owner: PortRegistry | None = None) -> None:
        self._owner = owner if owner is not None else PortRegistry()

    def publish(self, publication: ConfigurationPublication) -> None:
        # Reuse the port owner's existing serialized binding boundary, and
        # preserve the configuration-specific collision diagnostic.
        collision = self._owner.publish_if_absent(dict(publication.bindings))
        if collision is not None:
            raise ValueError(f"configuration operation already registered: {collision}")

    def withdraw(self, publication: ConfigurationPublication) -> None:
        # Same tuple identity, not reconstructed owner/callback equality.
        self._owner.withdraw(dict(publication.bindings))

    def __getitem__(self, name: str) -> ConfigurationOperation:
        return cast(ConfigurationOperation, self._owner[name])

    def __iter__(self) -> Iterator[str]:
        return iter(self._owner)

    def __len__(self) -> int:
        return len(self._owner)
