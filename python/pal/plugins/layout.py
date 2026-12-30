"""Host-side addresses and grants. Sidecars receive only their own state root."""
from __future__ import annotations

import os
from pathlib import Path
from typing import Any

PROTOCOL = "pal.sidecar.v1"
BASELINE = "pal.plugin-state.v1"
FIRST_PARTY = (
    "artifact", "bunshin", "checklist", "dreaming", "emotion", "lsp", "mcp",
    "proactive", "skill", "web_fetch", "web_search",
)
DEFAULT_LINKS = (
    ("skill", "lsp", "pal.declared-skills.v1"),
    ("skill", "mcp", "pal.declared-skills.v1"),
    ("skill", "web_fetch", "pal.declared-skills.v1"),
    ("skill", "remote", "pal.declared-skills.v1"),
    ("mcp", "artifact", "artifact.read.v1"),
    ("emotion", "st7789_face", "emotion.renderers.v1"),
    ("emotion", "desktop_avatar_emotion", "emotion.renderers.v1"),
    ("proactive", "bunshin", "workflows.scheduled.v1"),
    ("skill", "bunshin", "workflows.background.v1"),
    ("dreaming", "proactive", "schedule.silent.v1"),
)


def installed_root(root: Path, plugin: str) -> Path:
    """Select a private owner based on the cutover record, never on a socket."""
    private = Path(root) / "sidecars"
    if private.is_symlink():
        raise ValueError("Unexpected sidecar root link")
    ledger = private / "baseline.json"
    state = private / plugin
    if state.parent != private or plugin in (".", "..") or not plugin:
        raise ValueError("Invalid store owner")
    # A standalone owner can be installed without migrating a legacy root.
    # A committed full migration must never fall through to stale shared rows.
    if not os.path.lexists(ledger) and not os.path.lexists(state):
        return Path(root)
    if ((os.path.lexists(ledger) and (not ledger.is_file() or ledger.is_symlink()))
            or state.is_symlink() or not state.is_dir()):
        raise ValueError(f"Missing or unsafe private state for {plugin}")
    return state


def roster(providers: dict[str, dict], **actions: bool) -> dict[str, Any]:
    providers = {name: dict(policy) for name, policy in providers.items()}
    for name in ("st7789_face", "oled_status"):
        if name in providers:
            providers[name].setdefault("entry", "portal_host.py")
    for name, service, owner in (
        ("android_browser", "android.browser.v1", "channel.android_companion"),
        ("android_pairing", "android.pairing.v1", "channel.android_companion"),
        ("desktop_avatar_emotion", "avatar.display.v1", "channel.desktop_avatar"),
    ):
        if name in providers:
            providers[name].setdefault("on_request", {service: owner})
    if "bunshin" in providers:
        policy = providers["bunshin"]
        if actions.get("memory"):
            policy.setdefault("workflow_memory", True)
        if "proactive" in providers:
            policy.setdefault("scheduled_archive", True)
        for name, service in (("skill", "skill.inject.v1"), ("skill", "skill.role_view.v1"), ("web_search", "web.search.v1")):
            if name in providers:
                policy.setdefault("on_request", {}).setdefault(service, name)
    if "artifact" in providers:
        for name in ("web_fetch", "android_browser"):
            if name in providers:
                policy = providers[name]
                policy["on_request"] = {"artifact.image.v1": "artifact", **policy.get("on_request", {})}
    return {
        "protocol": PROTOCOL,
        "providers": providers,
        "channels": {"telegram": {"on_request": {"artifact.ingest.v1": "artifact"}}} if "artifact" in providers else {},
        "links": [
            {"consumer": consumer, "provider": provider, "service": service}
            for consumer, provider, service in DEFAULT_LINKS
            if consumer in providers and provider in providers
        ],
        **actions,
    }


def first_install(endpoints=()) -> dict[str, Any]:
    """Bind only configured HTTP models and their explicitly named credentials."""
    installed = roster({name: {} for name in FIRST_PARTY},
                       execution=True, management=True, memory=True, memory_writes=True)
    models = []
    variables = set()
    for entry in endpoints:
        if entry.transport != "http" or not entry.base_url.startswith(("https://", "http://")):
            continue
        if entry.auth_kind == "api_key_ref" and not entry.api_key:
            if not entry.credential_ref or not entry.credential_ref.isidentifier():
                continue
            variables.add(entry.credential_ref)
        elif entry.auth_kind not in ("api_key_ref", "local_provider_auth"):
            continue
        models.append(entry.endpoint_id)
    if models:
        installed["role_models"] = {"endpoints": models, "environment": sorted(variables)}
    return installed
