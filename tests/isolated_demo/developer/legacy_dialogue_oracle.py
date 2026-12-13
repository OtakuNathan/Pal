"""Run ordinary manual dialogue through the independently pinned Python core.

Only the test's private runtime, synthetic local endpoint and explicit
human inputs are used. No tool calls or plugin installation.
"""
from __future__ import annotations

import asyncio
import json
import os
import re
from pathlib import Path
import signal
import sys
import time
import traceback
from uuid import uuid4
from urllib.parse import urlsplit


def provision(root: Path, url: str, target_shape: str = "") -> None:
    target = urlsplit(url)
    assert (target.scheme, target.hostname, target.path) == ("http", "127.0.0.1", "/v1")
    assert target.port and not target.username and not target.password and not target.query and not target.fragment
    from pal.llm import LLMEndpointRepository, RuntimeSettingRepository
    from pal.wizard import WizardService

    runtime = WizardService().provision_stub_runtime(root)
    try:
        repository = LLMEndpointRepository()
        for endpoint in repository.list_enabled():
            endpoint.enabled = False
            endpoint.save()
        definitions = [
            ("fixture-offline", "fixture", "offline", "openai_completion"),
            ("mirror-offline", "mirror", "offline", "openai_completion"),
            ("fixture-offline-mirror", "fixture", "offline-mirror", "openai_completion"),
        ]
        cross_shapes = {"openai_response": "offline-response", "anthropic_messages": "offline-anthropic",
                        "gemini_interactions": "offline-gemini"}
        if target_shape:
            model = cross_shapes[target_shape]
            definitions.append((f"fixture-{model}", "fixture", model, target_shape))
        for endpoint_id, provider, model_id, shape in definitions:
            caps = {"prompt_cache": {"enabled": False}}
            if shape == "gemini_interactions":
                caps["continuation_mode"] = "full"
            repository.upsert(
                endpoint_id=endpoint_id, provider=provider, model_id=model_id,
                display_name=model_id, wire_shape=shape,
                transport="http", base_url=url, auth_kind="api_key_ref",
                credential_ref="PAL_DIALOGUE_ORACLE_KEY", context_window=65536,
                max_output_tokens=64, thinking_levels_blob=["off", "low", "high"],
                default_thinking_level="off", supports_tools=False, supports_streaming=False,
                supports_vision=False, input_modalities_blob=["text"], output_modalities_blob=["text"],
                priority=0, enabled=True, capabilities_blob=caps,
            )
        settings = RuntimeSettingRepository()
        settings.set_active_llm_endpoint_id("fixture-offline")
        for endpoint_id, *_ in definitions:
            settings.set_think_level(endpoint_id, "off")
    finally:
        runtime.database.close()


def benchmark_lines() -> list[str]:
    # Fixed ordinary text only; no tools, tasking or real provider access.
    return [f"private benchmark question {index:03d}" for index in range(104)]


def process_memory(pid: int) -> dict[str, int]:
    # Linux KiB. Measure the actual resident process, excluding the
    # separate HTTP fixture. Legacy's in-process oracle also contains its
    # small TTY client; native's TTY client lives in the test process.
    # Do not derive PSS from RSS.
    proc = Path("/proc") / str(pid)
    def fields(path: Path):
        return {line.split(":", 1)[0]: int(line.split()[1])
                for line in path.read_text().splitlines()
                if ":" in line and len(line.split()) >= 3
                and line.split()[2] == "kB" and line.split()[1].isdigit()}
    rollup = fields(proc / "smaps_rollup")
    status = fields(proc / "status")
    return {"rss_kib": rollup["Rss"], "pss_kib": rollup["Pss"], "hwm_kib": status["VmHWM"]}


