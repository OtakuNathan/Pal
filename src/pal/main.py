from __future__ import annotations

import argparse
import asyncio
import errno
import os
import sys
from pathlib import Path

from pal.cli_paths import default_runtime_root, RUNTIME_ROOT_HELP, RUNTIME_ROOT_HINT


def _configure_run_parser(run_parser: argparse.ArgumentParser) -> None:
    run_parser.add_argument("--runtime-root", type=Path, default=default_runtime_root(), help=RUNTIME_ROOT_HELP)
    resident_group = run_parser.add_mutually_exclusive_group()
    resident_group.add_argument("--native-core", dest="native_core", action="store_true",
        help="Require the independent Native resident executable")
    resident_group.add_argument("--python-core", dest="native_core", action="store_false",
        help="Use the legacy Python resident (rollback)")
    run_parser.set_defaults(native_core=None)


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="pal")
    subparsers = parser.add_subparsers(dest="command", required=True)

    # -- setup ---------------------------------------------------------------
    setup_parser = subparsers.add_parser("setup", aliases=("wizard", "wizzard"), help="Interactive setup wizard")
    setup_parser.add_argument("--check", action="store_true", help="Check local runtime dependencies without provisioning")
    setup_parser.add_argument(
        "--upgrade",
        action="store_true",
        help="Upgrade an existing runtime without interactive reconfiguration",
    )
    setup_parser.add_argument("--keep", action="append", default=[], metavar="OLD_ENDPOINT_ID",
                              help="With --upgrade, explicitly keep this legacy endpoint when a provider/model pair is duplicated (repeatable)")
    setup_parser.add_argument("--embedding-remote-only", action="store_true",
                              help="With --upgrade, use only configured remote Ollama endpoints for the embedding rebuild")
    setup_parser.add_argument(
        "--runtime-root",
        type=Path,
        default=default_runtime_root(),
        help=RUNTIME_ROOT_HELP,
    )
    setup_parser.add_argument("--llm", action="store_true", help="Manage only LLM endpoints and ChatGPT authorization")
    setup_parser.set_defaults(command="setup")

    subparsers.add_parser("doctor", help="Check local Pal runtime dependencies").add_argument("--runtime-root", type=Path, default=default_runtime_root(), help=RUNTIME_ROOT_HELP)

    # -- llm -----------------------------------------------------------------
    llm_parser = subparsers.add_parser("llm", help="Manage configured LLM endpoints")
    from pal.llm.cli import configure_llm_parser

    configure_llm_parser(llm_parser)

    from pal.web_search.cli import configure_web_search_parser
    configure_web_search_parser(subparsers.add_parser("web-search", help="Configure web search backends"))
    from pal.cache_reminder.cli import configure_core_parser
    configure_core_parser(subparsers.add_parser("core", help="Configure resident core settings"))
    from pal.memory.cli import configure_memory_parser
    configure_memory_parser(subparsers.add_parser("memory", help="Maintain memory backends and embedding indexes"))
    from pal.identity.cli import configure_identity_parser
    configure_identity_parser(subparsers.add_parser("identity", help="Inspect and refresh human-configured identity"))
    from pal.control.cli import configure_control_parser
    configure_control_parser(subparsers.add_parser("control", help="Inspect the resident human control registry"))

    # -- provider ------------------------------------------------------------
    provider_parser = subparsers.add_parser("provider", help="Install channel-provider artifacts")
    from pal.provider_cli import configure_provider_parser

    configure_provider_parser(provider_parser)

    from pal.packages.cli import configure_package_parser
    configure_package_parser(subparsers.add_parser("package", help="Build and prepare plugin packages"))

    # -- run -----------------------------------------------------------------
    run_parser = subparsers.add_parser("run", help="Run the Pal runtime")
    _configure_run_parser(run_parser)

    # -- client --------------------------------------------------------------
    client_parser = subparsers.add_parser("client", help="Send one message to a running Pal instance")
    client_parser.add_argument("--runtime-root", type=Path, default=default_runtime_root(), help=RUNTIME_ROOT_HELP)
    client_parser.add_argument("--message", required=True)

    tty_parser = subparsers.add_parser(
        "tty",
        help="Open an async Prompt Toolkit session with Rich Markdown output",
        description=(
            "Open an interactive TTY against a running Pal instance. Input uses "
            "Prompt Toolkit and assistant replies render as Rich Markdown. Use "
            "/exit or /quit (or Ctrl-D) to quit; Ctrl-C clears the current input."
        ),
    )
    tty_parser.add_argument("--runtime-root", type=Path, default=default_runtime_root(), help=RUNTIME_ROOT_HELP)

    # -- browser-service -----------------------------------------------------
    browser_service_parser = subparsers.add_parser(
        "browser-service",
        help="Run the internal Playwright CLI browser sidecar",
    )
    browser_service_parser.add_argument("--runtime-root", type=Path, required=True)
    browser_service_parser.add_argument("--host", required=True)
    browser_service_parser.add_argument("--port", type=int, required=True)
    browser_service_parser.add_argument("--token", default="")
    browser_service_parser.add_argument("--idle-timeout-seconds", type=int, default=60)
    browser_service_parser.add_argument("--max-concurrency", type=int, default=2)

    # -- eval tools ----------------------------------------------------------
    eval_parser = subparsers.add_parser("eval", help="Run versioned Pal evaluations")
    eval_subparsers = eval_parser.add_subparsers(dest="eval_command", required=True)
    tools_eval_parser = eval_subparsers.add_parser("tools", help="Run the LLM tool-usability benchmark")
    tools_eval_parser.add_argument("--runtime-root", type=Path, default=default_runtime_root(), help=RUNTIME_ROOT_HELP)
    tools_eval_parser.add_argument("--manifest", type=Path, default=None)
    tools_eval_parser.add_argument("--output", type=Path, default=None)
    tools_eval_parser.add_argument(
        "--endpoint-id",
        default=None,
        help="Select one enabled LLM endpoint for the evaluation",
    )

    # -- bunshin --------------------------------------------------------------
    from pal.bunshin.efficiency_cli import register_bunshin_subparser

    register_bunshin_subparser(subparsers)

    return parser


