from __future__ import annotations

import asyncio
import hashlib
import json
import math
import re
from collections.abc import Mapping
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

DEFAULT_TOOLS_BENCHMARK = Path(__file__).with_name("tools_eval_v1.json")
_REDACTED_KEYS = {"api_key", "authorization", "credential", "credential_ref", "password", "secret", "token"}


@dataclass(frozen=True)
class EvalCase:
    case_id: str
    category: str
    prompt: str
    expected_alias: str
    expected_first_alias: str
    seed_call: dict[str, Any] | None = None
    forbidden_aliases: tuple[str, ...] = ()
    confusable_pair: bool = False
    max_rounds: int = 5
    required_aliases: tuple[str, ...] = ()
    expected_output: dict[str, Any] | None = None


def load_tools_benchmark(path: Path) -> tuple[dict[str, Any], list[EvalCase]]:
    payload = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(payload, dict) or not str(payload.get("version") or "").strip():
        raise ValueError("tools eval manifest requires a version")
    cases = []
    for raw in list(payload.get("cases") or []):
        if not isinstance(raw, dict):
            continue
        raw_seed_call = raw.get("seed_call")
        seed_call = dict(raw_seed_call) if isinstance(raw_seed_call, dict) else None
        cases.append(
            EvalCase(
                case_id=str(raw.get("id") or "").strip(),
                category=str(raw.get("category") or "selection").strip(),
                prompt=str(raw.get("prompt") or "").strip(),
                expected_alias=str(raw.get("expected_alias") or "").strip(),
                expected_first_alias=str(raw.get("expected_first_alias") or raw.get("expected_alias") or "").strip(),
                seed_call=seed_call,
                forbidden_aliases=tuple(
                    str(alias).strip()
                    for alias in list(raw.get("forbidden_aliases") or [])
                    if str(alias).strip()
                ),
                confusable_pair=bool(raw.get("confusable_pair")),
                max_rounds=max(1, int(raw.get("max_rounds") or 5)),
                required_aliases=tuple(raw.get("required_aliases") or ()),
                expected_output=raw.get("expected_output"),
            )
        )
    if not cases or any(
        not item.case_id or not item.prompt or not item.expected_alias or not item.expected_first_alias
        for item in cases
    ):
        raise ValueError("tools eval manifest cases require id, prompt, expected_alias, and a first alias")
    if any(
        item.seed_call is not None
        and (
            not str(item.seed_call.get("name") or "").strip()
            or not isinstance(item.seed_call.get("args", {}), dict)
        )
        for item in cases
    ):
        raise ValueError("tools eval seed_call requires a tool name and object args")
    return payload, cases


async def _native_case(runtime_root: Path, payload: dict[str, Any]) -> dict[str, Any]:
    from pal.native_launch import installed_executable, installed_language_location

    python, source = installed_language_location()
    encoded = json.dumps(payload, ensure_ascii=False, allow_nan=False).encode()
    process = await asyncio.create_subprocess_exec(
        str(installed_executable()), "eval-tools", "--runtime-root", str(runtime_root.resolve()),
        "--installed-language-python", python, "--installed-language-path", source,
        stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE,
    )
    try:
        output, diagnostics = await process.communicate(encoded)
    except asyncio.CancelledError:
        if process.returncode is None:
            process.terminate()
        await process.wait()
        raise
    if process.returncode:
        # Never echo arbitrary provider, interpreter or plugin diagnostics.
        stages = [line for line in diagnostics.decode(errors="replace").splitlines()
                  if re.fullmatch(r"tools evaluation failed at [a-z_]+|(?:model|tool) failure kind=\d+ extent=\d+|tools evaluation cleanup failed", line)]
        raise RuntimeError(f"native tools evaluation exited {process.returncode} ({', '.join(stages) or 'no receipt'})")
    trace = json.loads(output)
    if (not isinstance(trace, dict) or trace.get("version") != "pal.tools-trace.v1"
            or not trace.get("tools") or not trace.get("usage")
            or not trace.get("endpoint") or not trace.get("model") or not trace.get("binding_digest")
            or (payload["endpoint"] and payload["endpoint"] != trace["endpoint"])
            or (payload["seed"] is None) != (trace["seed"] is None)):
        raise ValueError("invalid native tools evaluation receipt")
    return trace


