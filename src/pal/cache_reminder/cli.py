from __future__ import annotations

import argparse
from dataclasses import asdict

from pal.cli_arguments import configure_native_configuration_arguments
from pal.cli_config import configuration_target, emit_error, emit_result, open_config_database, require_runtime, request_owner
from pal.control.configuration import configuration_endpoint
from pal.cache_reminder.settings import configure_cache_reminder_settings, read_cache_reminder_settings
from pal.cache_reminder.settings import CacheReminderPatch
from pal.foundation.sidecar import SidecarRpcClient
from pal.llm.models import PalRuntimeSettingModel
from pal.llm.repository import RuntimeSettingRepository


def configure_core_parser(parser: argparse.ArgumentParser) -> None:
    groups = parser.add_subparsers(dest="core_group", required=True)
    commands = groups.add_parser("cache-reminder").add_subparsers(dest="core_command", required=True)
    for name in ("show", "configure"):
        configure_native_configuration_arguments(commands.add_parser(name), ("core", "cache-reminder", name))


async def run_core_cli_async(args: argparse.Namespace) -> int:
    try:
        root = require_runtime(args.runtime_root)
        patch = {}
        if args.core_command == "configure":
            patch = {key: value for key, value in {
                "mode": vars(args).get("mode"),
                "enabled": args.enabled, "lead_seconds": args.lead_seconds,
                "min_prefix_tokens": args.min_prefix_tokens,
            }.items() if value is not None}
            if not patch:
                raise ValueError("configure requires at least one setting")
            CacheReminderPatch.model_validate(patch)
        with configuration_target(root) as target:
            if target == "live":
                client = SidecarRpcClient(configuration_endpoint(root),
                                           request_timeout_seconds=args.timeout_seconds)
                result = await request_owner(client, "cache_reminder." + ("inspect" if args.core_command == "show" else "configure"), patch)
            else:
                with open_config_database(root, (PalRuntimeSettingModel,),
                                          read_only=args.core_command == "show"):
                    repository = RuntimeSettingRepository()
                    settings = (configure_cache_reminder_settings(repository, **patch)
                                if args.core_command == "configure" else read_cache_reminder_settings(repository))
                    result = {"status": "ok", "activation": "on_start", "state": asdict(settings)}
        return emit_result(args, result)
    except Exception as exc:
        return emit_error(args, exc)