async def _run_resident(args: argparse.Namespace) -> int:
    """Explicit legacy/portable launch only."""
    from pal.runtime_app import DEFAULT_DB_FILENAME, build_runtime_app
    if not (args.runtime_root / DEFAULT_DB_FILENAME).is_file():
        print(f"No configured Pal runtime found at {args.runtime_root}. "
              f"{RUNTIME_ROOT_HINT} Run pal setup for a new installation.", file=sys.stderr)
        return 2
    from pal.foundation.service_logging import configure_process_logging

    configure_process_logging(component="pal")
    from pal.packages.process import runtime_lease
    from pal.llm.schema import LLMEndpointSchemaError
    with runtime_lease(args.runtime_root):
        try:
            app = build_runtime_app(args.runtime_root, native_core=False)
        except LLMEndpointSchemaError as exc:
            print(f"Pal cannot start: {exc}", file=sys.stderr)
            return 2
        await app.run()
    return 0


async def _run_async(args: argparse.Namespace) -> int:
    if args.command == "memory":
        from pal.memory.cli import run_memory_cli_async
        return await run_memory_cli_async(args)
    if args.command == "identity":
        from pal.identity.cli import run_identity_cli_async
        return await run_identity_cli_async(args)
    if args.command == "control":
        from pal.control.cli import run_control_cli_async
        return await run_control_cli_async(args)
    if args.command == "core":
        from pal.cache_reminder.cli import run_core_cli_async
        return await run_core_cli_async(args)
    if args.command == "bunshin" and args.bunshin_command in {"catalog", "profile", "family"}:
        from pal.bunshin.config_cli import run_bunshin_config_cli_async
        return await run_bunshin_config_cli_async(args)
    if args.command in {"client", "tty"}:
        from pal.socket_client import default_socket_path, run_tty, send_message

        socket = default_socket_path(args.runtime_root)
        if not socket.is_socket():
            print(f"No Pal socket found at {socket}. Start Pal for this runtime. {RUNTIME_ROOT_HINT}", file=sys.stderr)
            return 2
        try:
            if args.command == "client":
                await send_message(socket, args.message)
            else:
                if not await run_tty(socket):
                    return 2
        except OSError as exc:
            if exc.errno not in {errno.ENOENT, errno.ECONNREFUSED, errno.ENOTSOCK}:
                raise
            print(f"Cannot connect to Pal at {socket}. Start Pal for this runtime, "
                  f"{RUNTIME_ROOT_HINT}", file=sys.stderr)
            return 2
        return 0
    return 1


def _launch_run(args: argparse.Namespace) -> int:
    from pal.native_launch import installed_executable, launch, requested_native

    root = args.runtime_root
    if not root.is_dir():
        print(f"No configured Pal runtime found at {root}. "
              f"{RUNTIME_ROOT_HINT} Run pal setup for a new installation.", file=sys.stderr)
        return 2
    try:
        binary = installed_executable()
        native = requested_native(args.native_core, binary)
    except (ImportError, OSError, ValueError) as exc:
        print(f"Pal resident launch selection failed: {exc}. Use --python-core for explicit rollback.", file=sys.stderr)
        return 2
    if native:
        return launch(binary, root)
    return asyncio.run(_run_resident(args))


