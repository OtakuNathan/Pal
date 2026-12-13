from __future__ import annotations

from pal.shared.tool_protocol import ToolCallIR, new_tool_call

import asyncio
import io
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import msgpack

from pal.core.module_registry import ModuleRegistry
from pal.core.runtime_state import RuntimeSnapshotCoordinator
from pal.execution.git_tool import classify_git_command
from pal.foundation.bwrap_permissions import ReadOnlyBind
from pal.bunshin.permissions import mount_role_runtime_dependencies
from pal.lsp.ipc import LspManagerClient
from pal.shared import ToolExecutionResult
from pal.memory import MemoryService
from pal.bunshin.manager import BunshinManager
from pal.bunshin.ipc import (
    BUNSHIN_RUNTIME_DB_PATH_ENV,
    ROLE_GATEWAY_TOKEN_ENV,
    BunshinRoleGatewayClient,
)
from tests.legacy_role_transport import ManagerProxyTransport
from pal.bunshin.prompt_adapter import render_bunshin_task_prompt
from pal.bunshin.git_shim import GIT_TRAP_EXIT_CODE, _RoleGatewayClient, main as git_shim_main
from pal.bunshin.user_interaction import BunshinUserInteractionPort
from pal.bunshin.sandbox import (
    PAL_BUNSHIN_RUNTIME_ROOT_ENV,
    build_sandboxed_runner_invocation,
    ensure_sandbox_files,
    bunshin_sandbox_scratch_dir,
    scrub_bunshin_sandbox_env,
    with_bunshin_sandbox_metadata,
)
from pal.execution.tool_facade import EffectKind as ToolEffectKind
from pal.shared import RuntimeStatus, BunshinInvocationPack


def _git(cwd: Path, *args: str) -> subprocess.CompletedProcess[str]:
    result = subprocess.run(["git", *args], cwd=str(cwd), capture_output=True, text=True, timeout=30)
    if result.returncode != 0:
        raise AssertionError(result.stderr or result.stdout or f"git {' '.join(args)} failed")
    return result


def _prepare_role_endpoint(runtime_root: Path) -> Path:
    path = runtime_root / "data" / "bunshin-role" / "role.sock"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("test endpoint", encoding="utf-8")
    return path


class BunshinSandboxTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("bwrap"), "requires bubblewrap")
    def test_role_without_workspace_starts_in_tmp_without_mounting_host_cwd(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _prepare_role_endpoint(root)
            pack = BunshinInvocationPack(
                invocation_id="no-workspace",
                metadata={"sandbox": {
                    "enabled": True, "backend": "bwrap", "scratch_dir": str(root / "runs" / "no-workspace"),
                }},
            )
            argv, _ = build_sandboxed_runner_invocation(
                runtime_root=root, pack=pack, argv=["/bin/pwd"], env={"PATH": os.defpath},
            )
            self.assertEqual(argv[argv.index("--chdir") + 1], "/tmp")
            bind_sources = [Path(argv[i + 1]).resolve() for i, arg in enumerate(argv) if arg == "--bind"]
            self.assertNotIn(Path.cwd().resolve(), bind_sources)




    def test_question_waits_for_matching_user_response(self) -> None:
        async def scenario() -> None:
            events: list[dict[str, object]] = []
            responses: asyncio.Queue[dict[str, object]] = asyncio.Queue()
            requested = asyncio.Event()
            observed_timeouts: list[float | None] = []

            async def emit_event(kind: str, payload: dict[str, object]) -> None:
                events.append({"kind": kind, "payload": dict(payload)})
                if kind == "clarification_requested":
                    requested.set()

            async def read_response(timeout: float | None) -> dict[str, object]:
                observed_timeouts.append(timeout)
                return await responses.get()

            port = BunshinUserInteractionPort(
                emit_event=emit_event,
                read_response=read_response,
                run_id="run-question",
                bunshin_id="bunshin-question",
                invocation_id="inv-question",
                workflow_id="wf-question",
            )
            pending = asyncio.create_task(
                port.request_clarification(
                    {
                        "title": "Choose compatibility",
                        "questions": [
                            {
                                "id": "compatibility",
                                "question": "Which boundary is binding?",
                                "options": [
                                    {"label": "Preserve", "description": "Keep the API"},
                                    {"label": "Adapt", "description": "Add a facade"},
                                ],
                            }
                        ],
                    },
                )
            )
            await asyncio.wait_for(requested.wait(), timeout=1)
            await asyncio.sleep(0)
            self.assertFalse(pending.done())
            clarification = dict(events[0]["payload"])
            self.assertEqual(clarification["workflow_id"], "wf-question")
            self.assertNotIn("control_route", clarification)
            await responses.put(
                {
                    "type": "clarification",
                    "clarification": {
                        "clarification_id": clarification["clarification_id"],
                        "answers": [
                            {"question_id": "compatibility", "answer": "Preserve"}
                        ],
                    },
                }
            )

            response = await asyncio.wait_for(pending, timeout=1)

            self.assertEqual(response["answers"][0]["answer"], "Preserve")
            self.assertEqual(observed_timeouts, [None])
            self.assertEqual(
                [item["kind"] for item in events],
                ["clarification_requested", "clarification_received"],
            )

        asyncio.run(scenario())


    def test_sandboxed_broker_requires_assignment_gateway_token(self) -> None:
        runtime = ManagerProxyTransport(
            Path("/tmp/pal-bunshin-broker-token"),
            run_id="run-token",
        )
        with patch.dict(
            os.environ,
            {
                "PAL_BUNSHIN_SANDBOXED": "1",
                ROLE_GATEWAY_TOKEN_ENV: "",
            },
        ):
            with self.assertRaisesRegex(RuntimeError, "assignment-scoped"):
                _ = runtime._client

    def test_sandboxed_broker_uses_assignment_role_gateway_token(self) -> None:
        runtime = ManagerProxyTransport(
            Path("/tmp/pal-bunshin-broker-token"),
            run_id="run-token",
        )
        with patch.dict(
            os.environ,
            {
                "PAL_BUNSHIN_SANDBOXED": "1",
                ROLE_GATEWAY_TOKEN_ENV: "assignment-only",
            },
        ):
            client = runtime._client

        self.assertIsInstance(client, BunshinRoleGatewayClient)
        self.assertEqual(client.access_token, "assignment-only")

    def test_sandboxed_lsp_client_requires_unix_transport(self) -> None:
        with patch.dict(
            os.environ,
            {"PAL_BUNSHIN_SANDBOXED": "1"},
            clear=False,
        ):
            client = LspManagerClient(Path("/tmp/pal-bunshin-lsp-uds"))

        self.assertTrue(client._client.unix_only)

    @unittest.skipUnless(shutil.which("bwrap"), "requires bubblewrap")
    def test_host_runtime_dependency_reaches_worker_read_only(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pal-dependency-") as tmp:
            root = Path(tmp)
            _prepare_role_endpoint(root)
            source = root / "host-files"
            source.mkdir()
            (source / "message").write_text("host-owned")
            target = root / "data" / "extra"
            pack = BunshinInvocationPack(
                invocation_id="extra-mount",
                metadata={"sandbox": {
                    "enabled": True, "backend": "bwrap", "scratch_dir": str(root / "scratch"),
                }, "runtime_mounts": [{"source": str(source), "target": str(root / "data" / "untrusted")}]},
            )
            command = """
from pathlib import Path
import errno
import sys

target = Path(sys.argv[1])
assert (target / "message").read_text() == "host-owned"
assert not target.with_name("untrusted").exists()
try:
    (target / "message").write_text("changed")
except OSError as exc:
    assert exc.errno == errno.EROFS
else:
    raise AssertionError("the worker could write a read-only dependency")
"""
            argv, env = build_sandboxed_runner_invocation(
                runtime_root=root, pack=pack,
                argv=[str(Path(sys.executable).resolve(strict=True)), "-c", command, str(target)],
                runtime_mounts=(ReadOnlyBind(source, target),
                                ReadOnlyBind(root / "absent", target.with_name("optional"), required=False)),
            )
            process = subprocess.run(argv, env=env, capture_output=True, text=True, timeout=30)
            self.assertEqual(process.returncode, 0, process.stderr)

    def test_runtime_dependency_rejects_overlapping_mounts(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pal-dependency-") as tmp:
            root = Path(tmp)
            source = root / "file"
            source.touch()
            protected = root / "data" / "workspace"
            args = ["bwrap", "--bind", str(protected), str(protected)]
            for target in (protected, protected / ".git", root / "data", root / "elsewhere"):
                with self.subTest(target=target), self.assertRaises(ValueError):
                    mount_role_runtime_dependencies(args, root, root / "scratch", (ReadOnlyBind(source, target),))
            target = root / "data" / "extra"
            with self.assertRaisesRegex(ValueError, "overlaps an existing mount"):
                mount_role_runtime_dependencies(
                    args, root, root / "scratch", (ReadOnlyBind(source, target), ReadOnlyBind(source, target / "file")),
                )






    def test_sandbox_metadata_defaults_to_bubblewrap(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_meta_") as tmp:
            root = Path(tmp)
            repo = root / "repo"
            repo.mkdir()
            pack = BunshinInvocationPack(invocation_id="wo", goal="g", workspace={"repo_path": str(repo)})

            with (
                patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(root / "tmp_scratch")}),
                patch("pal.bunshin.sandbox.sandbox_supported_backend", return_value="bwrap"),
            ):
                updated = with_bunshin_sandbox_metadata(root, pack, run_id="run_1")

            sandbox = updated.metadata["sandbox"]
            self.assertTrue(sandbox["enabled"])
            self.assertEqual(sandbox["backend"], "bwrap")
            self.assertEqual(sandbox["workspace_path"], str(repo))
            self.assertEqual(sandbox["secret_policy"], "manager_llm_transport")
            self.assertEqual(sandbox["scratch_dir"], str(root / "tmp_scratch" / "run_1"))
            self.assertEqual(sandbox["network"], "isolated")
            self.assertNotIn("blacklist_commands", sandbox)

    def test_sandbox_metadata_rejects_unwired_backend(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_backend_") as tmp:
            pack = BunshinInvocationPack(
                invocation_id="wo",
                goal="g",
                metadata={"sandbox": {"backend": "docker"}},
            )

            with self.assertRaisesRegex(RuntimeError, "unsupported backend: docker"):
                with_bunshin_sandbox_metadata(Path(tmp), pack, run_id="run_backend")

    def test_all_bunshin_execution_fails_closed_without_supported_backend(self) -> None:
        pack = BunshinInvocationPack(invocation_id="no-sandbox", goal="inspect")

        with patch("pal.bunshin.sandbox.sandbox_supported_backend", return_value=""):
            with self.assertRaisesRegex(RuntimeError, "requires bubblewrap"):
                with_bunshin_sandbox_metadata(Path("/tmp"), pack, run_id="no-sandbox")

    def test_runner_invocation_rejects_missing_sandbox_metadata(self) -> None:
        pack = BunshinInvocationPack(invocation_id="missing-sandbox", goal="inspect")

        with self.assertRaisesRegex(RuntimeError, "missing its required OS sandbox"):
            build_sandboxed_runner_invocation(
                runtime_root=Path("/tmp"),
                pack=pack,
                argv=["python", "-c", "pass"],
            )

    def test_runner_invocation_fails_closed_without_unix_role_gateway(self) -> None:
        if not shutil.which("bwrap"):
            self.skipTest("bubblewrap is not available")
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_missing_uds_") as tmp:
            root = Path(tmp)
            repo = root / "repo"
            repo.mkdir()
            pack = BunshinInvocationPack(
                invocation_id="missing-uds",
                goal="inspect",
                workspace={"repo_path": str(repo)},
                metadata={
                    "sandbox": {
                        "enabled": True,
                        "backend": "bwrap",
                        "run_id": "missing-uds",
                    }
                },
            )

            with self.assertRaisesRegex(RuntimeError, "Unix role gateway"):
                build_sandboxed_runner_invocation(
                    runtime_root=root,
                    pack=pack,
                    argv=["python", "-c", "pass"],
                    env={"PATH": "/usr/bin:/bin"},
                )

    def test_sandbox_metadata_does_not_project_external_git_internals(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_gitmeta_") as tmp:
            root = Path(tmp)
            workspace = root / "repo"
            workspace.mkdir()
            with (
                patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(root / "scratch")}),
                patch("pal.bunshin.sandbox.sandbox_supported_backend", return_value="bwrap"),
            ):
                pack = with_bunshin_sandbox_metadata(
                    root / "runtime",
                    BunshinInvocationPack(
                        invocation_id="gitmeta",
                        goal="inspect",
                        workspace={"repo_path": str(workspace)},
                    ),
                    run_id="gitmeta",
                )

            self.assertNotIn("git_metadata_bind_paths", pack.metadata["sandbox"])

    def test_sandbox_env_scrubs_secret_like_values_and_enables_broker(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_env_") as tmp:
            with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(Path(tmp) / "tmp_scratch")}):
                env = scrub_bunshin_sandbox_env(
                    {
                        "PATH": "/usr/bin",
                        "OPENAI_API_KEY": "secret",
                        "NORMAL_VALUE": "kept",
                        "PAL_TOKEN": "secret",
                        ROLE_GATEWAY_TOKEN_ENV: "assignment-only",
                    },
                    runtime_root=Path(tmp),
                    run_id="run_env",
                )

            self.assertEqual(env["PATH"], "/usr/bin")
            self.assertEqual(env["NORMAL_VALUE"], "kept")
            self.assertNotIn("OPENAI_API_KEY", env)
            self.assertNotIn("PAL_TOKEN", env)
            self.assertNotIn("PAL_BUNSHIN_LLM_BROKER", env)
            self.assertEqual(env[ROLE_GATEWAY_TOKEN_ENV], "assignment-only")
            self.assertEqual(env["PAL_BUNSHIN_WEB_BROKER"], "1")
            self.assertEqual(env["PAL_DATABASE_READ_ONLY"], "1")
            self.assertEqual(env["PAL_BUNSHIN_SANDBOXED"], "1")
            self.assertEqual(env["HOME"], "/tmp/home")
            self.assertEqual(env["TMPDIR"], "/tmp")
            self.assertEqual(env["XDG_CACHE_HOME"], "/tmp/cache")
            self.assertEqual(env["PYTHONPYCACHEPREFIX"], "/tmp/pycache")

    def test_sandbox_env_never_exposes_a_file_mutation_retry_bypass(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_retry_env_") as tmp:
            retry_pack = BunshinInvocationPack(
                invocation_id="retry",
                metadata={
                    "agent_session": {
                        "continuation_input_path": str(Path(tmp) / "continuation.json")
                    }
                },
            )
            retry_env = scrub_bunshin_sandbox_env(
                {},
                runtime_root=Path(tmp),
                run_id="run_retry",
                pack=retry_pack,
            )
            fresh_env = scrub_bunshin_sandbox_env(
                {"PAL_BUNSHIN_CONTINUATION_RETRY": "1"},
                runtime_root=Path(tmp),
                run_id="run_fresh",
                pack=BunshinInvocationPack(invocation_id="fresh"),
            )

        self.assertNotIn("PAL_BUNSHIN_CONTINUATION_RETRY", retry_env)
        self.assertNotIn("PAL_BUNSHIN_CONTINUATION_RETRY", fresh_env)

    def test_sandbox_env_applies_workspace_execution_env(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_workspace_env_") as tmp:
            root = Path(tmp)
            repo = root / "repo"
            src = repo / "src"
            src.mkdir(parents=True)
            pack = BunshinInvocationPack(
                invocation_id="wo",
                goal="g",
                workspace={
                    "repo_path": str(repo),
                    "build_scratch_dir": str(root / "build-scratch"),
                    "review_scratch_dir": str(root / "review-scratch"),
                    "execution_env": {
                        "vars": {
                            "CMAKE_EXPORT_COMPILE_COMMANDS": "ON",
                            "PAL_TOKEN": "secret",
                        },
                        "path_prepend": {"PYTHONPATH": [str(src)]},
                    },
                },
            )

            with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(root / "tmp_scratch")}):
                env = scrub_bunshin_sandbox_env(
                    {"PATH": "/usr/bin", "PYTHONPATH": "/existing"},
                    runtime_root=root,
                    run_id="run_workspace_env",
                    pack=pack,
                )

            self.assertEqual(env["PYTHONPATH"].split(os.pathsep)[0], str(src))
            self.assertIn("/existing", env["PYTHONPATH"].split(os.pathsep))
            self.assertEqual(env["CMAKE_EXPORT_COMPILE_COMMANDS"], "ON")
            self.assertEqual(env["PAL_WORKSPACE_ROOT"], str(repo))
            self.assertEqual(env["PAL_BUILD_SCRATCH"], str(root / "build-scratch"))
            self.assertEqual(env["PAL_REVIEW_SCRATCH"], str(root / "review-scratch"))
            self.assertNotIn("PAL_TOKEN", env)
            self.assertIn("PYTHONUSERBASE", env)

    def test_sandbox_scratch_and_git_shims_are_created(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_wrappers_") as tmp:
            with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(Path(tmp) / "tmp_scratch")}):
                scratch, shim_dir = ensure_sandbox_files(
                    Path(tmp),
                    run_id="run_wrap",
                )

            self.assertTrue((scratch / "tmp").is_dir())
            self.assertTrue((scratch / "tmp" / "home").is_dir())
            self.assertTrue((scratch / "tmp" / "cache").is_dir())
            self.assertTrue((scratch / "tmp" / "pycache").is_dir())
            self.assertEqual(scratch, Path(tmp) / "tmp_scratch" / "run_wrap")
            self.assertEqual(shim_dir.name, "shim-bin")
            self.assertFalse((shim_dir / "rm").exists())
            self.assertFalse((shim_dir / "unlink").exists())
            git_wrapper = shim_dir / "git"
            self.assertTrue(os.access(git_wrapper, os.X_OK))
            wrapper_text = git_wrapper.read_text(encoding="utf-8")
            self.assertIn("/usr/bin/python3", wrapper_text)
            self.assertIn("git_shim.py", wrapper_text)
            self.assertNotIn("pal.bunshin.git_shim", wrapper_text)
            git_internal = shim_dir / "git-internal"
            self.assertTrue(os.access(git_internal, os.X_OK))
            self.assertIn("blocked internal Git entry point", git_internal.read_text(encoding="utf-8"))

    def test_git_shim_delegates_reads_and_rejects_every_other_classification(self) -> None:
        class Client:
            def __init__(self) -> None:
                self.calls: list[tuple[str, dict[str, str]]] = []

            def request_sync(self, method: str, params: dict[str, str]) -> dict[str, object]:
                self.calls.append((method, dict(params)))
                policy = classify_git_command(params.get("cmd"))
                if policy.operation_kind != "read":
                    raise RuntimeError(
                        "only classified read-only Git commands are allowed: "
                        + (policy.reason or "blocked")
                    )
                return {"returncode": 0, "stdout": " M src/router.py\n", "stderr": ""}

        client = Client()
        stdout = io.StringIO()
        with (
            patch.dict(os.environ, {PAL_BUNSHIN_RUNTIME_ROOT_ENV: "/runtime"}),
            patch("pal.bunshin.git_shim.role_gateway_client_from_env", return_value=client),
            patch("pal.bunshin.git_shim.os.getcwd", return_value="/repo"),
            patch("sys.stdout", stdout),
        ):
            returncode = git_shim_main(["status", "--short"])

        self.assertEqual(returncode, 0)
        self.assertEqual(stdout.getvalue(), " M src/router.py\n")
        self.assertEqual(
            client.calls,
            [("git_read", {"cmd": "status --short", "cwd": "/repo"})],
        )

        with (
            patch.dict(os.environ, {PAL_BUNSHIN_RUNTIME_ROOT_ENV: "/runtime"}),
            patch("pal.bunshin.git_shim.role_gateway_client_from_env", return_value=client),
            patch("pal.bunshin.git_shim.os.getcwd", return_value="/repo"),
            patch("sys.stdout", io.StringIO()),
        ):
            returncode = git_shim_main(["--no-pager", "-C", "nested", "diff", "--stat"])

        self.assertEqual(returncode, 0)
        self.assertEqual(
            client.calls[-1],
            ("git_read", {"cmd": "diff --stat", "cwd": "/repo/nested"}),
        )

        for command in (["restore", "--", "src/router.py"], ["commit", "-am", "x"], ["frobnicate"]):
            with (
                self.subTest(command=command),
                patch.dict(os.environ, {PAL_BUNSHIN_RUNTIME_ROOT_ENV: "/runtime"}),
                patch("pal.bunshin.git_shim.role_gateway_client_from_env", return_value=client),
                patch("sys.stderr", io.StringIO()) as stderr,
            ):
                returncode = git_shim_main(command)
                self.assertEqual(returncode, GIT_TRAP_EXIT_CODE)
                self.assertIn("only classified read-only", stderr.getvalue())
        with patch("sys.stderr", io.StringIO()) as stderr:
            self.assertEqual(git_shim_main(["-C"]), GIT_TRAP_EXIT_CODE)
            self.assertIn("requires a directory", stderr.getvalue())
        self.assertEqual(len(client.calls), 5)

    def test_lightweight_git_shim_uses_role_gateway_wire_protocol(self) -> None:
        client_socket, server_socket = socket.socketpair()
        observed: list[dict[str, object]] = []

        def serve() -> None:
            try:
                raw_size = server_socket.recv(4)
                size = int.from_bytes(raw_size, "big")
                raw_request = bytearray()
                while len(raw_request) < size:
                    raw_request.extend(server_socket.recv(size - len(raw_request)))
                request = msgpack.unpackb(bytes(raw_request), raw=False)
                observed.append(dict(request))
                response = msgpack.packb(
                    {
                        "type": "response",
                        "id": request["id"],
                        "ok": True,
                        "result": {"returncode": 0, "stdout": "main\n", "stderr": ""},
                    },
                    use_bin_type=True,
                )
                server_socket.sendall(len(response).to_bytes(4, "big") + response)
            finally:
                server_socket.close()

        thread = threading.Thread(target=serve)
        thread.start()
        try:
            with patch("pal.bunshin.git_shim._open_role_gateway", return_value=client_socket):
                result = _RoleGatewayClient(Path("/runtime"), "assignment-token").request_sync(
                    "git_read",
                    {"cmd": "status --short", "cwd": "/repo"},
                )
        finally:
            thread.join(timeout=2)

        self.assertEqual(result["stdout"], "main\n")
        self.assertEqual(observed[0]["method"], "git_read")
        params = dict(observed[0]["params"])
        self.assertEqual(params["cmd"], "status --short")
        self.assertEqual(params["cwd"], "/repo")
        self.assertEqual(params["access_token"], "assignment-token")


    def test_sandbox_projects_writable_temp_and_home_paths(self) -> None:
        if not shutil.which("bwrap"):
            self.skipTest("bubblewrap is not available")
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_temp_") as tmp:
            root = Path(tmp)
            repo = root / "repo"
            repo.mkdir()
            _prepare_role_endpoint(root)
            pack = BunshinInvocationPack(
                invocation_id="temp-paths",
                goal="probe sandbox temp paths",
                workspace={"repo_path": str(repo)},
                metadata={
                    "sandbox": {
                        "enabled": True,
                        "backend": "bwrap",
                        "run_id": "temp-paths",
                    }
                },
            )
            probe = (
                "set -eu; "
                'pwd -P; '
                'test \"$TMPDIR\" = /tmp; '
                'test \"$HOME\" = /tmp/home; '
                'test -d \"$HOME\"; '
                'test -d \"$XDG_CACHE_HOME\"; '
                'test -d \"$PYTHONPYCACHEPREFIX\"; '
                'made=\"$(mktemp -d)\"; '
                'case \"$made\" in /tmp/*) ;; *) exit 31 ;; esac; '
                'printf ok > \"$HOME/write-probe\"; '
                'printf \"%s\\n\" \"$made\"'
            )

            with patch.dict(
                os.environ,
                {"PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(root / "tmp_scratch")},
            ):
                argv, env = build_sandboxed_runner_invocation(
                    runtime_root=root,
                    pack=pack,
                    argv=["/bin/sh", "-lc", probe],
                    env={"PATH": "/usr/bin:/bin"},
                )
                result = subprocess.run(
                    argv,
                    env=env,
                    cwd=repo,
                    capture_output=True,
                    text=True,
                    timeout=20,
                )

            self.assertEqual(result.returncode, 0, result.stderr)
            output_lines = result.stdout.splitlines()
            self.assertEqual(output_lines[0], str(repo.resolve()))
            self.assertTrue(output_lines[1].startswith("/tmp/"))



    def test_role_worktree_allows_ordinary_shell_deletion(self) -> None:
        if not shutil.which("bwrap"):
            self.skipTest("bubblewrap is not available")
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_deny_bin_") as tmp:
            root = Path(tmp)
            repo = root / "repo"
            repo.mkdir()
            sentinel = repo / "keep.txt"
            sentinel.write_text("keep\n", encoding="utf-8")
            _prepare_role_endpoint(root)
            with patch.dict(
                os.environ,
                {"PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(root / "tmp_scratch")},
            ):
                pack = with_bunshin_sandbox_metadata(
                    root,
                    BunshinInvocationPack(
                        invocation_id="delete",
                        goal="verify worktree deletion",
                        workspace={"repo_path": str(repo)},
                    ),
                    run_id="delete",
                )
                argv, env = build_sandboxed_runner_invocation(
                    runtime_root=root,
                    pack=pack,
                    argv=["/bin/sh", "-c", "rm keep.txt"],
                    env={"PATH": "/usr/bin:/bin"},
                )
            result = subprocess.run(
                argv,
                env=env,
                cwd=repo,
                capture_output=True,
                text=True,
                timeout=20,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertFalse(sentinel.exists())

    def test_verifier_execution_discipline_without_references(self) -> None:
        # Prompt obligations do not depend on bubblewrap being usable.
        prompt = render_bunshin_task_prompt(BunshinInvocationPack(
            invocation_id="verifier_no_references",
            goal="verify the bound Candidate",
            workspace={"reference_paths": []},
            metadata={"bunshin": {"role": "verifier"}},
        ))
        self.assertIn("## Execution Discipline — High Priority", prompt)
        self.assertIn("Verification: follow the Role Contract completion rule", prompt)
        self.assertIn("ordinary file, shell, and LSP tools", prompt)
        self.assertIn("Required history precedes current-delta", prompt)
        self.assertIn("record structured defects with update_finding", prompt)
        self.assertIn("verification_report.yaml", prompt)
        self.assertIn("Preserve every phase in the bound playbook", prompt)
        self.assertNotIn("## Reference Access Efficiency", prompt)

    def test_reference_projection_uses_stable_read_only_sandbox_path(self) -> None:
        if not shutil.which("bwrap"):
            self.skipTest("bubblewrap is not available")
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_reference_") as tmp:
            root = Path(tmp)
            runtime_root = root / "runtime"
            repo = root / "repo"
            reference = root / "reference"
            repo.mkdir()
            reference.mkdir()
            _prepare_role_endpoint(runtime_root)
            (reference / "task.yaml").write_text("framepipe\n", encoding="utf-8")
            (reference / "manifest.json").write_text('{"version":1}\n', encoding="utf-8")
            (reference / "private.txt").write_text("not projected\n", encoding="utf-8")
            pack = BunshinInvocationPack(
                invocation_id="reference_projection",
                goal="inspect task",
                workspace={
                    "repo_path": str(repo),
                    "reference_paths": [
                        {
                            "name": "task",
                            "path": str(reference / "*.yaml"),
                            "truth_source": True,
                            "required": True,
                        },
                        {
                            "name": "architecture_index",
                            "path": str(reference / "manifest.json"),
                            "truth_source": True,
                            "required": True,
                        },
                    ],
                },
            )
            with patch.dict(
                os.environ,
                {"PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(root / "scratch")},
            ):
                pack = with_bunshin_sandbox_metadata(
                    runtime_root,
                    pack,
                    run_id="reference_projection",
                )
                argv, env = build_sandboxed_runner_invocation(
                    runtime_root=runtime_root,
                    pack=pack,
                    argv=[
                        "/bin/sh",
                        "-c",
                        "tree -a -L 3 --filelimit 200 --noreport /pal/references/task; "
                        "test -r /pal/references/task/task.yaml; "
                        "test -f /pal/references/architecture_index/manifest.json; "
                        "test ! -e /pal/references/task/private.txt; "
                        "if printf changed > /pal/references/task/task.yaml 2>/dev/null; then exit 31; fi; "
                        "if printf new > /pal/references/task/new.txt 2>/dev/null; then exit 32; fi",
                    ],
                    env={"PATH": "/usr/bin:/bin"},
                )

            projected = dict(pack.workspace["reference_paths"][0])
            self.assertEqual(projected["path"], "/pal/references/task")
            self.assertEqual(
                pack.workspace["reference_paths"][1]["path"],
                "/pal/references/architecture_index/manifest.json",
            )
            rebound = with_bunshin_sandbox_metadata(
                runtime_root,
                pack,
                run_id="reference_projection",
            )
            self.assertEqual(
                rebound.workspace["reference_paths"][0]["path"],
                "/pal/references/task",
            )
            self.assertEqual(
                rebound.metadata["sandbox"]["reference_binds"][0]["source_path"],
                str(reference),
            )
            prompt = render_bunshin_task_prompt(pack)
            self.assertIn("reference:task: read-only semantic input", prompt)
            self.assertIn("path=/pal/references/task", prompt)
            self.assertIn('read_file_args={"file_path":"/pal/references/architecture_index/manifest.json"}', prompt)
            self.assertIn("## Workspace Root", prompt)
            self.assertIn(f"Product workspace: `{repo}`", prompt)
            self.assertIn("`/pal` is only the projection root", prompt)
            self.assertIn("Never `cd /pal`", prompt)
            self.assertLess(
                prompt.index("## Execution Discipline — High Priority"),
                prompt.index("## Immutable Inputs"),
            )
            self.assertIn("Efficiency means eliminating duplicate work, never skipping decisive evidence", prompt)
            self.assertIn("Use the role playbook as the required checklist spine", prompt)
            self.assertIn("initialize the smallest task-specific checklist", prompt)
            self.assertIn(
                "do not replay an unchanged rejection",
                prompt,
            )
            self.assertIn(
                "retry=safe permits a bounded retry with the same arguments",
                prompt,
            )
            self.assertIn("## Reference Access Efficiency", prompt)
            self.assertIn("Investigate a reference path only when its type or relevance is unknown", prompt)
            self.assertIn("read it directly without another listing or search", prompt)
            self.assertIn("use that exact file path directly", prompt)
            self.assertNotIn("reference pack root is a directory", prompt)
            self.assertIn("Immutable inputs are lookup sources, not a mandatory reading checklist", prompt)
            self.assertNotIn("tree -a", prompt)
            self.assertNotIn("find ", prompt)

            writable_contract = root / "runtime" / "architect.yaml"
            architect_pack_value = pack.to_dict()
            architect_pack_value["workspace"] = {
                **dict(architect_pack_value.get("workspace") or {}),
                "architect_path": str(writable_contract),
            }
            architect_prompt = render_bunshin_task_prompt(
                BunshinInvocationPack.from_dict(architect_pack_value)
            )
            self.assertIn("## Writable Outputs", architect_prompt)
            self.assertIn(f"path={writable_contract}", architect_prompt)
            self.assertIn(
                'read_file_args={"file_path":'
                + f'"{writable_contract}"'
                + "}",
                architect_prompt,
            )
            self.assertIn(
                "do not guess, create, or search for another architect.yaml",
                architect_prompt,
            )

            implementation_prompt = render_bunshin_task_prompt(
                BunshinInvocationPack.from_dict(
                    {
                        **pack.to_dict(),
                        "metadata": {"bunshin": {"role": "implementation"}},
                    }
                )
            )
            self.assertIn("once the owned contract, edit path", implementation_prompt)
            self.assertIn("call submit_candidate immediately", implementation_prompt)

            result = subprocess.run(
                argv,
                env=env,
                cwd=repo,
                capture_output=True,
                text=True,
                timeout=20,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("task.yaml", result.stdout)
            self.assertNotIn("private.txt", result.stdout)
            self.assertEqual((reference / "task.yaml").read_text(encoding="utf-8"), "framepipe\n")
            self.assertFalse((reference / "new.txt").exists())

    def test_read_only_workspace_is_mounted_read_only(self) -> None:
        if not shutil.which("bwrap"):
            self.skipTest("bubblewrap is not available")
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_read_only_") as tmp:
            root = Path(tmp)
            repo = root / "repo"
            repo.mkdir()
            _prepare_role_endpoint(root)
            pack = BunshinInvocationPack(
                invocation_id="wo_read_only",
                goal="review",
                workspace={
                    "repo_path": str(repo),
                    "workspace_policy": {"mode": "read_only_repo"},
                },
                metadata={"sandbox": {"enabled": True, "backend": "bwrap", "run_id": "run_read_only"}},
            )

            argv, _env = build_sandboxed_runner_invocation(
                runtime_root=root,
                pack=pack,
                argv=[
                    "/bin/sh",
                    "-c",
                    "if printf changed > reviewer-write.txt 2>/dev/null; then exit 41; fi",
                ],
                env={"PATH": "/usr/bin:/bin"},
            )

            self.assertTrue(
                any(
                    argv[index : index + 3] == ["--ro-bind", str(repo), str(repo)]
                    for index in range(max(0, len(argv) - 2))
                )
            )
            result = subprocess.run(
                argv,
                env=_env,
                cwd=repo,
                capture_output=True,
                text=True,
                timeout=20,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertFalse((repo / "reviewer-write.txt").exists())

    def test_worker_sees_read_only_pal_db_and_only_its_bunshin_runtime_slice(self) -> None:
        if not shutil.which("bwrap"):
            self.skipTest("bubblewrap is not available")
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_runtime_scope_") as tmp:
            root = Path(tmp)
            repo = root / "repo"
            repo.mkdir()
            run_dir = root / "data" / "bunshin" / "runtime" / "invocations" / "attempt-1"
            run_dir.mkdir(parents=True)
            bunshin_db = root / "data" / "bunshin" / "bunshin.sqlite3"
            bunshin_db.write_text("private", encoding="utf-8")
            pal_db = root / "pal.sqlite3"
            import sqlite3
            with sqlite3.connect(pal_db) as db:
                db.execute("CREATE TABLE sandbox_fixture (value TEXT)")
            role_socket = root / "data" / "bunshin-role" / "role.sock"
            role_socket.parent.mkdir(parents=True)
            role_socket.write_text("endpoint", encoding="utf-8")
            pack = BunshinInvocationPack(
                invocation_id="attempt-1",
                goal="work",
                workspace={"repo_path": str(repo), "run_dir": str(run_dir)},
                metadata={
                    "sandbox": {
                        "enabled": True,
                        "backend": "bwrap",
                        "run_id": "runtime-scope",
                    }
                },
            )

            argv, _env = build_sandboxed_runner_invocation(
                runtime_root=root,
                pack=pack,
                argv=["python", "-c", "pass"],
                env={"PATH": "/usr/bin:/bin", ROLE_GATEWAY_TOKEN_ENV: "token"},
            )

            self.assertEqual(_env[ROLE_GATEWAY_TOKEN_ENV], "token")

            triples = [argv[index : index + 3] for index in range(max(0, len(argv) - 2))]
            self.assertIn(["--ro-bind", str(pal_db), str(pal_db)], triples)
            self.assertIn(["--ro-bind", str(role_socket), str(role_socket)], triples)
            self.assertIn(["--bind", str(run_dir), str(run_dir)], triples)
            self.assertNotIn("PAL_BUNSHIN_TOOL_RESULT_ROOT", _env)
            self.assertNotIn(str(root / "data" / "tool_results"), argv)
            self.assertNotIn(str(root / "artifacts"), argv)
            self.assertNotIn(
                ["--bind", str(root / "data" / "bunshin"), str(root / "data" / "bunshin")],
                triples,
            )
            self.assertNotIn(str(bunshin_db), argv)

    def test_worker_binds_configured_pal_database_read_only(self) -> None:
        if not shutil.which("bwrap"):
            self.skipTest("bubblewrap is not available")
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_custom_db_") as tmp:
            root = Path(tmp)
            repo = root / "repo"
            repo.mkdir()
            run_dir = root / "data" / "bunshin" / "runtime" / "invocations" / "attempt-1"
            run_dir.mkdir(parents=True)
            custom_db = root / "pal-custom.sqlite3"
            import sqlite3
            with sqlite3.connect(custom_db) as db:
                db.execute("CREATE TABLE sandbox_fixture (value TEXT)")
            role_socket = root / "data" / "bunshin-role" / "role.sock"
            role_socket.parent.mkdir(parents=True)
            role_socket.write_text("endpoint", encoding="utf-8")
            pack = BunshinInvocationPack(
                invocation_id="attempt-1",
                goal="work",
                workspace={"repo_path": str(repo), "run_dir": str(run_dir)},
                metadata={
                    "sandbox": {
                        "enabled": True,
                        "backend": "bwrap",
                        "run_id": "runtime-scope",
                    }
                },
            )

            argv, final_env = build_sandboxed_runner_invocation(
                runtime_root=root,
                pack=pack,
                argv=["python", "-c", "pass"],
                env={
                    "PATH": "/usr/bin:/bin",
                    ROLE_GATEWAY_TOKEN_ENV: "token",
                    BUNSHIN_RUNTIME_DB_PATH_ENV: str(custom_db),
                },
            )

            self.assertEqual(final_env[BUNSHIN_RUNTIME_DB_PATH_ENV], str(custom_db))
            triples = [argv[index : index + 3] for index in range(max(0, len(argv) - 2))]
            self.assertIn(["--ro-bind", str(custom_db), str(custom_db)], triples)
            self.assertNotIn(str(root / "pal.sqlite3"), argv)

    def test_semantic_write_scopes_do_not_fragment_the_role_worktree_mount(self) -> None:
        if not shutil.which("bwrap"):
            self.skipTest("bubblewrap is not available")
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_scoped_") as tmp:
            root = Path(tmp)
            runtime_root = root / "runtime"
            repo = root / "repo"
            (repo / "contracts").mkdir(parents=True)
            (repo / "src" / "private").mkdir(parents=True)
            (repo / "tests").mkdir()
            (repo / "contracts" / "router.py").write_text("contract\n", encoding="utf-8")
            (repo / "src" / "router.py").write_text("impl\n", encoding="utf-8")
            (repo / "src" / "sibling.py").write_text("sibling\n", encoding="utf-8")
            (repo / "src" / "private" / "seed.py").write_text("seed\n", encoding="utf-8")
            (repo / "tests" / "test_router.py").write_text("test\n", encoding="utf-8")
            _prepare_role_endpoint(runtime_root)
            _git(repo, "init")
            _git(repo, "config", "user.email", "pal-test@example.invalid")
            _git(repo, "config", "user.name", "Pal Test")
            _git(repo, "add", "-A")
            _git(repo, "commit", "-m", "initial")
            pack = BunshinInvocationPack(
                invocation_id="scoped",
                goal="implement router",
                workspace={
                    "repo_path": str(repo),
                    "write_path_scopes": [
                        {"kind": "file", "path": "src/router.py"},
                        {"kind": "directory", "path": "src/private"},
                        {"kind": "file", "path": "tests/test_router.py"},
                    ],
                    "workspace_policy": {"mode": "writable_git_branch"},
                },
            )
            with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(root / "scratch")}):
                pack = with_bunshin_sandbox_metadata(runtime_root, pack, run_id="run_scoped")
                script = """
printf changed > src/router.py
printf new > src/private/new.py
printf changed-test > tests/test_router.py
rm src/private/seed.py
printf changed-contract > contracts/router.py
printf changed-sibling > src/sibling.py
if printf bad > .git/config 2>/dev/null; then exit 23; fi
rm contracts/router.py
"""
                argv, env = build_sandboxed_runner_invocation(
                    runtime_root=runtime_root,
                    pack=pack,
                    argv=["/bin/sh", "-c", script],
                    env={"PATH": "/usr/bin:/bin"},
                )
            result = subprocess.run(argv, env=env, cwd=repo, capture_output=True, text=True, timeout=20)

            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual((repo / "src" / "router.py").read_text(), "changed")
            self.assertEqual((repo / "src" / "private" / "new.py").read_text(), "new")
            self.assertFalse((repo / "src" / "private" / "seed.py").exists())
            self.assertEqual((repo / "tests" / "test_router.py").read_text(), "changed-test")
            self.assertFalse((repo / "contracts" / "router.py").exists())
            self.assertEqual((repo / "src" / "sibling.py").read_text(), "changed-sibling")

    def test_scoped_workspace_materializes_future_coder_paths(self) -> None:
        if not shutil.which("bwrap"):
            self.skipTest("bubblewrap is not available")
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_future_scopes_") as tmp:
            root = Path(tmp)
            runtime_root = root / "runtime"
            repo = root / "repo"
            repo.mkdir()
            _prepare_role_endpoint(runtime_root)
            _git(repo, "init")
            _git(repo, "config", "user.email", "pal-test@example.invalid")
            _git(repo, "config", "user.name", "Pal Test")
            (repo / "README.md").write_text("base\n", encoding="utf-8")
            _git(repo, "add", "README.md")
            _git(repo, "commit", "-m", "initial")
            pack = BunshinInvocationPack(
                invocation_id="future-scopes",
                goal="implement future paths",
                workspace={
                    "repo_path": str(repo),
                    "write_path_scopes": [
                        {"kind": "file", "path": "src/router.py"},
                        {"kind": "directory", "path": "generated/router"},
                    ],
                    "workspace_policy": {"mode": "writable_git_branch"},
                },
            )
            with patch.dict(
                os.environ,
                {"PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(root / "scratch")},
            ):
                pack = with_bunshin_sandbox_metadata(
                    runtime_root,
                    pack,
                    run_id="run_future_scopes",
                )
                argv, env = build_sandboxed_runner_invocation(
                    runtime_root=runtime_root,
                    pack=pack,
                    argv=[
                        "/bin/sh",
                        "-c",
                        "mkdir -p src generated/router && "
                        "printf implementation > src/router.py && "
                        "printf generated > generated/router/data.txt",
                    ],
                    env={"PATH": "/usr/bin:/bin"},
                )

            result = subprocess.run(
                argv,
                env=env,
                cwd=repo,
                capture_output=True,
                text=True,
                timeout=20,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual((repo / "src" / "router.py").read_text(), "implementation")
            self.assertEqual(
                (repo / "generated" / "router" / "data.txt").read_text(),
                "generated",
            )

    def test_verifier_regression_overlay_is_read_only_inside_sandbox(self) -> None:
        if not shutil.which("bwrap"):
            self.skipTest("bubblewrap is not available")
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_overlay_") as tmp:
            root = Path(tmp)
            runtime_root = root / "runtime"
            repo = root / "repo"
            (repo / "src").mkdir(parents=True)
            (repo / "tests").mkdir()
            (repo / "src" / "router.py").write_text("old\n", encoding="utf-8")
            (repo / "tests" / "test_router.py").write_text(
                "def test_router():\n    assert False\n",
                encoding="utf-8",
            )
            _prepare_role_endpoint(runtime_root)
            _git(repo, "init")
            _git(repo, "config", "user.email", "pal-test@example.invalid")
            _git(repo, "config", "user.name", "Pal Test")
            _git(repo, "add", "-A")
            _git(repo, "commit", "-m", "initial")
            pack = BunshinInvocationPack(
                invocation_id="repair-overlay",
                goal="repair router without changing verifier tests",
                workspace={
                    "repo_path": str(repo),
                    "coder_repository_read": True,
                    "write_path_scopes": [
                        {"kind": "directory", "path": "src"},
                        {"kind": "directory", "path": "tests"},
                        {"kind": "file", "path": "src/router.py"},
                        {"kind": "file", "path": "tests/test_router.py"},
                    ],
                    "read_only_overlay_paths": ["tests/test_router.py"],
                    "workspace_policy": {"mode": "writable_git_branch"},
                },
            )
            with patch.dict(
                os.environ,
                {"PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(root / "scratch")},
            ):
                pack = with_bunshin_sandbox_metadata(
                    runtime_root,
                    pack,
                    run_id="run_overlay",
                )
                script = """
test -r .git/HEAD || exit 42
if printf outside > unauthorized 2>/dev/null; then exit 43; fi
printf fixed > src/router.py
if printf pass > tests/test_router.py 2>/dev/null; then exit 41; fi
"""
                argv, env = build_sandboxed_runner_invocation(
                    runtime_root=runtime_root,
                    pack=pack,
                    argv=["/bin/sh", "-c", script],
                    env={"PATH": "/usr/bin:/bin"},
                )

            self.assertEqual(Path(argv[0]).name, "bwrap")
            result = subprocess.run(
                argv,
                env=env,
                cwd=repo,
                capture_output=True,
                text=True,
                timeout=20,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual((repo / "src" / "router.py").read_text(), "fixed")
            self.assertIn("assert False", (repo / "tests" / "test_router.py").read_text())

    def test_bound_input_overlay_is_really_read_only_inside_sandbox(self) -> None:
        if not shutil.which("bwrap"):
            self.skipTest("bubblewrap is not available")
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_bound_overlay_") as tmp:
            root = Path(tmp)
            runtime_root = root / "runtime"
            repo = root / "repo"
            bound_input = repo / "inputs" / "spec" / "docs" / "spec.md"
            bound_input.parent.mkdir(parents=True)
            bound_input.write_text("original\n", encoding="utf-8")
            _prepare_role_endpoint(runtime_root)
            pack = BunshinInvocationPack(
                invocation_id="bound-overlay",
                goal="consume the immutable specification",
                workspace={
                    "repo_path": str(repo),
                    "read_only_overlay_paths": ["inputs/spec/docs/spec.md"],
                    "reference_paths": [
                        {
                            "name": "spec",
                            "path": str(bound_input),
                            "include": ["docs/spec.md"],
                            "mode": "read_only",
                            "truth_source": True,
                            "required": True,
                            "bound_input": True,
                        }
                    ],
                    "workspace_policy": {"mode": "writable_git_branch"},
                },
            )
            with patch.dict(
                os.environ,
                {"PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(root / "scratch")},
            ):
                pack = with_bunshin_sandbox_metadata(
                    runtime_root,
                    pack,
                    run_id="run_bound_overlay",
                )
                argv, env = build_sandboxed_runner_invocation(
                    runtime_root=runtime_root,
                    pack=pack,
                    argv=[
                        "/bin/sh",
                        "-c",
                        "test -r inputs/spec/docs/spec.md; "
                        "if printf mutated > inputs/spec/docs/spec.md 2>/dev/null; then exit 42; fi",
                    ],
                    env={"PATH": "/usr/bin:/bin"},
                )

            result = subprocess.run(
                argv,
                env=env,
                cwd=repo,
                capture_output=True,
                text=True,
                timeout=20,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(bound_input.read_text(encoding="utf-8"), "original\n")

    def test_bunshin_workspace_fails_closed_when_sandbox_is_disabled(self) -> None:
        pack = BunshinInvocationPack(
            invocation_id="scoped-disabled",
            goal="implement",
            workspace={
                "repo_path": "/tmp",
                "write_path_scopes": [{"kind": "directory", "path": "owned"}],
            },
        )
        with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOX": "0"}):
            with self.assertRaisesRegex(RuntimeError, "requires an OS sandbox"):
                with_bunshin_sandbox_metadata(Path("/tmp"), pack, run_id="disabled")

    def test_sandbox_scratch_prefers_temp_root_and_falls_back_when_unusable(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_scratch_") as tmp:
            root = Path(tmp)
            temp_root = root / "tmp_scratch"
            with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(temp_root)}):
                self.assertEqual(bunshin_sandbox_scratch_dir(root, "run_a"), temp_root / "run_a")

            unusable = root / "not_a_dir"
            unusable.write_text("file", encoding="utf-8")
            with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(unusable)}):
                self.assertEqual(
                    bunshin_sandbox_scratch_dir(root, "run_b"),
                    root / "data" / "bunshin" / "sandbox" / "runs" / "run_b",
                )

            with patch.dict(
                os.environ,
                {
                    "PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(temp_root),
                    "PAL_BUNSHIN_SANDBOX_MIN_FREE_MB": "999999999",
                },
            ):
                self.assertEqual(
                    bunshin_sandbox_scratch_dir(root, "run_c"),
                    root / "data" / "bunshin" / "sandbox" / "runs" / "run_c",
                )

    def test_sandbox_run_dir_gc_keeps_recent_limited_scratch_dirs(self) -> None:
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_gc_") as tmp:
            root = Path(tmp)
            temp_root = root / "tmp_scratch"
            env = {
                "PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(temp_root),
                "PAL_BUNSHIN_SANDBOX_MAX_RUN_DIRS": "2",
            }
            with patch.dict(os.environ, env):
                first, _ = ensure_sandbox_files(root, run_id="run_1")
                second, _ = ensure_sandbox_files(root, run_id="run_2")
                third, _ = ensure_sandbox_files(root, run_id="run_3")

            self.assertFalse(first.exists())
            self.assertTrue(second.exists())
            self.assertTrue(third.exists())

    def test_sandbox_mounts_only_the_git_shims(self) -> None:
        if not shutil.which("bwrap"):
            self.skipTest("bubblewrap is not available")
        with tempfile.TemporaryDirectory(prefix="pal_bunshin_sandbox_git_trap_") as tmp:
            root = Path(tmp)
            runtime_root = root / "runtime"
            workspace = root / "workspace"
            workspace.mkdir()
            _prepare_role_endpoint(runtime_root)
            with patch.dict(os.environ, {"PAL_BUNSHIN_SANDBOX_SCRATCH_ROOT": str(root / "tmp_scratch")}):
                pack = with_bunshin_sandbox_metadata(
                    runtime_root,
                    BunshinInvocationPack(
                        invocation_id="wo",
                        goal="g",
                        workspace={"repo_path": str(workspace)},
                    ),
                    run_id="run_git_trap",
                )

                argv, env = build_sandboxed_runner_invocation(
                    runtime_root=runtime_root,
                    pack=pack,
                    argv=["python", "-c", "pass"],
                    env={"PATH": "/usr/bin:/bin"},
                )
            wrapper = runtime_root / "data" / "bunshin" / "sandbox" / "shim-bin" / "git"
            triples = [argv[index : index + 3] for index in range(max(0, len(argv) - 2))]
            self.assertIn(["--ro-bind", str(wrapper), "/usr/bin/git"], triples)
            internal_git = Path("/usr/lib/git-core/git")
            if internal_git.exists():
                self.assertIn(["--ro-bind", str(wrapper), str(internal_git)], triples)
            internal_helper = Path("/usr/lib/git-core/git-commit")
            if internal_helper.exists():
                self.assertIn(
                    [
                        "--ro-bind",
                        str(wrapper.with_name("git-internal")),
                        str(internal_helper),
                    ],
                    triples,
                )
            self.assertEqual(env[PAL_BUNSHIN_RUNTIME_ROOT_ENV], str(runtime_root.resolve()))







class BunshinLLMTransportBoundaryTests(unittest.TestCase):

    def test_semantic_llm_broker_surface_is_retired(self) -> None:
        self.assertFalse(hasattr(BunshinManager, "llm_broker_preflight"))
        self.assertFalse(hasattr(BunshinManager, "llm_broker_generate"))


if __name__ == "__main__":
    unittest.main()