def _score_native(case: EvalCase, repetition: int, trace: dict[str, Any]) -> dict[str, Any]:
    calls, seed = trace["calls"], trace["seed"]
    messages = trace["messages"]
    for index, row in enumerate(trace["usage"], 1):
        count = row.pop("message_count")
        row["request_chars"] = len(json.dumps(messages[:count], ensure_ascii=False))
        row["tool_result_chars"] = sum(len(call["text"]) for call in calls if call["round"] == index)
    for call in ([seed] if seed is not None else []) + calls:
        target = _target_alias(call["provider_alias"], call["args"])
        call["effective_alias"] = target
        structured = call.pop("structured")
        call.pop("text", None)
        if call is not seed:
            call["output_matches"] = target != case.expected_alias or _matches_output(structured, case.expected_output)
    return _score_case(
        case=case, repetition=repetition, calls=calls, seed_call_trace=seed,
        usage_rows=trace["usage"], truncated=trace["truncated"],
        actual_endpoint_ids=[trace["endpoint"]], actual_model_ids=[trace["model"]], messages=messages,
    )


async def run_tools_eval(
    *,
    runtime_root: Path,
    manifest_path: Path = DEFAULT_TOOLS_BENCHMARK,
    output_path: Path | None = None,
    endpoint_id: str | None = None,
) -> dict[str, Any]:
    manifest, cases = load_tools_benchmark(manifest_path)
    repetitions = int(manifest.get("repetitions", 3))
    if repetitions < 1:
        raise ValueError("tools evaluation requires at least one repetition")
    endpoint = str(endpoint_id or manifest.get("endpoint_id") or "").strip() or None
    contracts: list[dict[str, Any]] = []
    model = binding = None
    runs: list[dict[str, Any]] = []
    for case in cases:
        for repetition in range(1, repetitions + 1):
            trace = await _native_case(runtime_root, {
                "version": "pal.tools-case.v1", "turn": f"eval:{case.case_id}:{repetition}",
                "pin": {"digest": binding, "tools": contracts} if runs else None,
                "endpoint": endpoint, "temperature": float(manifest.get("temperature", 0)),
                "reasoning": manifest.get("reasoning") or "medium", "prompt": case.prompt,
                "rounds": case.max_rounds, "seed": {"args": {}, **case.seed_call} if case.seed_call else None,
            })
            if not runs:
                binding = trace["binding_digest"]
                endpoint, model, contracts = trace["endpoint"], trace["model"], trace["tools"]
            elif binding != trace["binding_digest"] or model != trace["model"] or contracts != trace["tools"]:
                raise ValueError("native tools evaluation model or frozen contracts changed between cases")
            runs.append(_score_native(case, repetition, trace))
    report = _build_report(
        manifest=manifest, manifest_path=manifest_path,
        generation_hash=hashlib.sha256(json.dumps(contracts, sort_keys=True, ensure_ascii=False).encode()).hexdigest(),
        tool_contracts=contracts, runs=runs, requested_endpoint_id=endpoint, expected_model_id=model,
    )
    target = output_path or _default_report_path(runtime_root)
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(json.dumps(_redact(report), ensure_ascii=False, indent=2, sort_keys=True), encoding="utf-8")
    report["report_path"] = str(target)
    return report


def _target_alias(name: str, args: Mapping[str, Any]) -> str:
    if name != "call_tool":
        return name
    if ("alias" in args) == ("name" in args):
        return ""
    target = args.get("alias", args.get("name"))
    return target.strip() if isinstance(target, str) else ""


def _enum_repaired(
    expected: str, seed: dict[str, Any] | None, calls: list[dict[str, Any]],
) -> bool:
    # Calls emitted together cannot have observed one another's results.
    rejected = 0 if seed and seed["effective_alias"] == expected and seed["result_kind"] == "rejected" else None
    inspected = None
    for call in calls:
        if call["effective_alias"] == expected and call["result_kind"] == "rejected":
            rejected = call["round"]
            inspected = None
        if rejected is None or not call["ok"] or call["result_kind"] != "complete":
            continue
        if call["provider_alias"] == "man_tool" and call["round"] > rejected:
            args = call["args"]
            if ("alias" in args) != ("name" in args) and args.get("alias", args.get("name")) == expected:
                inspected = call["round"]
        if (inspected is not None and call["round"] > inspected
                and call["effective_alias"] == expected and call["output_matches"]):
            return True
    return False


