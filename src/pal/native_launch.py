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

    An absent standalone artifact retains the portable CLI. A selected
    native executable's failure never retries through a Python owner.
    """
    import argparse
    from pal.cli_arguments import NATIVE_CONFIGURATION_ROUTES, configure_native_configuration_arguments

    route = next((key for key in NATIVE_CONFIGURATION_ROUTES if tuple(argv[:len(key)]) == key), None)
    if route is None:
        return None
    executable = installed_executable()
    if not os.path.lexists(executable):
        return None
    parser = argparse.ArgumentParser(prog="pal " + " ".join(route))
    configure_native_configuration_arguments(parser, route)
    args = parser.parse_args(argv[len(route):])
    root = args.runtime_root.expanduser().resolve()
    command = [str(executable), *route, "--runtime-root", str(root)]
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
