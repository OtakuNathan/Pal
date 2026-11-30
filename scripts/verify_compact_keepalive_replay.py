#!/usr/bin/env python3
"""Bounded paid Responses probe: replay real reasoning before/after native compact.

Uses an isolated synthetic prefix and the selected configured API endpoint.
Never reads resident history or changes runtime settings. At most 12 calls;
no paid retries, TTL wait, or output from the probe is installed into L1.
"""
from __future__ import annotations

import argparse
import contextlib
import json
import sqlite3
import time
from collections import Counter
from pathlib import Path
from uuid import uuid4

from pal.llm.credentials import LLMCredentialResolver
from pal.llm.cache_keepalive import complete_usage
from pal.llm.endpoint_factory import build_default_endpoint_invoker
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.model_adapter import supports_native_compaction
from pal.llm.response_evidence import WireResponseEvidence
from pal.llm.secret_store import EncryptedFileSecretStore
from pal.llm.shapes.base import EncodedRequest
from pal.llm.transport_contracts import EncodedTransportRequest
from pal.shared.json_values import thaw_json


class ProbeError(RuntimeError):
    """A controlled message with no provider request or secret values."""


def _endpoint(root: Path, endpoint_id: str) -> LLMEndpointSpec:
    with contextlib.closing(sqlite3.connect((root / "pal.sqlite3").resolve().as_uri() + "?mode=ro", uri=True)) as db:
        db.row_factory = sqlite3.Row
        row = db.execute("SELECT * FROM llm_endpoints WHERE endpoint_id=? AND enabled=1", (endpoint_id,)).fetchone()
    if row is None:
        raise ProbeError("Configured enabled endpoint not found")
    values = dict(row)
    for name in ("capabilities_blob", "thinking_levels_blob", "input_modalities_blob", "output_modalities_blob"):
        if isinstance(values.get(name), str):
            values[name] = json.loads(values[name])
    spec = LLMEndpointSpec.from_value(values)
    if not supports_native_compaction(spec):
        raise ProbeError("Probe requires a verified official OpenAI HTTP native-compact route")
    return spec


def _message(role: str, content: str, *, marked: bool = True) -> dict:
    block = {"type": "input_text", "text": content}
    if marked:
        block["prompt_cache_breakpoint"] = {"mode": "explicit"}
    return {"role": role, "content": [block]}


def _has_reasoning(output: list[dict]) -> bool:
    return any(item.get("type") == "reasoning" and item.get("encrypted_content") for item in output)