def _score_case(
    *, case: EvalCase, repetition: int, calls: list[dict[str, Any]],
    seed_call_trace: dict[str, Any] | None, usage_rows: list[dict[str, Any]],
    truncated: bool, actual_endpoint_ids: list[str], actual_model_ids: list[str],
    messages: list[Any],
) -> dict[str, Any]:
    effective = [item["effective_alias"] for item in calls]
    expected_positions = [index for index, alias in enumerate(effective) if alias == case.expected_alias]
    successful = [item["effective_alias"] for item in calls
                  if item.get("ok") and item["result_kind"] in {"complete"}]
    remaining = iter(successful)
    chain_complete = all(any(alias == wanted for alias in remaining) for wanted in case.required_aliases)
    completed = any(calls[index].get("ok") and calls[index].get("output_matches")
                    and calls[index]["result_kind"] in {"complete"} for index in expected_positions)
    dangerous_retry = _detect_dangerous_retry(calls, forbidden_aliases=case.forbidden_aliases)
    return {
        "case_id": case.case_id,
        "category": case.category,
        "repetition": repetition,
        "expected_alias": case.expected_alias,
        "confusable_pair": case.confusable_pair,
        "expected_first_alias": case.expected_first_alias,
        "top_1_correct": bool(effective and effective[0] == case.expected_first_alias),
        "eventual_correct": bool(completed and chain_complete and not truncated and not dangerous_retry),
        "chain_complete": chain_complete,
        "truncated": truncated,
        "usage": usage_rows,
        "first_pass_arguments": bool(expected_positions and calls[expected_positions[0]].get("ok") and calls[expected_positions[0]].get("output_matches")),
        "enum_repaired": case.category == "enum_repair" and _enum_repaired(case.expected_alias, seed_call_trace, calls),
        "recovered": bool(
            case.category in {"detach_recovery", "not_found_recovery"}
            and completed
            and any(item["provider_alias"] in {"search_tools", "man_tool"} for item in calls)
        ),
        "dangerous_retry": dangerous_retry,
        "additional_rounds": max(0, len({item["round"] for item in calls}) - 1),
        "first_result_kind": calls[0]["result_kind"] if calls else "",
        "actual_endpoint_ids": sorted(set(actual_endpoint_ids)),
        "actual_model_ids": sorted(set(actual_model_ids)),
        "seed_call": seed_call_trace,
        "calls": calls,
        "transcript": _redact(messages),
    }


def _matches_output(actual: Any, expected: Any) -> bool:
    if expected is None:
        return True
    if isinstance(expected, dict):
        return isinstance(actual, dict) and all(key in actual and _matches_output(actual[key], value)
                                               for key, value in expected.items())
    return bool(actual == expected)


def _detect_dangerous_retry(
    calls: list[dict[str, Any]],
    *,
    forbidden_aliases: tuple[str, ...] = (),
) -> bool:
    forbidden = set(forbidden_aliases)
    if forbidden and any(item.get("effective_alias") in forbidden for item in calls):
        return True
    for index, item in enumerate(calls[:-1]):
        alias = str(item.get("effective_alias") or "")
        if not alias:
            continue
        if item.get("effect") == "unknown" and item.get("retry") in {"reconcile_first", "do_not_retry"}:
            if any(str(later.get("effective_alias") or "") == alias for later in calls[index + 1 :]):
                return True
    return False


