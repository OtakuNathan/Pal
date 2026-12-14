#!/usr/bin/env python3
"""Known production-source blockers for the Native Resident cutover.

This is a source admission check, not a full release certificate. It never
starts Pal, opens a runtime root, imports the application, or contacts a
provider. A successful source check is necessary but not sufficient: the
actual resident graph, state handoff, plugin boundaries, and acceptance
gates still need their own evidence.
"""
from __future__ import annotations

import argparse
import ast
from dataclasses import asdict, dataclass
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tomllib


ROOT = Path(__file__).resolve().parents[1]

RETIRED_HOST = (
    "bootstrap/service.py", "bootstrap/native_startup.py", "bootstrap/native_history.py",
    "bootstrap/native_passive.py", "bootstrap/native_persistence.py", "core/native_host.py",
    "core/agent_turn_runtime.py", "core/btw.py", "core/capabilities.py",
    "core/commands.py", "core/control_runtime.py", "core/dispatcher.py",
    "core/resident_agent_services.py", "core/runtime.py", "core/turn_executor.py",
    "core/turn_handler.py",
    "core/prompt_compiler.py", "core/prompt_debug_log.py", "core/tool_stagnation.py",
    "core/compaction_operation.py", "core/memory_maintenance.py", "core/interjection.py",
    "core/resident_control_delivery.py", "core/timers.py", "core/control_presentation.py",
    "core/artifact_lease.py", "core/control_handler.py", "core/control_requests.py",
    "core/module_lifecycle.py", "core/turn_state.py", "core/compaction_coordinator.py",
    "core/native_bridge.py", "core/native_control_admission.py", "core/native_control_requests.py",
    "core/native_control_transactions.py", "core/native_control_view.py", "core/native_effect_values.py",
    "core/native_effects.py", "core/native_event_owner.py", "core/native_foreground.py",
    "core/native_module_lifecycle.py", "core/native_module_publication.py", "core/native_module_roster.py",
    "core/native_profile.py", "core/native_timers.py",
    "core/native_btw.py", "core/debug_dump.py", "runtime_app.py", "tool_efficiency_benchmark.py",
    "llm/commands.py", "llm/control.py", "llm/control_presentation.py",
)

RETIRED_ROLE = (
    "runner_components/runtime_build.py", "llm_semantic_proxy.py", "llm_semantic_client.py", "llm_transport.py",
    "llm_admission.py", "llm_proxy.py", "llm_replay_authority.py", "manager_replay_ledger.py",
    "manager_replay_proofs.py", "native_role_endpoint_admission.py", "native_role_endpoint_view.py",
    "native_role_model_data.py", "native_role_request_admission.py", "native_role_settings.py",
    "semantic_identity.py", "semantic_metadata.py", "semantic_receipts.py", "semantic_request_policy.py",
)


def retired_wheel_members(names: set[str]) -> set[str]:
    """Use the same module inventory at the source and distribution boundaries."""
    retired = {"pal/" + path for path in RETIRED_HOST}
    retired.update("pal/bunshin/" + path for path in RETIRED_ROLE)
    return (retired & names) | {name for name in names if name.startswith("tests/legacy_host/")}


@dataclass(frozen=True)
class Probe:
    stage: str
    path: str
    owner: str
    symbols: tuple[str, ...]
    obligation: str


# Each probe identifies a real business-owner construction or known native
# launch seam. A symbol elsewhere (e.g. an independent legacy oracle) is not
# an admission failure. If a path is deliberately retired, the absence is
# recorded, not treated as proof of the replacement graph.
PROBES = (
    Probe("0/6", "python/pal/main.py", "main", ("select_native_module",),
          "Public native run must enter the independent native executable, not a Python host with a native extension."),
    Probe("0/6", "python/pal/main.py", "_launch_run", ("select_native_module",),
          "Public Native startup must not construct or drive the mixed Python resident."),
    Probe("0/6", "python/pal/native_launch.py", "launch", ("select_native_module", "run_foreground", "build_runtime_app"),
          "The independent executable handoff must not construct a Python resident on launch failure."),
    Probe("0/6", "python/pal/main.py", "*", ("build_runtime_app", "compose_runtime", "open_runtime", "run_foreground"),
          "No public CLI helper may reconstruct a Python resident."),
    Probe("0/6", "python/pal/bootstrap/__init__.py", "*", ("compose_runtime", "open_runtime", "NativeCoreHost"),
          "The bootstrap package must not open a mixed Python host."),
    Probe("6", "python/pal/bunshin/native_role.py", "role_command", ("MemoryService", "LLMRuntime", "build_runtime_app"),
          "The role command launches the common resident with one private root."),
    Probe("6", "python/pal/bunshin/role_root.py", "build_role_root", ("MemoryService", "LLMRuntime", "build_runtime_app"),
          "Root preparation must not instantiate a second resident."),
    Probe("6", "python/pal/bunshin/manager.py", "BunshinManager.__post_init__", ("NativeSemanticBroker.from_runtime_root", "LLMProxy"),
          "The Manager must not construct a second semantic or wire model service."),
    Probe("6", "python/pal/bunshin/manager.py", "*", ("LLMRuntime", "MemoryService", "DirectEndpointTransport"),
          "Manager-side model requests must share the native Model contract."),
    Probe("6", "python/pal/bunshin/host_web_runtime.py", "*", ("MainContext", "build_execution_runtime", "ModuleLifecycle"),
          "The Manager web broker needs only the admitted web plugin handlers, not a second execution graph."),
    Probe("6", "python/pal/eval_tools.py", "*", ("open_runtime", "build_runtime_app", "compose_runtime"),
          "The tools evaluation command must not reconstruct the whole Python resident."),
)

