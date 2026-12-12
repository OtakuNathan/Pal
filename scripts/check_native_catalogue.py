"""Check installed endpoint admission using a disposable native database.

The source catalogue is read-only. Never read a credential reference or
copy a secret store. The candidate CLI receives only synthetic references.
A wizard preview is a separate experiment and cannot clear a failed gate.
"""
from __future__ import annotations

import argparse
from contextlib import closing
import json
from pathlib import Path
import sqlite3
import subprocess
from tempfile import TemporaryDirectory


def enabled_declarations(root: Path) -> list[dict]:
    uri = (root.resolve() / "pal.sqlite3").as_uri() + "?mode=ro"
    with closing(sqlite3.connect(uri, uri=True)) as db:
        db.row_factory = sqlite3.Row
        rows = [dict(row) for row in db.execute("""
            SELECT endpoint_id, provider, model_id, display_name, wire_shape, transport,
                   base_url, auth_kind, context_window, max_output_tokens, thinking_levels_blob,
                   default_thinking_level, supports_tools, supports_streaming, supports_vision,
                   input_modalities_blob, output_modalities_blob, priority, enabled, capabilities_blob, notes
            FROM llm_endpoints WHERE enabled=1 ORDER BY provider, model_id, endpoint_id
        """)]
    for row in rows:
        for field in ("capabilities_blob", "thinking_levels_blob", "input_modalities_blob", "output_modalities_blob"):
            row[field] = json.loads(row[field])
        for field in ("enabled", "supports_streaming", "supports_tools", "supports_vision"):
            if row[field] not in (0, 1):
                raise ValueError(f"invalid persisted boolean in {field}")
            row[field] = bool(row[field])
        row["credential_ref"] = "pal.chatgpt:oaiapp_test" if row["auth_kind"] == "oauth" else "PAL_FINAL_MATRIX_FIXTURE_KEY"
    if not rows:
        raise ValueError("No enabled endpoints to verify")
    return rows


def preview(row: dict) -> dict:
    from pal.wizard.prompts import WizardLLMEndpoint, native_binding_choices, with_native_binding

    if "native_model" in row["capabilities_blob"]:
        return row
    endpoint = WizardLLMEndpoint(
        **{name: row[name] for name in (
            "endpoint_id", "provider", "model_id", "wire_shape", "base_url", "transport", "auth_kind",
            "context_window", "max_output_tokens", "default_thinking_level", "supports_tools",
            "supports_streaming", "supports_vision", "priority", "capabilities_blob",
        )},
        thinking_levels=row["thinking_levels_blob"], api_key=None,
    )
    bound = with_native_binding(endpoint, native_binding_choices(endpoint)[0])
    return {**row, "capabilities_blob": bound.capabilities_blob}


def audit(binary: Path, rows: list[dict], *, suggest: bool = False) -> bool:
    label = "WIZARD PREVIEW" if suggest else "PERSISTED BINDINGS"
    with TemporaryDirectory(prefix="pal-admission-") as directory:
        root = Path(directory)
        subprocess.run([binary, "init-storage", "--runtime-root", root], check=True, capture_output=True, timeout=30)
        candidate = root / "candidate.json"
        passed = 0
        for index, row in enumerate(rows, 1):
            item = preview(row) if suggest else row
            candidate.write_text(json.dumps(item, allow_nan=False), encoding="utf-8")
            result = subprocess.run(
                [binary, "llm", "add", "--declaration", candidate, "--runtime-root", root],
                text=True, capture_output=True, timeout=30,
            )
            if result.returncode == 0:
                passed += 1
                continue
            # Keep opaque endpoint data out of diagnostics.
            outcome = json.loads(result.stderr.strip().removeprefix("pal-native llm: "))
            state = "declared" if "native_model" in item["capabilities_blob"] else "undeclared"
            diagnostic = {key: value for key, value in outcome.items()
                          if key in ("stage", "extent", "field") or type(value) in (bool, int)}
            print(label, index, row["wire_shape"], state, json.dumps(diagnostic))
            if outcome["extent"] or outcome["root_cleanup"] or outcome["package_cleanup"]:
                raise RuntimeError("Native catalogue admission did not settle cleanly")
    print(f"{label} {passed}/{len(rows)}")
    return bool(rows) and passed == len(rows)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-root", required=True, type=Path)
    parser.add_argument("--native-binary", required=True, type=Path)
    parser.add_argument("--preview-wizard", action="store_true")
    args = parser.parse_args()
    rows = enabled_declarations(args.runtime_root)
    binary = args.native_binary.absolute()
    accepted = audit(binary, rows)
    if args.preview_wizard:
        audit(binary, rows, suggest=True)
    return 0 if accepted else 1


if __name__ == "__main__":
    raise SystemExit(main())