def main() -> int:
    # Parse the cold run command before importing any of the older
    # business modules (including imports made by other CLI parsers).
    if len(sys.argv) > 1 and sys.argv[1] == "run":
        run_parser = argparse.ArgumentParser(prog="pal run")
        _configure_run_parser(run_parser)
        run_args = run_parser.parse_args(sys.argv[2:])
        run_args.runtime_root = Path(run_args.runtime_root).expanduser().resolve()
        return _launch_run(run_args)

    # Advisory embedding operations are cold native configuration commands
    # in the installed bundle. Do not load a Python memory business owner
    # before handing over to the executable, or fall back on exec failure.
    if len(sys.argv) > 3 and sys.argv[1:3] == ["memory", "embedding"] and sys.argv[3] in {"plan", "status"}:
        from pal.native_launch import installed_executable, launch_embedding_inspection
        binary = installed_executable()
        if os.path.lexists(binary):
            operation = sys.argv[3]
            parser = argparse.ArgumentParser(prog=f"pal memory embedding {operation}")
            parser.add_argument("--runtime-root", type=Path, default=default_runtime_root(), help=RUNTIME_ROOT_HELP)
            parser.add_argument("--json", action="store_true")
            if operation == "plan":
                parser.add_argument("--patch-file", type=Path, required=True)
            options = parser.parse_args(sys.argv[4:])
            return launch_embedding_inspection(binary, options.runtime_root.expanduser().resolve(),
                                               operation, getattr(options, "patch_file", None), options.json)

    parser = _build_parser()
    args = parser.parse_args()
    if getattr(args, "runtime_root", None) is not None:
        args.runtime_root = Path(args.runtime_root).expanduser().resolve()

    # Configuration command handlers validate the existing database and render
    # their --json errors themselves, including missing runtime directories.
    requires_existing = args.command in {"llm", "eval"} or (
        args.command == "bunshin" and args.bunshin_command == "efficiency") or (
        args.command == "package" and args.package_command == "status")
    if requires_existing and not args.runtime_root.is_dir():
        print(f"No Pal runtime directory found at {args.runtime_root}. {RUNTIME_ROOT_HINT}", file=sys.stderr)
        return 2

    if args.command == "doctor":
        from pal.wizard.cli import run_dependency_doctor
        return run_dependency_doctor(runtime_root=getattr(args, "runtime_root", None))

    if args.command == "llm":
        from pal.llm.cli import run_llm_cli

        return run_llm_cli(args)

    if args.command == "web-search":
        from pal.web_search.cli import run_web_search_cli
        return run_web_search_cli(args)

    if args.command == "provider":
        from pal.provider_cli import run_provider_cli

        return run_provider_cli(args)

    if args.command == "package":
        from pal.packages.cli import run_package_cli
        return run_package_cli(args)

    # -- setup is synchronous, no asyncio ------------------------------------
    if args.command == "setup":
        from pal.wizard.cli import run_setup_wizard
        if sum((args.check, args.upgrade, args.llm)) > 1:
            parser.error("setup --check, --upgrade and --llm are mutually exclusive")
        if args.embedding_remote_only and not args.upgrade:
            parser.error("--embedding-remote-only requires --upgrade")
        if args.keep and not args.upgrade:
            parser.error("--keep requires --upgrade")
        if args.llm:
            from pal.wizard.cli import run_llm_setup_wizard
            return run_llm_setup_wizard(runtime_root=args.runtime_root)
        if getattr(args, "check", False):
            from pal.wizard.cli import run_dependency_doctor
            return run_dependency_doctor(runtime_root=getattr(args, "runtime_root", None))
        if getattr(args, "upgrade", False):
            from pal.wizard.cli import run_setup_upgrade
            runtime_root = getattr(args, "runtime_root", None)
            return run_setup_upgrade(runtime_root=runtime_root, embedding_remote_only=args.embedding_remote_only, keep=tuple(args.keep))
        return run_setup_wizard(runtime_root=getattr(args, "runtime_root", None))

    if args.command == "browser-service":
        from pal.web_fetch import run_browser_service_cli

        browser_service_token = str(
            args.token or os.environ.get("PAL_BROWSER_SERVICE_TOKEN") or ""
        ).strip()
        if not browser_service_token:
            parser.error(
                "browser-service requires PAL_BROWSER_SERVICE_TOKEN or --token"
            )
        return run_browser_service_cli(
            runtime_root=args.runtime_root,
            host=str(args.host),
            port=int(args.port),
            token=browser_service_token,
            idle_timeout_seconds=int(args.idle_timeout_seconds),
            max_concurrency=int(args.max_concurrency),
        )
    if args.command == "eval" and args.eval_command == "tools":
        from pal.eval_tools import DEFAULT_TOOLS_BENCHMARK, run_tools_eval_cli

        return run_tools_eval_cli(
            runtime_root=args.runtime_root,
            manifest_path=args.manifest or DEFAULT_TOOLS_BENCHMARK,
            output_path=args.output,
            endpoint_id=args.endpoint_id,
        )
    if args.command == "bunshin" and args.bunshin_command == "efficiency":
        from pal.bunshin.efficiency_cli import run_efficiency_command

        return run_efficiency_command(args, stdout=sys.stdout, stderr=sys.stderr)
    if args.command == "run":
        return _launch_run(args)
    return asyncio.run(_run_async(args))


if __name__ == "__main__":
    raise SystemExit(main())
