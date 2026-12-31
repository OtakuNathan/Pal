"""Shared admission rules for the inline facade and the isolated observer."""
import json
from pathlib import Path
from typing import Any

_CONTRACT = json.loads(Path(__file__).with_name("observer_v1.json").read_text(encoding="utf-8"))
_RENDERER = _CONTRACT["renderer"]


def observer_ports(record: dict[str, Any]) -> list[str]:
    """Read the SDK contract before importing any plugin code."""
    if "device" in record and record["device"] != {"interfaces": [_CONTRACT["interface"]]}:
        raise ValueError("unsupported observer interface")
    ports = record.get("requires_ports", [])
    dependencies = record.get("requires_plugins", [])
    if not isinstance(dependencies, list) or not all(isinstance(dep, str) for dep in dependencies):
        raise ValueError("invalid observer dependencies")
    if ports == []:
        return []
    if ports != [_RENDERER["port"]] or dependencies.count(_RENDERER["provider"]) != 1:
        raise ValueError("unsupported observer port or missing renderer provider")
    return list(ports)
