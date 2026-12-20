"""One attempt of a native role, from the Manager's side.

Everything an attempt needs before its resident can be launched, made in one
place and owned by one object: the role's root, built by the Manager; the
model entry the role's traffic goes through; the launch line under the OS
sandbox; and the driver that talks to the resident once it is up. The process
itself is not started here. The Manager starts it the way it starts any
worker, and this object is how the attempt is then driven and put away.
"""
from __future__ import annotations

from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from pathlib import Path

from pal.bunshin.ipc import MODEL_POLICY_ORIGIN_ENV, ROLE_GATEWAY_TOKEN_ENV
from pal.bunshin.native_role import NativeRoleDriver, RoleChannel, RoleIdentity, role_command
from pal.bunshin.native_tools import write_role_pack
from pal.bunshin.prompt_adapter import render_bunshin_task_prompt
from pal.bunshin.skill_context import unique_skill_injections
from pal.bunshin.role_model_front import ModelFront
from pal.bunshin.role_root import RoleModel, RoleRoot, build_role_root
from pal.bunshin.sandbox import NativeRoleSandbox, build_sandboxed_runner_invocation
from pal.foundation.persistence import utc_now
from pal.foundation.sidecar import python_subprocess_env
from pal.llm.cache_capabilities import public_policy_origin
from pal.shared import BunshinInvocationPack


def invocation_text(pack: BunshinInvocationPack) -> str:
    """Submit the plugin's existing assignment and scoped reference projections."""
    # The socket opens a user turn. Keep approved startup material at that
    # authority and out of the frozen model prefix, as in the prompt adapter.
    manual = unique_skill_injections((pack.metadata or {}).get("initial_skill_injections") or ())
    return "\n\n".join([*(item["user_context"] for item in manual), render_bunshin_task_prompt(pack)])


@dataclass(frozen=True)
class NativeRoleAttempt:
    """A native role's attempt, ready to be launched: what it was given, and how it is driven."""

    root: RoleRoot
    entry: ModelFront
    driver: NativeRoleDriver
    argv: tuple[str, ...]
    env: Mapping[str, str]
    request_id: str

    @classmethod
    def start(
        cls,
        *,
        runtime_root: Path,
        invocation_id: str,
        run_id: str,
        pack: BunshinInvocationPack,
        model: RoleModel,
        native_binary: Path,
        manager_database: Path,
        python: Path,
        language_paths: tuple[Path, ...],
        tool_providers: Sequence[str] = (),
        role_gateway_token: str = "",
        role_skills: list[list[str]] | None = None,
    ) -> NativeRoleAttempt:
        """Make the attempt's root, start its model entry, and compose its launch line.

        ``pack`` is the attempt's pack as the pipeline bound it: its sandbox
        metadata makes the launch line, and its binding names the events.
        """
        root = build_role_root(
            runtime_root, invocation_id, model, native_binary=native_binary, manager_database=manager_database, tool_providers=tool_providers,
            role_skills=role_skills,
        )
        write_role_pack(root.path, pack, manager_runtime_root=runtime_root)
        entry = ModelFront(model.upstream, socket_path=root.entry_socket)
        entry.start()
        try:
            command = role_command(native_binary, root.path, python=python, language_paths=language_paths, socket_path=root.channel_socket)
            attempt_env = {**python_subprocess_env(), **root.environment(entry.token)}
            attempt_env.pop(MODEL_POLICY_ORIGIN_ENV, None)
            if origin := public_policy_origin(model.endpoint.base_url):
                attempt_env[MODEL_POLICY_ORIGIN_ENV] = origin
            if str(role_gateway_token or "").strip():
                attempt_env[ROLE_GATEWAY_TOKEN_ENV] = str(role_gateway_token).strip()
            argv, env = build_sandboxed_runner_invocation(
                runtime_root=Path(runtime_root), pack=pack, argv=list(command.argv),
                env=attempt_env,
                role_runtime=False,
                native_role=NativeRoleSandbox(root=root.path, binary=native_binary, python=python, language_paths=language_paths),
            )
        except BaseException:
            entry.close()
            raise
        # The binding the worker's own reporter puts on its events.
        binding = dict(dict(pack.metadata or {}).get("bunshin") or {})
        identity = RoleIdentity(
            bunshin_id=invocation_id, run_id=run_id, invocation_id=str(pack.invocation_id),
            workflow_id=str(binding.get("workflow_id") or ""), bunshin_profile=str(pack.bunshin_profile),
        )
        return cls(
            root=root, entry=entry, driver=NativeRoleDriver(RoleChannel(root.channel_socket), identity), argv=tuple(argv), env=env,
            request_id=f"{invocation_id}-{utc_now()}",
        )

    def close(self) -> None:
        """Stop the model entry.

        The resident is not stopped here: it leaves by the driver's own close,
        or by the process owner that started it.
        """
        self.entry.close()
