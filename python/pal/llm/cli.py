from __future__ import annotations

import argparse
import getpass
import json
import sys
from contextlib import closing, contextmanager, ExitStack
from pathlib import Path

from pal.cli_paths import default_runtime_root, RUNTIME_ROOT_HELP, RUNTIME_ROOT_HINT
from pal.cli_arguments import configure_native_configuration_arguments
from typing import Any, Iterator

from pal.foundation import PalV2Database
from pal.llm.credentials import LLMCredentialResolver
from pal.llm.cache_capabilities import PromptCacheDialect
from pal.llm.ir import WireShape
from pal.llm.endpoint_spec import validate_thinking_levels
from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
from pal.llm.schema import assert_llm_endpoint_schema_current
from pal.llm.endpoint_identity import canonical_endpoint_id, bind_endpoint_identity
import sqlite3
from pal.llm.secret_store import EncryptedFileSecretStore


_DEEPSEEK_ANTHROPIC_BASE_URL = "https://api.deepseek.com/anthropic"
_OPENAI_BASE_URL = "https://api.openai.com/v1"
_OPENROUTER_BASE_URL = "https://openrouter.ai/api/v1"
_EXACT_MODEL_ENDPOINT_DEFAULTS: dict[str, dict[str, Any]] = {
    "gpt-6-astra": {
        "provider": "openai",
        "display_name": "GPT-6 Astra",
        "wire_shape": WireShape.OPENAI_RESPONSE.value,
        "base_url": _OPENAI_BASE_URL,
        "context_window": 1_050_000,
        "max_output_tokens": 128_000,
        "thinking_levels": ["low", "medium", "high", "xhigh", "max"],
        "default_thinking_level": "medium",
        "supports_vision": True,
        "capabilities": {
            "unsupported_request_parameters": [
                "temperature",
                "top_p",
                "top_logprobs",
            ],
        },
        "notes": (
            "Official OpenAI Responses profile; disabled deployments can be "
            "prepared before GPT-6 Astra API access is granted."
        ),
    },
    "openai/gpt-6-astra": {
        "provider": "openrouter",
        "display_name": "GPT-6 Astra (OpenRouter)",
        "wire_shape": WireShape.OPENAI_RESPONSE.value,
        "base_url": _OPENROUTER_BASE_URL,
        "context_window": 1_050_000,
        "max_output_tokens": 128_000,
        "thinking_levels": ["low", "medium", "high", "xhigh", "max"],
        "default_thinking_level": "medium",
        "supports_vision": True,
        "capabilities": {
            "unsupported_request_parameters": [
                "temperature",
                "top_p",
                "top_logprobs",
            ],
        },
        "notes": (
            "OpenRouter Responses profile for GPT-6 Astra. Prompts above "
            "272k tokens enter OpenRouter's higher pricing tier."
        ),
    },
}


