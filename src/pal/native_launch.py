"""Cold production launch boundary for the independent Native executable.

Never import the transitional extension or a Python business owner here.
The executable belongs to the same installation prefix as the CLI; the
native 'run' command itself is responsible for actual graph admission.
"""
from __future__ import annotations

from importlib.util import find_spec
import os
from pathlib import Path
import sys
import sysconfig


def installed_executable() -> Path:
    return Path(sysconfig.get_path("scripts")) / "pal-native"


def requested_native(requested: bool | None, executable: Path) -> bool:
    if requested is not None:
        return requested
    # A transitional native wheel still expresses native intent. Its
    # extension must not become a fallback for a missing standalone bundle.
    return os.path.lexists(executable) or find_spec("_pal_native_resident") is not None


def launch(executable: Path, root: Path) -> int:
    """Replace this process; never launch the Python business host on error."""
    try:
        os.execv(executable, [str(executable), "run", "--runtime-root", str(root)])
    except OSError as exc:
        print(f"Pal native resident executable is unavailable at {executable}: {exc}. "
              "Use --python-core for explicit rollback.", file=sys.stderr)
        return 2
    raise AssertionError("execv returned without an error")


def launch_configuration(argv: list[str]) -> int | None:
    """Replace the process for an admitted installed configuration route.

    Shared syntax uses the same Native intent rule as public run. Only
    a genuinely portable installation retains the legacy CLI. Explicit
    Native declaration operations always select the standalone executable.
    A selected executable's failure never retries through a Python owner.
    """
    import argparse
    from pal.cli_arguments import NATIVE_CONFIGURATION_ROUTES, configure_native_configuration_arguments

    route = next((key for key in NATIVE_CONFIGURATION_ROUTES if tuple(argv[:len(key)]) == key), None)
    if route is None:
        return None
    # This syntax explicitly requests the Native declaration owner; the
    # old flag-based add is not silently mapped to an incomplete transaction.
    if route == ("llm", "add") and not any(value == "--declaration" or value.startswith("--declaration=") for value in argv[2:]):
        return None
    native_only = route in {("llm", "add"), ("llm", "update"), ("llm", "check-replacement"), ("llm", "replace")}
    executable = installed_executable()
    if not native_only:
        try:
            native = requested_native(None, executable)
        except (ImportError, OSError, ValueError) as exc:
            print(f"Pal native configuration selection failed: {exc}.", file=sys.stderr)
            return 2
        if not native:
            return None
    parser = argparse.ArgumentParser(prog="pal " + " ".join(route))
    configure_native_configuration_arguments(parser, route)
    args = parser.parse_args(argv[len(route):])
    if native_only:
        from pal.cli_paths import default_runtime_root
        for name, value in vars(args).items():
            if (isinstance(value, list) and len(value) > 1) or ((name.startswith("clear_") or name == "set_active") and value > 1):
                parser.error("duplicate option: --" + name.replace("_", "-"))
        root = (args.runtime_root[0] if args.runtime_root else default_runtime_root()).expanduser().resolve()
    else:
        root = args.runtime_root.expanduser().resolve()
    command = [str(executable), *route]
    if route == ("llm", "update"):
        command.append(args.endpoint_id)
    command.extend(["--runtime-root", str(root)])
    if route in {("llm", "add"), ("llm", "check-replacement"), ("llm", "replace")}:
        command.extend(["--declaration", str(args.declaration[0].expanduser())])
        if route == ("llm", "add") and args.set_active:
            command.append("--set-active")
    if route == ("llm", "update"):
        for name in ("display_name", "notes", "priority"):
            values = getattr(args, name)
            if values:
                command.extend(["--" + name.replace("_", "-"), values[0]])
        for name in ("clear_display_name", "clear_notes"):
            if getattr(args, name):
                command.append("--" + name.replace("_", "-"))
    json_output = getattr(args, "json", False)
    if json_output:
        command.append("--json")
    if hasattr(args, "timeout_seconds"):
        command.extend(["--timeout-seconds", str(args.timeout_seconds)])
    if route == ("llm", "delete"):
        command.append(args.endpoint_id)
    if getattr(args, "name", None) is not None:
        command.append(args.name)
    if getattr(args, "patch_file", None) is not None:
        command.extend(["--patch-file", str(args.patch_file)])
    if getattr(args, "all", False):
        command.append("--all")
    if route == ("core", "cache-reminder", "configure"):
        for name in ("mode", "lead_seconds", "min_prefix_tokens"):
            value = getattr(args, name)
            if value is not None:
                command.extend(["--" + name.replace("_", "-"), str(value)])
        if args.enabled is not None:
            command.append("--enabled" if args.enabled else "--no-enabled")
    try:
        os.execv(executable, command)
    except OSError:
        message = "Pal native configuration executable is unavailable"
        if json_output:
            import json
            print(json.dumps({"status": "error", "error": message, "outcome": "not_applied"}))
        else:
            print(message, file=sys.stderr)
        return 2
    raise AssertionError("execv returned without an error")
