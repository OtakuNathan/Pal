"""Linux private CLI benchmark. Run with python -m tests.isolated_demo.developer.benchmark_resident_pair."""
from __future__ import annotations

import argparse
from hashlib import sha256
import json
import math
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
from textwrap import dedent

from tests.isolated_demo.developer.test_native_independent_legacy_resident import (
    OperatorProvider, prepare_checkout, run_host, run_matrix_session,
)
from tests.isolated_demo.developer.test_native_independent_legacy_wire import LEGACY_COMMIT


def sample_process(writer, executable):
    peer = writer.get_extra_info("socket")
    pid, uid, _ = struct.unpack("3i", peer.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, struct.calcsize("3i")))
    proc = Path("/proc") / str(pid)
    if uid != os.getuid() or not (proc / "exe").samefile(executable):
        raise RuntimeError("unexpected socket peer")
    fields = {}
    for row in (proc / "smaps_rollup").read_text().splitlines():
        if row.startswith(("Rss:", "Pss:")):
            key, amount, unit = row.split()
            assert unit == "kB"
            fields[key] = int(amount)
    return {"rss_kib": fields["Rss:"], "pss_kib": fields["Pss:"]}


def prepare_native_plugins(cli, root, env, with_local_tools):
    # Legacy provisioning writes its own builtin manifests. Provision the
    # installed versions only after that step, as on a migrated private root.
    script = dedent("""
        import json
        from pathlib import Path
        import sys

        from pal.memory.storage import MemoryStorage
        from pal.wizard.resident_tools import ResidentTools
        from pal.wizard.runtime import DEFAULT_RESIDENT_TOOL_PROVIDERS, WizardService

        service = WizardService()
        root = Path(sys.argv[1])
        registration = service.provision_runtime(
            display_name="PalV2 Stub", runtime_root=root, db_filename="pal.sqlite3", pal_entrypoint="pal.main",
        )
        service.provision_builtin_plugins(registration)
        MemoryStorage(root).create_initial()
        (root / "config").mkdir(exist_ok=True)
        with (root / "config/native_tool_providers.json").open("x") as stream:
            enabled = sys.argv[2] == "yes"
            tools = ResidentTools(local_execution=enabled, memory_writes=enabled)
            json.dump({"modules": DEFAULT_RESIDENT_TOOL_PROVIDERS + tools.modules()}, stream)
    """)
    subprocess.run([cli.with_name("python"), "-I", "-c", script, root, "yes" if with_local_tools else "no"],
                   env=env, cwd=root.parent, check=True, timeout=30)


def measure(legacy, cli, turns, with_local_tools):
    native = cli is not None
    executable = cli.with_name("pal-native") if native else Path(sys.executable)
    samples = []
    actions = ["BENCH_INVENTORY", *(f"BENCH_TURN_{i:04d}" for i in range(turns))]
    provider = OperatorProvider(first_tool="list_proactive_tasks")

    def observe(writer, elapsed):
        samples.append({"turn_ns": elapsed, **sample_process(writer, executable)})

    async def exercise(root):
        return await run_matrix_session(root, actions, native=native, installed=native, observe=observe)

    try:
        with tempfile.TemporaryDirectory(prefix="pal-bench-") as tmp:
            root = Path(tmp) / "r"
            args, env = prepare_checkout(legacy, cli, provider, root)
            if native:
                prepare_native_plugins(cli, root, env, with_local_tools)
            replies = run_host(args, env, root, (), native=native, tag="benchmark", session=exercise)
            assert len(samples) == len(replies) == turns + 1
            assert len(provider.requests) == turns + 2 and provider.heartbeats
            for i, reply in enumerate(replies):
                assert f"fixture reply {i + 2}" in reply
                path, body = provider.requests[i + 1]
                assert path.endswith("/responses") and body["stream"]
                wire = json.dumps(body["input"])
                assert all(wire.count(action) == 1 for action in actions[:i + 1])
                call, = [item for item in body["input"] if item.get("type") == "function_call"]
                result, = [item for item in body["input"] if item.get("type") == "function_call_output"]
                assert call["name"] == "list_proactive_tasks" and call["call_id"] == result["call_id"]
                assert json.loads(result["output"][0]["text"].splitlines()[-1]) == {"items": []}
                samples[i]["request_json_bytes"] = len(json.dumps(body, ensure_ascii=False).encode())
            tools = sorted(t["name"] for t in provider.requests[0][1]["tools"])
            assert {"list_proactive_tasks", "upsert_checklist", "recall_memory", "start_bunshin_workflow"} <= set(tools)
            if with_local_tools:
                assert {"read_file", "write_file", "edit_file", "run_shell",
                        "remember_memory", "update_memory", "forget_memory"} <= set(tools)
            if native:
                assert all(body["tools"] == provider.requests[0][1]["tools"] for _, body in provider.requests)
            return {
                "host": "native" if native else "legacy",
                "exe_sha256": sha256(executable.read_bytes()).hexdigest(),
                "tools": tools,
                "first_inventory": samples[0], "warm": samples[1:],
            }
    finally:
        provider.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--turns", type=int, default=25)
    parser.add_argument("--pairs", type=int, default=4)
    parser.add_argument("--with-local-tools", action="store_true",
                        help="Mount local file, shell and memory write tools in the temporary native root.")
    args = parser.parse_args()
    if not sys.platform.startswith("linux") or not __debug__ or min(args.pairs, args.turns) < 1:
        parser.error("requires Linux, enabled assertions and positive counts")
    legacy = Path(os.environ["PAL_NATIVE_LEGACY_ORACLE_ROOT"]).resolve()
    cli = Path(os.environ["PAL_NATIVE_RELEASE_TEST_PREFIX"]).resolve() / "bin/pal"
    assert cli.is_file() and cli.with_name("pal-native").is_file()
    git = ["git", "-C", str(legacy)]
    assert subprocess.check_output([*git, "rev-parse", "HEAD"], text=True).strip() == LEGACY_COMMIT
    assert not subprocess.check_output([*git, "status", "--porcelain", "--untracked-files=no"])
    runs = []
    for pair in range(args.pairs):
        for artifact in ((None, cli) if pair % 2 == 0 else (cli, None)):
            runs.append(measure(legacy, artifact, args.turns, args.with_local_tools))
    summary = {}
    for host in ("legacy", "native"):
        warm = [item for run in runs if run["host"] == host for item in run["warm"]]
        summary[host] = {}
        for metric in warm[0]:
            ordered = sorted(item[metric] for item in warm)
            summary[host][metric] = {f"p{p}": ordered[math.ceil(len(ordered) * p / 100) - 1] for p in (50, 95, 99)}
    print(json.dumps({
        "legacy": LEGACY_COMMIT,
        "with_local_tools": args.with_local_tools,
        "scope": "socket send through terminal reply including loopback SSE, warm turns only",
        "memory": "socket peer smaps_rollup after idle, excludes sidecars",
        "request_size": "local re-encoding of decoded request, excludes HTTP framing",
        "summary": summary,
        "runs": runs,
    }, indent=2))


if __name__ == "__main__":
    main()