def configure_llm_parser(parser: argparse.ArgumentParser) -> None:
    parser.epilog = (
        "examples:\n"
        "  pal llm list\n"
        "  pal llm add --provider deepseek --model-id deepseek-v4-pro --store-api-key --set-active\n"
        "  pal llm add --provider openai --model-id gpt-6-astra --api-key-env OPENAI_API_KEY --no-enabled\n"
        "  pal llm delete deepseek-deepseek-v4-pro\n"
        "Native standalone configuration:\n"
        "  pal llm add --declaration endpoint.json\n"
        "  pal llm check-replacement --declaration endpoint.json\n"
        "  pal llm replace --declaration endpoint.json\n"
        "  pal llm update endpoint-id --display-name 'Display name'"
    )
    parser.formatter_class = argparse.RawDescriptionHelpFormatter
    commands = parser.add_subparsers(dest="llm_command", required=True)

    probe = commands.add_parser(
        "probe-compatibility", allow_abbrev=False,
        help="Preview directional replay checks (live checks cost money)",
        description="Inspect saved evidence for one direction. No requests unless --accept-cost is set. Saved checks and declarations inform switching at the next catalogue publication.",
    )
    probe.add_argument("--runtime-root", type=Path, default=default_runtime_root(), help=RUNTIME_ROOT_HELP)
    probe.add_argument("--from", dest="source", required=True, help="Exact source endpoint ID")
    probe.add_argument("--to", dest="target", required=True, help="Exact target endpoint ID")
    probe.add_argument("--capability", choices=("history", "reasoning", "compaction", "all"), default="all")
    action = probe.add_mutually_exclusive_group()
    action.add_argument("--accept-cost", action="store_true",
                        help="Send billable synthetic requests to both endpoints and save evidence")
    action.add_argument("--declare", choices=("supported", "unsupported", "unknown"),
                        help="Record an offline declaration for one capability")
    probe.add_argument("--evidence", choices=("user", "provider"), help="Source of --declare")

    list_parser = commands.add_parser("list", help="List configured LLM endpoints")
    configure_native_configuration_arguments(list_parser, ("llm", "list"))

    add_parser = commands.add_parser("add", help="Add an LLM endpoint")
    _add_runtime_root(add_parser)
    add_parser.add_argument("--model-id", required=True)
    add_parser.add_argument("--provider", required=True)
    add_parser.add_argument("--display-name", default=None)
    add_parser.add_argument("--wire-shape", choices=tuple(item.value for item in WireShape), default=None)
    add_parser.add_argument("--transport", choices=("http", "websocket"), default=None)
    add_parser.add_argument("--base-url", default=None)
    add_parser.add_argument("--allow-long-context-pricing", action=argparse.BooleanOptionalAction, default=None,
                            help="Allow requests above the verified standard input price tier")
    add_parser.add_argument("--compaction-strategy", choices=("auto", "semantic_checkpoint", "openai_responses"), default=None)
    add_parser.add_argument("--continuation-mode", choices=("auto", "full"), default=None)
    add_parser.add_argument("--instruction-mode", choices=("auto", "chronological", "turn_scoped", "interaction"), default=None,
                            help="Scoped instructions: automatic protocol-native carrier, legacy chronological, verified Claude turn scope, or Gemini root interaction scope")
    add_parser.add_argument("--cache-mode", choices=("implicit", "hybrid", "explicit"), default=None,
                            help="Cache policy: automatic, fixed anchors plus automatic, or rolling explicit anchors")
    add_parser.add_argument("--cache-protocol", choices=("general", *(item.value for item in PromptCacheDialect)),
                            default=None, help="Declare endpoint cache capabilities; general sends no cache controls")
    add_parser.add_argument("--cache-reminder-ttl-seconds", type=_positive_int, default=None,
                            help="Estimated cache lifetime for local reminders")
    add_parser.add_argument(
        "--auth-kind",
        choices=("api_key_ref", "oauth", "local_provider_auth"),
        default=None,
    )
    add_parser.add_argument("--credential-ref", default=None)
    add_parser.add_argument(
        "--api-key-env",
        default=None,
        metavar="ENV_VAR",
        help="Resolve the API key from this environment variable",
    )
    key_input = add_parser.add_mutually_exclusive_group()
    key_input.add_argument(
        "--store-api-key",
        action="store_true",
        help="Prompt securely and store the API key in runtime-root/secrets.json",
    )
    key_input.add_argument(
        "--api-key-stdin",
        action="store_true",
        help="Read the API key from stdin and store it; never place secrets in argv",
    )
    add_parser.add_argument("--physical-context-window", type=_positive_int, default=None,
                            help="Deployment capacity shared by input and output tokens")
    add_parser.add_argument("--context-window", type=_positive_int, default=None)
    add_parser.add_argument("--max-output-tokens", type=_positive_int, default=None)
    add_parser.add_argument(
        "--thinking-levels",
        default=None,
        metavar="LEVELS",
        help="Comma-separated provider-supported levels, for example off,high,max",
    )
    add_parser.add_argument("--default-thinking-level", default=None)
    add_parser.add_argument("--priority", type=int, default=None)
    add_parser.add_argument("--tools", action=argparse.BooleanOptionalAction, default=None)
    add_parser.add_argument("--streaming", action=argparse.BooleanOptionalAction, default=None)
    add_parser.add_argument("--vision", action=argparse.BooleanOptionalAction, default=None)
    add_parser.add_argument("--enabled", action=argparse.BooleanOptionalAction, default=None)
    add_parser.add_argument("--notes", default=None)
    add_parser.add_argument(
        "--replace",
        action="store_true",
        help="Update an existing endpoint; omitted fields retain their current values",
    )
    add_parser.add_argument("--set-active", action="store_true", help="Use this endpoint for future turns")

    migration = commands.add_parser("migrate-ids", help="Migrate endpoint identity while Pal is stopped")
    _add_runtime_root(migration)
    migration.add_argument("--dry-run", action="store_true")
    migration.add_argument("--keep", action="append", default=[], metavar="OLD_ID")

    delete_parser = commands.add_parser(
        "delete",
        help="Delete an LLM endpoint",
        description=(
            "Delete exactly one configured LLM endpoint. Its per-endpoint thinking "
            "selection is removed, but shared credential material is preserved."
        ),
    )
    configure_native_configuration_arguments(delete_parser, ("llm", "delete"))