def probe(root: Path, endpoint_id: str) -> bool:
    spec = _endpoint(root, endpoint_id)
    invoker = build_default_endpoint_invoker(runtime_root=root, credentials=LLMCredentialResolver(
        secret_store=EncryptedFileSecretStore(root / "secrets.json")))
    key = "pal-compact-replay-probe-" + uuid4().hex
    extra = {"prompt_cache_options": {"mode": "explicit", "ttl": "30m"}, "prompt_cache_key": key}
    base = {"model": spec.model_id, "reasoning": {"effort": "low"},
            "include": ["reasoning.encrypted_content"], "max_output_tokens": 256, "store": False}
    verified = []
    try:
        binding = invoker._binding(spec)

        def send(stage, payload, *, operation="generate", stream=False):
            evidence = WireResponseEvidence(binding.context.wire_shape)
            terminal = {}
            started = time.monotonic()
            try:
                request = EncodedTransportRequest(request_id=uuid4().hex, wire_shape=binding.context.wire_shape,
                    timeout_seconds=120, payload=payload, stream=stream, extra_body=extra, operation=operation)
                with contextlib.closing(binding.frames(request)) as frames:
                    for frame in frames:
                        evidence.observe(frame)
                        value = thaw_json(frame.payload)
                        terminal = value.get("response", value)
            except Exception as exc:
                print(json.dumps({"stage": stage, "error": type(exc).__name__,
                    "http_status": getattr(exc, "status_code", None), "code": getattr(exc, "code", None)}), flush=True)
                raise ProbeError("Probe stopped; no paid retry") from None
            output = terminal.get("output") or []
            usage = evidence.usage
            transformations = evidence.input_transformations
            print(json.dumps({"stage": stage, "status": terminal.get("status"),
                "input": usage.input_tokens, "read": usage.cached_input_tokens, "write": usage.cache_write_input_tokens,
                "output": usage.output_tokens, "reasoning_tokens": usage.reasoning_tokens,
                "usage_complete": complete_usage(usage), "reasoning_context": evidence.reasoning_context,
                "input_reasoning": sum(item.get("type") == "reasoning" for item in payload.get("input", [])),
                "output_types": dict(Counter(item.get("type", item.get("role", "?")) for item in output)),
                "encrypted_reasoning": sum(item.get("type") == "reasoning" and bool(item.get("encrypted_content")) for item in output),
                "transforms": None if transformations is None else dict(Counter(
                    str((item.get("type"), item.get("action"), item.get("reason"))) for item in transformations)),
                "elapsed": round(time.monotonic() - started, 2)}), flush=True)
            if terminal.get("error") or terminal.get("status") in {"failed", "cancelled"}:
                raise ProbeError("Unsuccessful probe; no paid retry")
            time.sleep(1)
            return output, evidence

        def variants(stage, anchor, anchor_evidence):
            old_usage = anchor_evidence.usage
            target = old_usage.cached_input_tokens + old_usage.cache_write_input_tokens
            original = EncodedRequest(anchor, extra_body=extra)
            ping = binding.codec.prepare_keepalive(original, binding.context)
            if ping is None:
                raise ProbeError("Codec does not support a keepalive probe")
            for name, body in (
                ("budget_only", {**anchor, "max_output_tokens": 16}),
                ("instructions", {**anchor, "max_output_tokens": 16, "instructions": "Reply only with PING. Do not call tools."}),
                ("append_user", thaw_json(ping.payload)),
            ):
                _, evidence = send(f"{stage}_{name}", body)
                if name == "append_user":
                    usage = evidence.usage
                    verified.append(bool(target > 0 and complete_usage(usage)
                        and usage.cached_input_tokens >= target and usage.cache_write_input_tokens == 0
                        and usage.output_tokens <= 16 and evidence.input_transformations == []))

        seed = [_message("developer", key + "\nReference vocabulary (irrelevant to arithmetic):" +
                 " alpha beta gamma delta epsilon zeta eta theta" * 270),
                _message("user", "Compute the least positive integer satisfying x=2 mod 7, x=3 mod 11, and x=5 mod 13. Check your arithmetic and answer only with the integer.")]
        first, _ = send("seed", {**base, "input": seed}, stream=True)
        if not _has_reasoning(first):
            raise ProbeError("Seed did not produce encrypted reasoning; end inconclusive")
        before = {**base, "input": [*seed, *first, _message("user", "Compute 37 times 43 minus 29. Answer only with the integer.")]}
        second, evidence = send("precompact_anchor", before, stream=True)
        variants("precompact", before, evidence)
        window, _ = send("native_compact", {"model": spec.model_id, "input": [*before["input"], *second]}, operation="compact")
        if not any(item.get("type") == "compaction" for item in window):
            raise ProbeError("Native compact did not return an opaque compaction item")
        after_input = [*window, _message("user", "Compute the remainder of 17 to the power of 9 modulo 31. Verify and answer only with the number.")]
        third, _ = send("postcompact_seed", {**base, "input": after_input}, stream=True)
        if not _has_reasoning(third):
            raise ProbeError("Post-compact seed did not produce encrypted reasoning; end inconclusive")
        after = {**base, "input": [*after_input, *third, _message("user", "Find the least positive integer congruent to 4 modulo 5 and to 6 modulo 17. Answer only with the integer.")]}
        _, evidence = send("postcompact_anchor", after, stream=True)
        variants("postcompact", after, evidence)
        send("postcompact_normal_control", after, stream=True)
        success = len(verified) == 2 and all(verified)
        print(json.dumps({"endpoint": endpoint_id, "append_user_verified": success}), flush=True)
        return success
    finally:
        invoker.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-root", type=Path, required=True)
    parser.add_argument("--endpoint", required=True)
    args = parser.parse_args()
    try:
        raise SystemExit(0 if probe(args.runtime_root, args.endpoint) else 1)
    except ProbeError as exc:
        print(str(exc), flush=True)
        raise SystemExit(1) from None
    except Exception as exc:
        print(json.dumps({"error": type(exc).__name__}), flush=True)
        raise SystemExit(1) from None
