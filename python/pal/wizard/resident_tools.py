"""First-run tool selection. Existing provider manifests belong to the operator."""
from dataclasses import dataclass
import os
from pathlib import Path


def new_resident_root(root: Path) -> bool:
    if "PAL_BUNSHIN_ROLE_ASSIGNMENT_TOKEN" in os.environ:
        return False
    return not root.exists() or not any(
        item.name in {"role_pack.json", "memory"} or item.name.endswith(".sqlite3")
        for item in root.iterdir()
    )


def can_select_tools(root: Path) -> bool:
    return new_resident_root(root) and not any(
        os.path.lexists(root / name) for name in ("config", "plugins", "sidecars")
    )


@dataclass(frozen=True)
class ResidentTools:
    local_execution: bool = False
    memory_writes: bool = False

    def modules(self) -> tuple[str, ...]:
        modules = []
        if self.local_execution:
            modules.append("pal.execution.native_tools")
        if self.memory_writes:
            modules.append("pal.plugins_builtin.memory.native_mutations")
        return tuple(modules)