def run_llm_cli(args: argparse.Namespace) -> int:
    runtime_root = Path(args.runtime_root).expanduser().resolve()
    try:
        if args.llm_command == "probe-compatibility":
            from pal.llm.compatibility_probe import run_probe
            return run_probe(runtime_root, args)
        if args.llm_command == "migrate-ids":
            from pal.wizard.endpoint_migration import migrate_runtime_endpoint_ids
            result = migrate_runtime_endpoint_ids(runtime_root, dry_run=args.dry_run, keep=tuple(args.keep))
            print(json.dumps(result, ensure_ascii=False, indent=2))
            return 0
        with _open_runtime_database(runtime_root) as database:
            if args.llm_command == "list":
                return _run_list(args)
            if args.llm_command == "add":
                with ExitStack() as guards, database.transaction():
                    return _run_add(args, runtime_root, guards)
            if args.llm_command == "delete":
                with database.transaction():
                    return _run_delete(args)
    except (OSError, RuntimeError, ValueError) as exc:
        print(f"pal llm: {exc}", file=sys.stderr)
        return 2
    return 2


def _run_list(args: argparse.Namespace) -> int:
    repository = LLMEndpointRepository()
    endpoints = repository.list_all() if args.all else repository.list_enabled()
    active_endpoint_id = RuntimeSettingRepository().get_active_llm_endpoint_id()
    rows = [_endpoint_payload(endpoint, active_endpoint_id=active_endpoint_id) for endpoint in endpoints]
    if args.json:
        print(json.dumps({"active_endpoint_id": active_endpoint_id, "items": rows}, ensure_ascii=False, indent=2))
        return 0
    if not rows:
        print("No configured LLM endpoints.")
        return 0
    headers = ("ACTIVE", "ENDPOINT", "MODEL", "PROVIDER", "SHAPE", "TRANSPORT", "PRIORITY", "ENABLED")
    values = [
        (
            "*" if row["active"] else "",
            row["endpoint_id"],
            row["model_id"],
            row["provider"],
            row["wire_shape"],
            row["transport"],
            str(row["priority"]),
            "yes" if row["enabled"] else "no",
        )
        for row in rows
    ]
    widths = [max(len(headers[index]), *(len(row[index]) for row in values)) for index in range(len(headers))]
    print("  ".join(headers[index].ljust(widths[index]) for index in range(len(headers))).rstrip())
    print("  ".join("-" * width for width in widths).rstrip())
    for row in values:
        print("  ".join(row[index].ljust(widths[index]) for index in range(len(row))).rstrip())
    return 0


