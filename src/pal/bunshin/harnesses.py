from __future__ import annotations

import hashlib
import json
import os
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Mapping


HARNESS_PROTOCOL_VERSION = "bunshin_harness.v1"
PAL_HARNESS_ID = "pal"
NATIVE_ROLE_HARNESS_ID = "pal-native-role"
# Whether Bunshin roles are launched as `pal-native` child processes; off until the cutover's last step.
NATIVE_ROLES_ENV = "PAL_BUNSHIN_NATIVE_ROLES"
HARNESS_LAUNCH_PAL_SANDBOX = "pal_sandbox"
HARNESS_LAUNCH_HOST = "host"


def _stable_hash(value: Any) -> str:
    encoded = json.dumps(
        value,
        ensure_ascii=False,
        separators=(",", ":"),
        sort_keys=True,
    ).encode("utf-8")
    return hashlib.sha256(encoded).hexdigest()


@dataclass(frozen=True)
class BunshinHarnessSpec:
    harness_id: str
    protocol_version: str
    supported_roles: tuple[str, ...]
    priority: int
    launch_kind: str
    worker_argv: tuple[str, ...]
    config: Mapping[str, Any] = field(default_factory=dict)
    provider_generation: str = ""

    def __post_init__(self) -> None:
        harness_id = str(self.harness_id or "").strip()
        if not harness_id or any(
            character not in "abcdefghijklmnopqrstuvwxyz0123456789_-"
            for character in harness_id
        ):
            raise ValueError("harness_id must be a lowercase stable identifier")
        if self.protocol_version != HARNESS_PROTOCOL_VERSION:
            raise ValueError(
                f"unsupported harness protocol: {self.protocol_version}"
            )
        roles = tuple(
            sorted({str(role or "").strip() for role in self.supported_roles})
        )
        if not roles or any(
            role not in {"architect", "reviewer", "implementation", "verifier"}
            for role in roles
        ):
            raise ValueError("harness supported_roles are invalid")
        if self.launch_kind not in {
            HARNESS_LAUNCH_PAL_SANDBOX,
            HARNESS_LAUNCH_HOST,
        }:
            raise ValueError("harness launch_kind is invalid")
        argv = tuple(str(item or "").strip() for item in self.worker_argv)
        if not argv or any(not item for item in argv):
            raise ValueError("harness worker_argv must be non-empty")
        executable = Path(argv[0]).expanduser()
        if not executable.is_absolute():
            raise ValueError("harness worker executable must be absolute")
        if self.launch_kind == HARNESS_LAUNCH_HOST:
            if len(argv) < 2:
                raise ValueError("host harness requires an absolute worker path")
            worker = Path(argv[1]).expanduser()
            if not worker.is_absolute():
                raise ValueError("host harness worker path must be absolute")
        object.__setattr__(self, "harness_id", harness_id)
        object.__setattr__(self, "supported_roles", roles)
        object.__setattr__(self, "worker_argv", argv)
        object.__setattr__(self, "config", dict(self.config or {}))
        if not self.provider_generation:
            object.__setattr__(
                self,
                "provider_generation",
                _stable_hash(self._identity_payload()),
            )

    def _identity_payload(self) -> dict[str, Any]:
        return {
            "harness_id": self.harness_id,
            "protocol_version": self.protocol_version,
            "supported_roles": list(self.supported_roles),
            "priority": int(self.priority),
            "launch_kind": self.launch_kind,
            "worker_argv": list(self.worker_argv),
            "config": dict(self.config),
        }

    def supports(self, role: str) -> bool:
        return str(role or "").strip() in self.supported_roles

    def to_dict(self) -> dict[str, Any]:
        return {
            **self._identity_payload(),
            "provider_generation": self.provider_generation,
        }

    @classmethod
    def from_mapping(cls, value: Mapping[str, Any]) -> "BunshinHarnessSpec":
        payload = dict(value or {})
        return cls(
            harness_id=str(payload.get("harness_id") or ""),
            protocol_version=str(payload.get("protocol_version") or ""),
            supported_roles=tuple(
                str(item) for item in list(payload.get("supported_roles") or [])
            ),
            priority=int(payload.get("priority") or 0),
            launch_kind=str(payload.get("launch_kind") or ""),
            worker_argv=tuple(
                str(item) for item in list(payload.get("worker_argv") or [])
            ),
            config=dict(payload.get("config") or {}),
            provider_generation=str(
                payload.get("provider_generation") or ""
            ),
        )