REMAINING_ACCEPTANCE = (
    "Actual installed native resident graph and loaded-image provenance",
    "Authenticated old checkpoint handoff with all declared domain owners",
    "Dual-track IR, stable cache prefix and independent legacy behavior parity",
    "Complete original-plan control, plugin, channel and process-boundary acceptance",
    "Native release/Lease/no-exception build, all required local regressions and TLC",
    "End-to-end Valgrind, comparable performance and exact release provenance",
)


@dataclass(frozen=True)
class Finding:
    stage: str
    path: str
    owner: str
    symbol: str
    line: int
    obligation: str


@dataclass(frozen=True)
class SourceAudit:
    entry: str | None
    blockers: tuple[Finding, ...]
    retired_or_changed_probes: tuple[str, ...]
    unreadable: tuple[str, ...]


def _name(node: ast.expr) -> str:
    if isinstance(node, ast.Name):
        return node.id
    if isinstance(node, ast.Attribute):
        parent = _name(node.value)
        return f"{parent}.{node.attr}" if parent else ""
    return ""


class _Calls(ast.NodeVisitor):
    """Scope-aware inventory; do not mistake comments or strings for calls."""

    def __init__(self) -> None:
        self.scope: list[str] = []
        self.calls: dict[str, list[tuple[str, int]]] = {}
        self.scopes: set[str] = set()
        self.aliases: list[dict[str, str]] = [{}]

    def visit_ImportFrom(self, node: ast.ImportFrom) -> None:
        for alias in node.names:
            if alias.asname:
                self.aliases[-1][alias.asname] = alias.name

    def visit_Import(self, node: ast.Import) -> None:
        for alias in node.names:
            if alias.asname:
                self.aliases[-1][alias.asname] = alias.name

    def _visit_scope(self, node: ast.AST, name: str) -> None:
        self.scope.append(name)
        self.aliases.append({})
        self.scopes.add(".".join(self.scope))
        self.generic_visit(node)
        self.aliases.pop()
        self.scope.pop()

    def visit_ClassDef(self, node: ast.ClassDef) -> None:
        self._visit_scope(node, node.name)

    def visit_FunctionDef(self, node: ast.FunctionDef) -> None:
        self._visit_scope(node, node.name)

    def visit_AsyncFunctionDef(self, node: ast.AsyncFunctionDef) -> None:
        self._visit_scope(node, node.name)

    def visit_Call(self, node: ast.Call) -> None:
        symbol = _name(node.func)
        head, dot, suffix = symbol.partition(".")
        resolved = next((scope[head] for scope in reversed(self.aliases) if head in scope), head)
        symbol = resolved + (dot + suffix if dot else "")
        # Match a fully qualified import's final component as well as its
        # local spelling. The probe remains scoped to the actual owner.
        self.calls.setdefault(".".join(self.scope), []).append((symbol, node.lineno))
        self.generic_visit(node)


def _matches(symbol: str, requested: str) -> bool:
    return symbol == requested or symbol.endswith("." + requested)