def _run_add(args: argparse.Namespace, runtime_root: Path, guards: ExitStack) -> int:
    repository = LLMEndpointRepository()
    provider = args.provider
    model_id = args.model_id
    endpoint_id = canonical_endpoint_id(provider, model_id)
    existing = repository.get(endpoint_id)
    if args.replace and existing is None:
        raise ValueError(f"endpoint {endpoint_id!r} does not exist")
    if existing is not None and not args.replace:
        raise ValueError(f"endpoint {endpoint_id!r} already exists; pass --replace to update it")

    model_defaults = _model_endpoint_defaults(model_id)
    requested_provider = provider
    requested_shape = _option(args.wire_shape, existing, "wire_shape", "")
    requested_base_url = _option(args.base_url, existing, "base_url", "")
    provider, wire_shape, base_url = _endpoint_identity_defaults(
        provider=requested_provider,
        model_id=model_id,
        wire_shape=requested_shape,
        base_url=requested_base_url,
    )
    auth_kind = _option(args.auth_kind, existing, "auth_kind", "oauth" if provider == "chatgpt" else "api_key_ref")
    credential_ref = str(
        args.api_key_env
        or _option(args.credential_ref, existing, "credential_ref", f"{endpoint_id}:api-key")
    ).strip()
    if auth_kind == "oauth" and (args.store_api_key or args.api_key_stdin or args.api_key_env):
        raise ValueError("OAuth accounts must use their saved credential reference, not an API key")
    if auth_kind != "local_provider_auth" and not credential_ref:
        raise ValueError("credential_ref is required unless auth-kind is local_provider_auth")

    levels = _thinking_levels(
        args.thinking_levels,
        existing=existing,
        model_id=model_id,
        wire_shape=wire_shape,
    )
    default_level = str(
        args.default_thinking_level
        or _existing_value(existing, "default_thinking_level", "")
        or model_defaults.get("default_thinking_level")
        or ("high" if "high" in levels else levels[0])
    ).strip().lower()
    if default_level not in levels:
        raise ValueError(
            f"default thinking level {default_level!r} is not in configured levels: {', '.join(levels)}"
        )

    supports_tools = _bool_option(args.tools, existing, "supports_tools", True)
    supports_streaming = _bool_option(args.streaming, existing, "supports_streaming", True)
    supports_vision = _bool_option(
        args.vision,
        existing,
        "supports_vision",
        bool(model_defaults.get("supports_vision", False)),
    )
    enabled = _bool_option(args.enabled, existing, "enabled", True)
    same_model = existing is not None and str(existing.model_id) == str(model_id)
    capabilities = (
        dict(_existing_value(existing, "capabilities_blob", {}) or {})
        if same_model
        else {}
    )
    if args.continuation_mode is not None:
        capabilities["continuation_mode"] = args.continuation_mode
    if args.instruction_mode is not None:
        capabilities["request_instruction_mode"] = args.instruction_mode
    if args.physical_context_window is not None:
        capabilities["physical_context_window"] = args.physical_context_window
    if args.allow_long_context_pricing is not None:
        capabilities["allow_long_context_pricing"] = args.allow_long_context_pricing
    if args.compaction_strategy is not None:
        capabilities["compaction_strategy"] = args.compaction_strategy
    for name, value in dict(model_defaults.get("capabilities") or {}).items():
        capabilities[name] = value
    payload = {
        "endpoint_id": endpoint_id,
        "provider": provider,
        "model_id": model_id,
        "display_name": _option(
            args.display_name,
            existing,
            "display_name",
            model_defaults.get("display_name", endpoint_id),
        ),
        "wire_shape": wire_shape,
        "transport": _option(args.transport, existing, "transport", "http"),
        "base_url": base_url,
        "auth_kind": auth_kind,
        "credential_ref": credential_ref,
        "context_window": _option(
            args.context_window,
            existing,
            "context_window",
            model_defaults.get("context_window"),
        ),
        "max_output_tokens": _option(
            args.max_output_tokens,
            existing,
            "max_output_tokens",
            model_defaults.get("max_output_tokens"),
        ),
        "thinking_levels_blob": levels,
        "default_thinking_level": default_level,
        "supports_tools": supports_tools,
        "supports_streaming": supports_streaming,
        "supports_vision": supports_vision,
        "input_modalities_blob": ["text", "image"] if supports_vision else ["text"],
        "output_modalities_blob": list(_existing_value(existing, "output_modalities_blob", ["text"]) or ["text"]),
        "priority": int(_option(args.priority, existing, "priority", 0)),
        "enabled": enabled,
        "capabilities_blob": capabilities,
        "notes": _option(
            args.notes,
            existing,
            "notes",
            model_defaults.get("notes", "Configured via pal llm add."),
        ),
    }
    cache_options = {
        key: value for key, value in (
            ("mode", args.cache_mode), ("protocol", args.cache_protocol),
            ("reminder_ttl_seconds", args.cache_reminder_ttl_seconds),
        ) if value is not None
    }
    if cache_options:
        from pal.llm.cache_policy import validate_cache_policy
        from pal.llm.shapes.base import ShapeContext
        capabilities["prompt_cache"] = {
            **dict(capabilities.get("prompt_cache") or {}),
            **cache_options,
        }
        if args.cache_mode is not None:
            capabilities["prompt_cache"]["enabled"] = True
        validate_cache_policy(ShapeContext(
            WireShape(wire_shape), endpoint_id, model_id, provider_id=provider,
            base_url=base_url, capabilities=capabilities,
        ))
    payload = bind_endpoint_identity(payload)
    from pal.wizard.endpoint_migration import endpoint_replacement_guard
    guards.enter_context(endpoint_replacement_guard(runtime_root, existing, payload))
    endpoint = repository.upsert(**payload)
    _store_api_key_if_requested(args, runtime_root, endpoint)
    if args.set_active:
        if not endpoint.enabled:
            raise ValueError("a disabled endpoint cannot be set active")
        RuntimeSettingRepository().set_active_llm_endpoint_id(endpoint.endpoint_id)
    action = "updated" if existing is not None else "added"
    print(
        f"LLM endpoint {endpoint.endpoint_id!r} {action}: "
        f"{endpoint.model_id} via {endpoint.provider}/{endpoint.wire_shape}"
    )
    if args.set_active:
        print("Active endpoint updated.")
    print("A running Pal can load the change with /refresh_llm_endpoint; a new process loads it automatically.")
    return 0


