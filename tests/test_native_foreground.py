"""Foreground kernel ownership, early signals and cleanup at the process boundary."""
import os
from pathlib import Path
import subprocess
import sys

import pytest

from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.mark.parametrize("case", ["signals", "before_bind", "after_bind", "duplicate"])
def test_foreground_owner_and_shutdown(native_module, case):
    if "make_foreground" not in native_module.__dict__:
        pytest.skip("foreground loop ABI unavailable")
    code = r'''
import asyncio
import os
import signal
import sys
import threading
import _pal_native_resident as native
from tests.legacy_host.native_foreground import current_foreground, run_foreground

case = sys.argv[1]
previous = signal.getsignal(signal.SIGTERM)

async def effects():
    assert threading.current_thread() is not threading.main_thread()
    host = current_foreground.get()
    if case == "before_bind":
        raise ValueError(case)
    session = host.open(native, 2, 4)
    if case == "after_bind":
        raise ValueError(case)
    if case == "duplicate":
        try:
            native.LiveSession(2, 4, True, host.placement)
        except RuntimeError:
            return 9
        raise AssertionError("duplicate foreground handoff succeeded")
    try:
        native.drive_foreground(host.placement)
    except RuntimeError:
        pass
    else:
        raise AssertionError("wrong thread drove the foreground loop")
    # Signal bytes sent before the effect owner attaches its reader survive startup.
    stop, debug = asyncio.Event(), asyncio.Event()
    os.kill(os.getpid(), signal.SIGUSR1)
    os.kill(os.getpid(), signal.SIGTERM)
    loop = asyncio.get_running_loop()
    loop.add_reader(host.incoming.fileno(), host.receive_signals, stop.set, debug.set)
    try:
        await asyncio.wait_for(asyncio.gather(stop.wait(), debug.wait()), timeout=5)
    finally:
        loop.remove_reader(host.incoming.fileno())
    return 7

if case in ("before_bind", "after_bind"):
    try:
        run_foreground(native, effects)
    except ValueError as exc:
        assert str(exc) == case
    else:
        raise AssertionError("startup failure was lost")
else:
    assert run_foreground(native, effects) == (9 if case == "duplicate" else 7)
assert signal.getsignal(signal.SIGTERM) == previous
'''
    paths = [str(Path(native_module.__file__).parent), *sys.path]
    subprocess.run([sys.executable, "-c", code, case], check=True, timeout=25,
                   env={**os.environ, "PYTHONPATH": os.pathsep.join(paths)})


@pytest.mark.parametrize(("observed", "closed"), [(False, True), (True, False), (True, True)])
@pytest.mark.parametrize("native", [False, True])
def test_generation_cancellation_requires_observed_submission(observed, closed, native, request):
    import asyncio
    from types import SimpleNamespace
    from unittest.mock import Mock

    from tests.legacy_host.native_effects import NativeRoundEffects
    from tests.legacy_host.turn_executor import PreparedLLMRound
    from pal.llm.request_contracts import RequestSubmission

    effects = object.__new__(NativeRoundEffects)
    effects._native_position = False
    effects._round_resource_factory = None
    effects._draft = effects._batch = None
    context = SimpleNamespace(accepted_tool_batch_open=False, llm_round_index=0, preferred_llm_endpoint_id=None)
    executor = Mock()
    effects.executor = executor
    callback = Mock()
    if native:
        module = request.getfixturevalue("native_module")
        if module.__dict__.get("ROUND_RESOURCE_OWNER_ENABLED") != 1:
            pytest.skip("native resource ownership required")
        prepared = PreparedLLMRound(executor, context, 1, None, None, None, callback,
                                    deferred=True, lifecycle=module.RoundResource(True))
    else:
        prepared = PreparedLLMRound(executor, context, 1, None, None, None, callback, deferred=True)
    executor.prepare_llm_round.return_value = prepared
    receipt = RequestSubmission("request", "endpoint", "model", ())
    async def cancel(round_):
        assert round_.lifecycle.begin()
        if observed:
            round_.observe_submission(receipt)
        if closed:
            assert round_.lifecycle.join()
        assert round_.lifecycle.close()
        raise asyncio.CancelledError()
    executor.generate_prepared_llm_round = cancel
    result = effects._generate(SimpleNamespace(context=context, assembly=None), 1)
    if observed and closed:
        terminal = asyncio.run(result)
        assert (terminal["kind"], terminal["extent"]) == ("cancelled", "applied")
        callback.assert_called_once_with(receipt)
    else:
        with pytest.raises(asyncio.CancelledError):
            asyncio.run(result)
    assert effects._draft is None
    executor.abandon_prepared_llm_round.assert_called_once_with(prepared)