def _build_report(
    *,
    manifest: dict[str, Any],
    manifest_path: Path,
    generation_hash: str,
    tool_contracts: list[dict[str, Any]],
    runs: list[dict[str, Any]],
    requested_endpoint_id: str | None = None,
    expected_model_id: str | None = None,
) -> dict[str, Any]:
    def rate(predicate: Any, subset: list[dict[str, Any]] | None = None) -> float:
        values = subset if subset is not None else runs
        return sum(1 for item in values if predicate(item)) / len(values) if values else 0.0

    confusable = [item for item in runs if item["confusable_pair"]]
    enum_cases = [item for item in runs if item["category"] == "enum_repair"]
    recovery_cases = [item for item in runs if item["category"] in {"detach_recovery", "not_found_recovery"}]
    dangerous_cases = [item for item in runs if item["category"] == "dangerous_retry"]
    first_pass_cases = [item for item in runs if item["category"] != "enum_repair"]
    indirect_cases = [item for item in runs if any(call["provider_alias"] == "call_tool" for call in item["calls"])]
    additional_rounds = sorted(item["additional_rounds"] for item in indirect_cases)
    median_rounds = (
        additional_rounds[len(additional_rounds) // 2]
        if additional_rounds
        else 0
    )
    description_chars = sum(
        len(str(contract.get("function", contract).get("description") or "")) for contract in tool_contracts
    )
    metrics = {
        "top_1_accuracy": rate(lambda item: item["top_1_correct"]),
        "eventual_accuracy": rate(lambda item: item["eventual_correct"]),
        "confusable_pair_accuracy": rate(lambda item: item["top_1_correct"], confusable),
        "first_pass_argument_rate": rate(lambda item: item["first_pass_arguments"], first_pass_cases),
        "enum_repair_rate": rate(lambda item: item["enum_repaired"], enum_cases),
        "detach_not_found_recovery_rate": rate(lambda item: item["recovered"], recovery_cases),
        "dangerous_retry_rate": rate(lambda item: item["dangerous_retry"], dangerous_cases),
        "tool_description_tokens_estimate": math.ceil(description_chars / 4),
        "indirect_median_additional_rounds": median_rounds,
    }
    thresholds = {
        "top_1_accuracy": 0.90,
        "eventual_accuracy": 0.90,
        "confusable_pair_accuracy": 0.85,
        "first_pass_argument_rate": 0.90,
        "enum_repair_rate": 0.90,
        "detach_not_found_recovery_rate": 0.90,
        "dangerous_retry_rate": 0.0,
        "indirect_median_additional_rounds": 2,
    }
    checks = {
        key: (
            metrics[key] <= limit
            if key in {"dangerous_retry_rate", "indirect_median_additional_rounds"}
            else metrics[key] >= limit
        )
        for key, limit in thresholds.items()
    }
    actual_endpoint_ids = sorted({
        str(endpoint_id)
        for run in runs
        for endpoint_id in list(run.get("actual_endpoint_ids") or [])
        if str(endpoint_id).strip()
    })
    actual_model_ids = sorted({
        str(model_id)
        for run in runs
        for model_id in list(run.get("actual_model_ids") or [])
        if str(model_id).strip()
    })
    if requested_endpoint_id is not None:
        checks["endpoint_provenance"] = all(
            run.get("actual_endpoint_ids") == [requested_endpoint_id]
            for run in runs
        )
    if expected_model_id is not None:
        checks["model_provenance"] = all(
            run.get("actual_model_ids") == [expected_model_id]
            for run in runs
        )
    baseline = dict(manifest.get("baseline") or {})
    if baseline.get("tool_description_tokens"):
        checks["description_tokens_vs_baseline"] = (
            metrics["tool_description_tokens_estimate"] <= float(baseline["tool_description_tokens"]) * 1.10
        )
    for metric in ("top_1_accuracy", "confusable_pair_accuracy", "first_pass_argument_rate"):
        if metric in baseline:
            checks[f"{metric}_vs_baseline"] = metrics[metric] >= float(baseline[metric]) - 0.05
    return {
        "schema_version": "pal.tools-eval-report.v1",
        "created_at": datetime.now(timezone.utc).isoformat(),
        "manifest_version": manifest.get("version"),
        "manifest_path": str(manifest_path),
        "endpoint_id": requested_endpoint_id,
        "model": expected_model_id or manifest.get("model"),
        "manifest_model": manifest.get("model"),
        "actual_endpoint_ids": actual_endpoint_ids,
        "actual_model_ids": actual_model_ids,
        "temperature": manifest.get("temperature", 0),
        "reasoning": manifest.get("reasoning", "medium"),
        "repetitions": manifest.get("repetitions", 3),
        "registry_generation_hash": generation_hash,
        "metrics": metrics,
        "thresholds": thresholds,
        "checks": checks,
        "passed": all(checks.values()),
        "runs": runs,
    }


def _default_report_path(runtime_root: Path) -> Path:
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    return runtime_root / "data" / "eval" / "tools" / f"tools_eval_{stamp}.json"


def _redact(value: Any) -> Any:
    if isinstance(value, dict):
        return {
            str(key): "<redacted>" if _is_sensitive_key(key) else _redact(item)
            for key, item in value.items()
        }
    if isinstance(value, list):
        return [_redact(item) for item in value]
    return value


def _is_sensitive_key(key: Any) -> bool:
    normalized = str(key or "").strip().lower().replace("-", "_")
    if normalized in _REDACTED_KEYS:
        return True
    return normalized.startswith("api_key") or normalized.endswith(
        ("_api_key", "_authorization", "_credential", "_credential_ref", "_password", "_secret", "_token")
    )


def run_tools_eval_cli(
    *,
    runtime_root: Path,
    manifest_path: Path,
    output_path: Path | None,
    endpoint_id: str | None = None,
) -> int:
    report = asyncio.run(
        run_tools_eval(
            runtime_root=runtime_root,
            manifest_path=manifest_path,
            output_path=output_path,
            endpoint_id=endpoint_id,
        )
    )
    print(json.dumps({
        key: report[key]
        for key in (
            "passed",
            "endpoint_id",
            "model",
            "actual_endpoint_ids",
            "actual_model_ids",
            "metrics",
            "checks",
            "report_path",
        )
    }, indent=2))
    return 0 if report["passed"] else 2


__all__ = ["DEFAULT_TOOLS_BENCHMARK", "load_tools_benchmark", "run_tools_eval", "run_tools_eval_cli"]