def _run_delete(args: argparse.Namespace) -> int:
    repository = LLMEndpointRepository()
    settings = RuntimeSettingRepository()
    endpoint_id = str(args.endpoint_id or "").strip()
    if not endpoint_id:
        raise ValueError("endpoint_id must be non-empty")
    endpoint = repository.get(endpoint_id)
    if endpoint is None:
        raise ValueError(f"endpoint {endpoint_id!r} does not exist")

    was_active = settings.get_active_llm_endpoint_id() == endpoint_id
    if not repository.delete(endpoint_id):
        raise RuntimeError(f"endpoint {endpoint_id!r} could not be deleted")
    settings.delete_think_level(endpoint_id)

    if was_active:
        settings.delete_active_llm_endpoint_id()
    print(f"LLM endpoint {endpoint_id!r} deleted. Stored credential material was preserved.")
    if was_active:
        print("The active endpoint was cleared. Select another endpoint explicitly with /model.")
    print("A running Pal can load the change with /refresh_llm_endpoint; a new process loads it automatically.")
    return 0


@contextmanager
def _open_runtime_database(runtime_root: Path) -> Iterator[PalV2Database]:
    db_path = runtime_root / "pal.sqlite3"
    if not db_path.is_file():
        raise FileNotFoundError(f"Pal runtime database does not exist: {db_path}. {RUNTIME_ROOT_HINT}")
    from pal.wizard.endpoint_migration import assert_no_pending_endpoint_migration
    assert_no_pending_endpoint_migration(runtime_root)
    with closing(sqlite3.connect(db_path.resolve().as_uri() + "?mode=ro", uri=True)) as connection:
        assert_llm_endpoint_schema_current(connection)
    database = PalV2Database(db_path)
    database.initialize((LLMEndpointModel, PalRuntimeSettingModel))
    try:
        yield database
    finally:
        database.close()


def _store_api_key_if_requested(
    args: argparse.Namespace,
    runtime_root: Path,
    endpoint: LLMEndpointModel,
) -> None:
    secret = ""
    if args.store_api_key:
        secret = getpass.getpass("API key: ").strip()
    elif args.api_key_stdin:
        secret = sys.stdin.read().strip()
    if not secret:
        if args.store_api_key or args.api_key_stdin:
            raise ValueError("API key input was empty")
        return
    store = EncryptedFileSecretStore(runtime_root / "secrets.json")
    ref = LLMCredentialResolver(secret_store=store).secret_ref_for_endpoint(endpoint)
    if ref is None:
        raise ValueError("the endpoint does not define a credential reference")
    store.set_secret(ref, secret)