async def dialogue(root: Path, lines: list[str], *, measure: bool = False, checklist: bool = False) -> dict:
    from pal.bootstrap import compose_runtime
    from pal.channel.endpoints.socket_protocol import read_socket_message
    from pal.runtime_app import PalRuntimeApp
    from pal.llm import RuntimeSettingRepository
    from pal.tty.session import SocketSession
    from pal.wizard import WizardService

    wizard = WizardService()
    provisioned = wizard.provision_stub_runtime(root)
    handle = compose_runtime(wizard=wizard, registration=provisioned.registration,
                             database=provisioned.database)
    app = PalRuntimeApp(handle)
    task = asyncio.create_task(app.run())
    session = None
    complete = False
    results = []
    samples = []
    ready_memory = None
    try:
        async with asyncio.timeout(20):
            while not (root / "pal.sock").is_socket():
                if task.done():
                    task.result()
                await asyncio.sleep(.02)
        if checklist:
            # Human-authored fixture only. No tool invocation or external
            # effects are used to create the passive authored context.
            service = handle.core.context.port_registry.get("checklist:checklist")
            assert service is not None
            service.upsert([{"step": "private checklist note", "status": "pending"},
                            {"step": "second note", "status": "in_progress"},
                            {"step": "completed private note", "status": "completed"}])
        reader, writer = await asyncio.open_unix_connection(str(root / "pal.sock"))
        session = SocketSession(reader, writer, read_socket_message, lambda: str(uuid4()))
        if measure:
            ready_memory = process_memory(os.getpid())
        async def command(line, response_to=None):
            started = time.perf_counter_ns()
            request = await session.send(line)
            frames = []
            try:
                async with asyncio.timeout(20):
                    async for frame in session.stream_response(response_to or request):
                        frames.append(frame)
                    terminal = time.perf_counter_ns()
                    # Terminal delivery precedes owner cleanup. Match the legacy
                    # model switch admission boundary before the next command.
                    while (handle.core.turn_manager.latest_active_turn_id() is not None
                           or any(not turn.done() for turn in handle.core.state.turn_tasks.values())):
                        if task.done():
                            task.result()
                        await asyncio.sleep(.01)
            except TimeoutError as exc:
                raise AssertionError(
                    f"Private oracle timeout: {line.split()[0]}, frames={[f.get('type') for f in frames]}"
                ) from exc
            assert not any(frame.get("type") in {"error", "llm_error"} for frame in frames), frames
            if measure:
                idle = time.perf_counter_ns()
                samples.append({"terminal_ns": terminal - started, "idle_ns": idle - started,
                                **process_memory(os.getpid())})
            return request, frames

        settings = RuntimeSettingRepository()
        for line in lines:
            panel_request, frames = await command(line)
            if line in ("/model mirror-offline", "/model fixture-offline-mirror",
                        "/model fixture-offline-response", "/model fixture-offline-anthropic",
                        "/model fixture-offline-gemini"):
                # Only these predefined human control sequences. The legacy
                # protocol supplies the one-use request token in its panel.
                target = line.split()[1]
                assert settings.get_active_llm_endpoint_id() == "fixture-offline"
                assert settings.get_think_level(target) == "off"
                panels = [frame["interaction"] for frame in frames if frame["type"] == "interactive_update"]
                assert len(panels) == 1, frames
                token, separator, stage = panels[0]["revision"].partition(":")
                assert separator and re.fullmatch(r"model_[0-9a-f]{12}", token), frames
                if target != "mirror-offline":
                    assert stage == "confirm" and "must Compact" in panels[0]["text"], frames
                    # Legacy panel continuation is delivered to the
                    # original panel route, not the confirm request.
                    _, continuation = await command(f"/model confirm {token}", response_to=panel_request)
                    frames.extend(continuation)
                    assert any(frame.get("interaction", {}).get("revision") == f"{token}:think"
                               for frame in continuation), continuation
                    assert settings.get_active_llm_endpoint_id() == "fixture-offline"
                else:
                    assert stage == "think" and "Compact is not required" in panels[0]["text"], frames
                _, selected = await command(f"/model think {token} high")
                frames.extend(selected)
                assert settings.get_active_llm_endpoint_id() == target, frames
                assert settings.get_think_level(target) == "high"
            if line == "/reset":
                tokens = set(re.findall(r"reset_[0-9a-f]{12}", json.dumps(frames)))
                assert len(tokens) == 1, frames
                _, confirmation = await command(f"/reset confirm {next(iter(tokens))}")
                assert "Soft reset complete" in json.dumps(confirmation), confirmation
                frames.extend(confirmation)
            results.append(frames)
        complete = True
    except BaseException:
        traceback.print_exc(file=sys.stderr)
        raise
    finally:
        if session is not None:
            await session.aclose()
        if not task.done():
            # Only this private oracle subprocess; use its real normal
            # shutdown path to persist the actual old-core checkpoint.
            os.kill(os.getpid(), signal.SIGTERM)
        try:
            await asyncio.wait_for(asyncio.shield(task), 25)
        except asyncio.CancelledError:
            if complete:
                raise
    assert app.last_checkpoint_status == "l1_saved", app.last_checkpoint_error
    result = {"frames": results, "checkpoint": app.last_checkpoint_status}
    if measure:
        result["measurement"] = {"ready": ready_memory, "turns": samples}
    return result


def main() -> None:
    import pal
    legacy_source = Path(os.environ["PAL_ORACLE_LEGACY_ROOT"]).resolve() / "src"
    assert Path(pal.__file__).resolve().is_relative_to(legacy_source), pal.__file__
    mode, root, *args = sys.argv[1:]
    if mode == "prepare":
        provision(Path(root), args[0], *args[1:])
    elif mode == "checklist":
        assert not args
        result = asyncio.run(dialogue(Path(root), ["first private question", "second private question", "third private question"], checklist=True))
        print("PAL_ORACLE_RESULT=" + json.dumps(result))
    elif mode == "benchmark":
        assert not args
        result = asyncio.run(dialogue(Path(root), benchmark_lines(), measure=True))
        print("PAL_ORACLE_RESULT=" + json.dumps(result))
    else:
        assert mode == "dialogue" and not args
        lines = json.load(sys.stdin)
        assert lines in (["first private question", "/think high", "second private question"],
                         ["first private question", "/model mirror-offline", "second private question"],
                         ["first private question", "/model fixture-offline-mirror", "second private question"],
                         ["first private question", "/model fixture-offline-response", "second private question"],
                         ["first private question", "/model fixture-offline-anthropic", "second private question"],
                         ["first private question", "/model fixture-offline-gemini", "second private question"],
                         ["first private question", "/reset", "second private question"],
                         ["third private question"], ["sixth private question"], ["/compact"])
        result = asyncio.run(dialogue(Path(root), lines))
        print("PAL_ORACLE_RESULT=" + json.dumps(result))


if __name__ == "__main__":
    main()
