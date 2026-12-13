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
from typing import TypeVar

T = TypeVar("T")


def installed_executable() -> Path:
    return Path(sysconfig.get_path("scripts")) / "pal-native"


def _native_configuration_installed(executable: Path) -> bool:
    # A transitional native wheel still expresses native intent. Its
    # extension must not become a fallback for a missing standalone bundle.
    return os.path.lexists(executable) or find_spec("_pal_native_resident") is not None


def installed_language_location() -> tuple[str, str]:
    """Locate the optional language image in this installation, not ambient PATH/PYTHONPATH."""
    if not sys.executable:
        raise ValueError("installed Python executable is unavailable")
    # Preserve the venv launcher spelling. Resolving its symlink would
    # identify the system interpreter instead of the selected installation.
    return str(Path(sys.executable).absolute()), str(Path(__file__).resolve().parents[1])


def launch(executable: Path, root: Path) -> int:
    """Replace this process; never launch the Python business host on error."""
    try:
        python, package_root = installed_language_location()
    except (OSError, ValueError) as exc:
        print(f"Pal native language location is unavailable: {exc}. "
              "Install the NativeBootstrap component in this CLI prefix or use a separate legacy installation.", file=sys.stderr)
        return 2
    # The executable owns the installed declaration check and can leave
    # this optional language image uninitialized for an entirely native graph.
    try:
        os.execv(executable, [str(executable), "run", "--runtime-root", str(root),
                             "--installed-language-python", python,
                             "--installed-language-path", package_root])
    except OSError as exc:
        print(f"Pal native resident executable is unavailable at {executable}: {exc}. "
              "Install the NativeBootstrap component in this CLI prefix or use a separate legacy installation.", file=sys.stderr)
        return 2
    raise AssertionError("execv returned without an error")


def launch_configuration(argv: list[str]) -> int | None:
    """Replace the process for an admitted installed configuration route.

    Shared configuration syntax still supports the portable CLI for
    offline administration without a resident installation. Explicit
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
            native = _native_configuration_installed(executable)
        except (ImportError, OSError, ValueError) as exc:
            print(f"Pal native configuration selection failed: {exc}.", file=sys.stderr)
            return 2
        if not native:
            return None
    parser = argparse.ArgumentParser(prog="pal " + " ".join(route))
    configure_native_configuration_arguments(parser, route)
    args = parser.parse_args(argv[len(route):])

    def unique(option: str, values: list[T] | None) -> T | None:
        # Only declared append/count options can carry duplicates.
        if values and len(values) > 1:
            parser.error("duplicate option: " + option)
        return values[0] if values else None

    if native_only:
        from pal.cli_paths import default_runtime_root
        supplied = unique("--runtime-root", args.runtime_root)
        root = (supplied if supplied is not None else default_runtime_root()).expanduser().resolve()
    else:
        root = args.runtime_root.expanduser().resolve()
    command = [str(executable), *route]
    if route == ("llm", "update"):
        command.append(args.endpoint_id)
    command.extend(["--runtime-root", str(root)])
    if route in {("llm", "add"), ("llm", "check-replacement"), ("llm", "replace")}:
        declaration = unique("--declaration", args.declaration)
        if declaration is not None:
            command.extend(["--declaration", str(declaration.expanduser())])
        elif route != ("llm", "add") and (binding := unique("--first-binding", args.first_binding)) is not None:
            command.extend(["--first-binding", str(binding.expanduser())])
        else:
            parser.error("--declaration is required")
        if route == ("llm", "add"):
            if args.set_active > 1:
                parser.error("duplicate option: --set-active")
            if args.set_active:
                command.append("--set-active")
    if route == ("llm", "update"):
        for option, values in (("--display-name", args.display_name), ("--notes", args.notes),
                               ("--priority", args.priority)):
            value = unique(option, values)
            if value is not None:
                command.extend([option, value])
        for option, count in (("--clear-display-name", args.clear_display_name),
                              ("--clear-notes", args.clear_notes)):
            if count > 1:
                parser.error("duplicate option: " + option)
            if count:
                command.append(option)
    json_output = not native_only and route != ("llm", "delete") and args.json
    if json_output:
        command.append("--json")
    if NATIVE_CONFIGURATION_ROUTES[route]:
        command.extend(["--timeout-seconds", str(args.timeout_seconds)])
    if route == ("llm", "delete"):
        command.append(args.endpoint_id)
    elif route == ("memory", "inspect") and args.name is not None:
        command.append(args.name)
    elif route == ("memory", "swap"):
        command.append(args.name)
    elif route in {("memory", "swap-status"), ("memory", "swap-cancel"), ("memory", "swap-resume")}:
        command.append(args.job_id)
    elif route == ("memory", "refresh-indexes"):
        if args.name is not None:
            command.append(args.name)
        command.extend(["--limit", str(args.limit)])
        if args.retry_failed:
            command.append("--retry-failed")
    elif route == ("memory", "embedding", "plan"):
        command.extend(["--patch-file", str(args.patch_file)])
    elif route in {("memory", "embedding", "migrate"), ("memory", "embedding", "resume")}:
        if route[-1] == "migrate":
            command.extend(["--patch-file", str(args.patch_file)])
        # Fixed built-in provider image, using this installation's actual
        # interpreter and package root. Preserve the venv launcher spelling.
        command.extend(["--batch-size", str(args.batch_size), "--python-executable",
                        str(Path(sys.executable).absolute()), "--python-import-root",
                        str(Path(__file__).resolve().parents[1])])
    elif route == ("llm", "list") and args.all:
        command.append("--all")
    elif route == ("core", "cache-reminder", "configure"):
        for option, value in (("--mode", args.mode), ("--lead-seconds", args.lead_seconds),
                              ("--min-prefix-tokens", args.min_prefix_tokens)):
            if value is not None:
                command.extend([option, str(value)])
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
