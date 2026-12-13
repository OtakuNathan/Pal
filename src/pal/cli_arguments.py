"""Argument-only contracts for the native and portable human configuration CLIs."""
from __future__ import annotations

import argparse
from pathlib import Path

from pal.cli_paths import default_runtime_root, RUNTIME_ROOT_HELP


def positive_timeout(value: str) -> float:
    parsed = float(value)
    if not 0 < parsed < float("inf"):
        raise argparse.ArgumentTypeError("timeout must be positive and finite")
    return parsed


def add_config_options(parser: argparse.ArgumentParser, *, online: bool = False) -> None:
    parser.add_argument("--runtime-root", type=Path, default=default_runtime_root(), help=RUNTIME_ROOT_HELP)
    parser.add_argument("--json", action="store_true", help="Emit a machine-readable result")
    if online:
        parser.add_argument("--timeout-seconds", type=positive_timeout, default=30.0)


# Closed inventory of public human CLI routes with actual native owners.
# This is argument presentation, not a second domain dispatch table.
NATIVE_CONFIGURATION_ROUTES = {
    ("identity", "show"): True,
    ("identity", "refresh"): True,
    ("control", "status"): True,
    ("memory", "inspect"): True,
    ("memory", "providers"): True,
    ("memory", "refresh-indexes"): True,
    ("memory", "swap"): True,
    ("memory", "swap-status"): True,
    ("memory", "swap-cancel"): True,
    ("memory", "swap-resume"): True,
    ("memory", "embedding", "plan"): False,
    ("memory", "embedding", "status"): False,
    ("memory", "embedding", "migrate"): False,
    ("memory", "embedding", "resume"): False,
    ("core", "cache-reminder", "show"): True,
    ("core", "cache-reminder", "configure"): True,
    ("llm", "list"): False,
    ("llm", "delete"): False,
    ("llm", "add"): False,
    ("llm", "update"): False,
    ("llm", "check-replacement"): False,
    ("llm", "replace"): False,
}


def configure_native_configuration_arguments(parser: argparse.ArgumentParser, route: tuple[str, ...]) -> None:
    if route in {("llm", "add"), ("llm", "update"), ("llm", "check-replacement"), ("llm", "replace")}:
        # Explicit standalone owner commands. Retain duplicates until the
        # adapter can reject them instead of silently taking the last value.
        parser.add_argument("--runtime-root", type=Path, action="append", help=RUNTIME_ROOT_HELP)
        if route in {("llm", "add"), ("llm", "check-replacement"), ("llm", "replace")}:
            inputs = parser.add_mutually_exclusive_group(required=True)
            inputs.add_argument("--declaration", type=Path, action="append")
            if route != ("llm", "add"):
                inputs.add_argument("--first-binding", type=Path, action="append",
                                    help="Bind an unbound endpoint using only endpoint_id, wire_shape and native_model")
            if route == ("llm", "add"):
                parser.add_argument("--set-active", action="count", default=0, help="Set the initial active model for a new, empty runtime")
        else:
            parser.add_argument("endpoint_id")
            for field in ("display-name", "notes"):
                group = parser.add_mutually_exclusive_group()
                group.add_argument("--" + field, action="append")
                group.add_argument("--clear-" + field, action="count", default=0)
            parser.add_argument("--priority", action="append")
        return
    if route == ("llm", "delete"):
        # The established deletion command has a human-only receipt.
        parser.add_argument("--runtime-root", type=Path, default=default_runtime_root(), help=RUNTIME_ROOT_HELP)
        parser.add_argument("endpoint_id", help="Exact endpoint identifier to delete")
        return
    add_config_options(parser, online=NATIVE_CONFIGURATION_ROUTES[route])
    if route == ("memory", "inspect"):
        parser.add_argument("name", nargs="?")
    elif route == ("memory", "swap"):
        parser.add_argument("name")
    elif route in {("memory", "swap-status"), ("memory", "swap-cancel"), ("memory", "swap-resume")}:
        parser.add_argument("job_id")
    elif route == ("memory", "refresh-indexes"):
        parser.add_argument("name", nargs="?")
        parser.add_argument("--limit", type=int, default=32)
        parser.add_argument("--retry-failed", action="store_true")
    elif route in {("memory", "embedding", "plan"), ("memory", "embedding", "migrate"), ("memory", "embedding", "resume")}:
        if route[-1] in {"plan", "migrate"}:
            parser.add_argument("--patch-file", type=Path, required=True)
        if route[-1] in {"migrate", "resume"}:
            parser.add_argument("--batch-size", type=int, default=32)
    elif route == ("core", "cache-reminder", "configure"):
        parser.add_argument("--mode", choices=("reminder", "keep-alive"))
        parser.add_argument("--enabled", action=argparse.BooleanOptionalAction, default=None)
        parser.add_argument("--lead-seconds", type=int)
        parser.add_argument("--min-prefix-tokens", type=int)
    elif route == ("llm", "list"):
        parser.add_argument("--all", action="store_true", help="Include disabled endpoints")