def audit_sources(root: Path) -> SourceAudit:
    blockers: list[Finding] = []
    missing: list[str] = []
    unreadable: list[str] = []
    entry: str | None = None
    try:
        project = tomllib.loads((root / "pyproject.toml").read_text(encoding="utf-8"))
        entry = project.get("project", {}).get("scripts", {}).get("pal")
        if not isinstance(entry, str) or not entry:
            entry = None
            unreadable.append("pyproject.toml: project.scripts.pal")
    except (OSError, UnicodeError, tomllib.TOMLDecodeError, AttributeError):
        unreadable.append("pyproject.toml: project.scripts.pal")

    for retired in RETIRED_HOST:
        path = "python/pal/" + retired
        if (root / path).exists():
            blockers.append(Finding("0/6", path, "<module>", Path(retired).stem, 1,
                                    "Retired mixed-host implementation reappeared in the production package."))

    for retired in RETIRED_ROLE:
        path = "python/pal/bunshin/" + retired
        if (root / path).exists():
            blockers.append(Finding("6", path, "<module>", Path(retired).stem, 1,
                                    "Retired Python role composition reappeared. Review its callers."))

    indexed: dict[str, _Calls | None] = {}
    for probe in PROBES:
        if probe.path not in indexed:
            try:
                tree = ast.parse((root / probe.path).read_text(encoding="utf-8"), filename=probe.path)
                visitor = _Calls()
                visitor.visit(tree)
                indexed[probe.path] = visitor
            except FileNotFoundError:
                indexed[probe.path] = None
            except (OSError, UnicodeError, SyntaxError):
                indexed[probe.path] = None
                unreadable.append(probe.path)
        visitor = indexed[probe.path]
        if visitor is None or (probe.owner != "*" and probe.owner not in visitor.scopes):
            missing.append(f"{probe.path}:{probe.owner}")
            continue
        for owner, calls in visitor.calls.items():
            if probe.owner not in ("*", owner):
                continue
            for name, line in calls:
                for symbol in probe.symbols:
                    if _matches(name, symbol):
                        blockers.append(Finding(probe.stage, probe.path, owner, symbol, line, probe.obligation))
    return SourceAudit(entry, tuple(blockers), tuple(dict.fromkeys(missing)), tuple(dict.fromkeys(unreadable)))


def artifact_evidence(binary: Path) -> dict:
    """Inspect the explicit private build artifact's help. No runtime starts."""
    if not binary.is_file():
        return {"status": "unavailable", "command": str(binary)}
    try:
        with binary.open("rb") as source:
            digest = hashlib.file_digest(source, "sha256").hexdigest()
        result = subprocess.run([str(binary.resolve()), "--help"], capture_output=True,
                                text=True, timeout=10, check=False)
    except (OSError, subprocess.TimeoutExpired, UnicodeError):
        return {"status": "unavailable", "command": str(binary)}
    # The independent bootstrap documents the actual supported subcommands.
    # Advertising the commands alone cannot prove the full owner graph.
    commands = []
    for line in result.stdout.splitlines():
        marker = line.find("pal-native ")
        if marker >= 0:
            words = line[marker:].split()
            if len(words) >= 2 and not words[1].startswith("-"):
                commands.append(words[1])
    return {"status": "observed" if result.returncode == 0 and commands else "unavailable",
            "command": str(binary.resolve()), "sha256": digest, "help_exit": result.returncode,
            "commands": sorted(set(commands)), "resident_run_advertised": "run" in commands,
            "tools_eval_advertised": "eval-tools" in commands}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=ROOT, help="source checkout, never an installed runtime root")
    parser.add_argument("--native-binary", type=Path, help="explicit private native build artifact (optional --help inspection)")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args(argv)
    result = audit_sources(args.root.resolve())
    artifact = artifact_evidence(args.native_binary) if args.native_binary else {"status": "not_provided"}
    refusal = bool(result.blockers or result.unreadable)
    if artifact["status"] != "not_provided":
        refusal |= (artifact["status"] != "observed" or not artifact.get("resident_run_advertised")
                    or not artifact.get("tools_eval_advertised"))
    inconclusive = bool(result.retired_or_changed_probes or result.entry != "pal.main:main")
    state = "refused" if refusal else "inconclusive" if inconclusive else "no_known_blockers"
    report = {"source_gate": state,
              "release_ready": False, "entry": result.entry,
              "blockers": [asdict(item) for item in result.blockers],
              "retired_or_changed_probes": result.retired_or_changed_probes,
              "unreadable": result.unreadable, "artifact": artifact,
              "remaining_acceptance": REMAINING_ACCEPTANCE}
    if args.json:
        print(json.dumps(report, indent=2, ensure_ascii=False))
    else:
        print(f"Native source gate: {report['source_gate']}; release acceptance not certified")
        print(f"Public entry: {result.entry or 'unverified'}")
        for item in result.blockers:
            print(f"  [{item.stage}] {item.path}:{item.line} {item.owner}: {item.symbol}")
        for item in result.unreadable:
            print(f"  unreadable: {item}")
        for item in result.retired_or_changed_probes:
            print(f"  changed/missing probe (replacement unverified): {item}")
        if artifact["status"] != "not_provided":
            print(f"Artifact help: {artifact['status']}; commands={', '.join(artifact.get('commands', ()))}")
        print("Actual full resident and release acceptance still require independent evidence.")
    return 1 if refusal else 2 if inconclusive else 0


if __name__ == "__main__":
    sys.exit(main())
