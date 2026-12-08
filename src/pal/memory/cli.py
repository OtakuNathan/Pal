"""Memory backend controls use the resident owner; migrations require its lease."""
from __future__ import annotations

import argparse

from pal.cli_arguments import configure_native_configuration_arguments
from pal.cli_config import add_config_options, configuration_target, emit_error, emit_result, require_runtime, request_owner
from pal.control.configuration import configuration_endpoint
from pal.foundation.sidecar import SidecarRpcClient


def configure_memory_parser(parser: argparse.ArgumentParser) -> None:
    commands = parser.add_subparsers(dest="memory_command", required=True)
    providers = commands.add_parser("providers", help="List resident memory providers")
    inspect = commands.add_parser("inspect", help="Inspect a provider or the active provider")
    configure_native_configuration_arguments(providers, ("memory", "providers"))
    configure_native_configuration_arguments(inspect, ("memory", "inspect"))
    refresh = commands.add_parser("refresh-indexes", help="Refresh a bounded batch of pending embeddings")
    refresh.add_argument("name", nargs="?")
    refresh.add_argument("--limit", type=int, default=32)
    refresh.add_argument("--retry-failed", action="store_true")
    add_config_options(refresh, online=True)
    for name in ("attach", "detach", "swap"):
        command = commands.add_parser(name)
        command.add_argument("name")
        add_config_options(command, online=True)
    for name in ("swap-status", "swap-resume", "swap-cancel"):
        command = commands.add_parser(name)
        command.add_argument("job_id")
        add_config_options(command, online=True)
    embedding = commands.add_parser("embedding", help="Plan or resume an offline embedding-space migration")
    operations = embedding.add_subparsers(dest="embedding_command", required=True)
    from pathlib import Path
    for name in ("plan", "migrate", "resume", "status"):
        command = operations.add_parser(name)
        if name in {"plan", "status"}:
            configure_native_configuration_arguments(command, ("memory", "embedding", name))
        else:
            if name == "migrate":
                command.add_argument("--patch-file", type=Path, required=True)
            command.add_argument("--batch-size", type=int, default=32)
            add_config_options(command)


def _offline_storage(root, *, read_only=False):
    # Choose one storage owner before any offline business operation.
    # An installed Native ABI that cannot provide it is a hard failure.
    from pal.core.native_backend import select_native_module
    from pal.memory.native_catalogue import NativeMemoryCatalogueInitialization
    from pal.memory.storage import MemoryStorage

    module = select_native_module(None)
    catalogue = NativeMemoryCatalogueInitialization(module) if module is not None else None
    return MemoryStorage(root, read_only=read_only, catalogue_initializer=catalogue)


async def run_memory_cli_async(args: argparse.Namespace) -> int:
    try:
        if args.memory_command in {"swap", "swap-resume"}:
            import sys
            from pal.memory.generation_maintenance import BACKEND_SLEEP_NOTICE
            print(BACKEND_SLEEP_NOTICE, file=sys.stderr, flush=True)
        root = require_runtime(args.runtime_root)
        with configuration_target(root) as target:
            if args.memory_command == "embedding":
                from pal.memory.embedding_migration import run_embedding_command
                if target == "live":
                    raise RuntimeError("Stop Pal before planning or running an embedding migration")
                storage = _offline_storage(root) if args.embedding_command in {"migrate", "resume"} else None
                result = run_embedding_command(root, args, storage=storage)
            elif target == "live":
                params = {"name": args.name} if getattr(args, "name", None) else {}
                if args.memory_command in {"swap-status", "swap-resume", "swap-cancel"}:
                    params = {"job_id": args.job_id}
                if args.memory_command == "refresh-indexes":
                    params.update(limit=args.limit, retry_failed=args.retry_failed)
                client = SidecarRpcClient(configuration_endpoint(root), request_timeout_seconds=args.timeout_seconds)
                result = await request_owner(client, "memory." + args.memory_command, params)
            elif args.memory_command in {"providers", "inspect"}:
                from pal.memory.embedding_migration import inspect_offline
                result = inspect_offline(root, getattr(args, "name", None), storage=_offline_storage(root, read_only=True))
            else:
                raise RuntimeError("This operation requires the resident memory owner; start Pal or use offline embedding migration")
        emit_result(args, result)
        return 0 if result.get("status") == "ok" else 2
    except Exception as exc:
        return emit_error(args, exc)