@dataclass(frozen=True)
class BunshinHarnessRegistryGeneration:
    generation_hash: str
    specs: tuple[BunshinHarnessSpec, ...]

    def select(self, role: str) -> BunshinHarnessSpec:
        candidates = [spec for spec in self.specs if spec.supports(role)]
        if not candidates:
            raise LookupError(f"no Bunshin harness supports role {role}")
        return sorted(
            candidates,
            key=lambda spec: (-int(spec.priority), spec.harness_id),
        )[0]

    def to_dict(self) -> dict[str, Any]:
        return {
            "generation_hash": self.generation_hash,
            "specs": [spec.to_dict() for spec in self.specs],
        }


def pal_harness_spec() -> BunshinHarnessSpec:
    return BunshinHarnessSpec(
        harness_id=PAL_HARNESS_ID,
        protocol_version=HARNESS_PROTOCOL_VERSION,
        supported_roles=(
            "architect",
            "reviewer",
            "implementation",
            "verifier",
        ),
        priority=0,
        launch_kind=HARNESS_LAUNCH_PAL_SANDBOX,
        worker_argv=(
            str(Path(sys.executable).resolve()),
            "-m",
            "pal.bunshin.worker_main",
        ),
        config={},
    )


def native_role_harness_spec() -> BunshinHarnessSpec:
    """The harness of a role that is a `pal-native` child process on a root the Manager built.

    The executable is the one installed with the CLI. Its launch line is made
    per attempt (`NativeRoleAttempt`); what the spec carries for every attempt
    is the tool providers a role mounts. It outranks the Python worker's
    harness, so a generation holding both launches a role natively.
    """
    from pal.native_launch import installed_executable

    return BunshinHarnessSpec(
        harness_id=NATIVE_ROLE_HARNESS_ID,
        protocol_version=HARNESS_PROTOCOL_VERSION,
        supported_roles=(
            "architect",
            "reviewer",
            "implementation",
            "verifier",
        ),
        priority=10,
        launch_kind=HARNESS_LAUNCH_PAL_SANDBOX,
        worker_argv=(str(installed_executable()), "dialogue-configured-socket"),
        config={
            "tool_providers": [
                "pal.execution.native_tools",
                "pal.plugins_builtin.skill.native_tools",
                "pal.bunshin.native_tools",
            ]
        },
    )


def single_harness_generation(spec: BunshinHarnessSpec) -> BunshinHarnessRegistryGeneration:
    return BunshinHarnessRegistryGeneration(_stable_hash([spec.to_dict()]), (spec,))


def native_roles_enabled() -> bool:
    """Whether the built-in generation launches roles as `pal-native` child processes.

    Read from one variable, each time a generation is made. Off until the
    native resident cutover's last step switches it on.
    """
    return os.environ.get(NATIVE_ROLES_ENV, "").strip() == "1"


def builtin_harness_generation(*, native_roles: bool | None = None) -> BunshinHarnessRegistryGeneration:
    """The harnesses this installation launches roles with.

    The Python worker's; and beside it, outranking it, the native role's when
    ``native_roles`` is on, by the argument, else by the environment.
    """
    if native_roles is None:
        native_roles = native_roles_enabled()
    specs = (pal_harness_spec(), native_role_harness_spec()) if native_roles else (pal_harness_spec(),)
    return BunshinHarnessRegistryGeneration(_stable_hash([spec.to_dict() for spec in specs]), specs)