def _endpoint_identity_defaults(
    *,
    provider: str,
    model_id: str,
    wire_shape: str,
    base_url: str,
) -> tuple[str, str, str]:
    normalized_model = str(model_id or "").strip()
    normalized_provider = str(provider or "").strip().lower()
    normalized_shape = str(wire_shape or "").strip()
    normalized_url = str(base_url or "").strip()
    model_defaults = _model_endpoint_defaults(normalized_model)
    deepseek = normalized_provider == "deepseek"
    google_base = "https://generativelanguage.googleapis.com/v1beta"
    if normalized_provider == "chatgpt":
        normalized_shape = normalized_shape or "openai_response"
        normalized_url = normalized_url or _OPENAI_BASE_URL
    if not normalized_shape and normalized_provider == "google" and normalized_url.rstrip("/") in {"", google_base}:
        normalized_shape = WireShape.GEMINI_INTERACTIONS.value
    if normalized_shape == WireShape.GEMINI_INTERACTIONS.value:
        normalized_provider = normalized_provider or "google"
        if not normalized_url or normalized_url.rstrip("/") == google_base + "/openai":
            normalized_url = google_base
    elif deepseek:
        normalized_shape = normalized_shape or WireShape.ANTHROPIC_MESSAGES.value
        normalized_url = normalized_url or _DEEPSEEK_ANTHROPIC_BASE_URL
    else:
        normalized_shape = normalized_shape or str(
            model_defaults.get("wire_shape")
            or WireShape.OPENAI_COMPLETION.value
        )
        if not normalized_url:
            normalized_url = (
                "https://api.anthropic.com"
                if normalized_shape == WireShape.ANTHROPIC_MESSAGES.value
                else _OPENROUTER_BASE_URL if normalized_provider == "openrouter"
                else str(model_defaults.get("base_url") or _OPENAI_BASE_URL)
            )
    WireShape(normalized_shape)
    if not normalized_model:
        raise ValueError("model_id must be non-empty")
    if not normalized_url:
        raise ValueError("base_url must be non-empty")
    return normalized_provider, normalized_shape, normalized_url


def _thinking_levels(
    raw: str | None, *, existing: LLMEndpointModel | None, model_id: str, wire_shape: str,
) -> list[str]:
    model_defaults = _model_endpoint_defaults(model_id)
    if raw is not None:
        candidates = [item.strip().lower() for item in str(raw).split(",")]
    elif existing is not None:
        candidates = [str(item).strip().lower() for item in (existing.thinking_levels_blob or ())]
    elif wire_shape == WireShape.GEMINI_INTERACTIONS.value:
        candidates = ["low", "medium", "high"]
    elif str(model_id).lower().startswith("deepseek-v4-"):
        candidates = ["off", "high", "max"]
    elif model_defaults.get("thinking_levels"):
        candidates = list(model_defaults["thinking_levels"])
    else:
        candidates = ["off"]
    return list(validate_thinking_levels(candidates, wire_shape=wire_shape))


def _endpoint_payload(endpoint: LLMEndpointModel, *, active_endpoint_id: str | None) -> dict[str, Any]:
    return {
        "endpoint_id": endpoint.endpoint_id,
        "model_id": endpoint.model_id,
        "provider": endpoint.provider,
        "display_name": endpoint.display_name,
        "wire_shape": endpoint.wire_shape,
        "transport": endpoint.transport,
        "base_url": endpoint.base_url,
        "context_window": endpoint.context_window,
        "max_output_tokens": endpoint.max_output_tokens,
        "thinking_levels": list(endpoint.thinking_levels_blob or ()),
        "default_thinking_level": endpoint.default_thinking_level,
        "supports_tools": bool(endpoint.supports_tools),
        "supports_streaming": bool(endpoint.supports_streaming),
        "supports_vision": bool(endpoint.supports_vision),
        "priority": int(endpoint.priority),
        "enabled": bool(endpoint.enabled),
        "active": endpoint.endpoint_id == active_endpoint_id,
        "capabilities": dict(endpoint.capabilities_blob or {}),
    }


def _model_endpoint_defaults(model_id: str) -> dict[str, Any]:
    return dict(
        _EXACT_MODEL_ENDPOINT_DEFAULTS.get(str(model_id or "").strip().lower(), {})
    )


def _add_runtime_root(parser: argparse.ArgumentParser) -> None:
    parser.add_argument(
        "--runtime-root",
        type=Path,
        default=default_runtime_root(),
        help=RUNTIME_ROOT_HELP,
    )


def _existing_value(existing: LLMEndpointModel | None, field_name: str, fallback: Any) -> Any:
    return getattr(existing, field_name, fallback) if existing is not None else fallback


def _option(value: Any, existing: LLMEndpointModel | None, field_name: str, fallback: Any) -> Any:
    return value if value is not None else _existing_value(existing, field_name, fallback)


def _bool_option(value: bool | None, existing: LLMEndpointModel | None, field_name: str, fallback: bool) -> bool:
    return bool(value if value is not None else _existing_value(existing, field_name, fallback))


def _positive_int(value: str) -> int:
    parsed = int(value)
    if parsed <= 0:
        raise argparse.ArgumentTypeError("must be a positive integer")
    return parsed
