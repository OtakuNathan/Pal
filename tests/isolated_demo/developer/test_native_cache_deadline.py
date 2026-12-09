"""Native cache deadline policy versus independently pinned Python timer planning."""
import subprocess

import pytest

from tests.isolated_demo.developer.test_native_bundle_deployment import _build
from tests.isolated_demo.developer.test_native_memory_review_control import _legacy


LEGACY = """
import json, sys
from tests.test_cache_warm_deadline import _ControlledTimers, _Settings, _route
from pal.cache_reminder.cache_warm_deadline import CacheWarmDeadlineManager
answers = []
for v in json.load(sys.stdin):
    enabled, lead, minimum, remaining, tokens, eligible, present = v
    timers = _ControlledTimers()
    settings = _Settings()
    settings.values.update({
        'cache_warm_deadline_enabled': str(enabled).lower(),
        'cache_warm_deadline_lead_seconds': lead,
        'cache_warm_deadline_min_prefix_tokens': minimum,
    })
    snapshot = {'estimated': True, 'eligible': eligible and present,
               'anchor_epoch': 'epoch' if present else '',
               'anchor_ttl_seconds': 1800, 'anchor_remaining_ttl_seconds': remaining, 'context_tokens': tokens}
    manager = CacheWarmDeadlineManager(
        cache_snapshot=lambda: snapshot, settings_provider=lambda: settings,
        has_active_turn=lambda: False, deliver_notice=lambda _: None, expire_notice=lambda _: None, timers=timers)
    scheduled = manager.schedule_after_turn_commit(route=_route(), turn_id='turn-1')
    answers.append(timers.calls if scheduled else None)
    manager.close()
print(json.dumps(answers))
"""


def test_native_estimated_deadline_matches_independent_legacy(tmp_path):
    cases = [
        (True, "30", "1024", 100.0, 1024, True, True),
        (True, "30", "1024", 100.125, 1024, True, True),
        (True, "30", "1024", 30.0, 1024, True, True),
        (True, "30", "1024", 1.0, 1024, True, True),
        (True, "30", "1024", 0.999, 1024, True, True),
        (True, "30", "1024", 0.0, 1024, False, True),
        (True, "30", "1024", 100.0, 1023, True, True),
        (True, "30", "1024", 100.0, 1024, False, True),
        (True, "30", "1024", 100.0, 1024, True, False),
        (False, "30", "1024", 100.0, 1024, True, True),
        (True, str(2**140 + 17), "1024", 100.0, 1024, True, True),
        (True, "30", str(2**140 + 17), 100.0, 2**64 - 1, True, True),
        (True, "300", "32768", 1800.0, 50000, True, True),
        (True, "300", "32768", 123.0, 50000, True, True),
    ]
    expected = _legacy(tmp_path, LEGACY, cases)
    driver = _build() / "native_cache_deadline_noexcept_driver"
    assert driver.is_file()
    for case, oracle in zip(cases, expected, strict=True):
        arguments = [str(value).lower() if isinstance(value, bool) else str(value) for value in case]
        result = subprocess.run([str(driver), *arguments], capture_output=True, text=True, timeout=5)
        assert result.returncode == 0, result.stderr
        output = result.stdout.strip()
        if oracle is None:
            assert output == "refused", case
        else:
            assert [float(value) for value in output.split()] == pytest.approx(oracle), case


PAID_LEGACY = """
import json, sys
from tests.test_cache_warm_deadline import _ControlledTimers, _Settings, _route
from pal.cache_reminder.cache_warm_deadline import CacheWarmDeadlineManager
answers = []
for v in json.load(sys.stdin):
    enabled, lead, minimum, remaining, tokens, ttl, paid_remaining, target, action, matches, available = v
    timers = _ControlledTimers()
    settings = _Settings()
    settings.values.update({'cache_policy_mode': 'keep-alive',
        'cache_warm_deadline_enabled': str(enabled).lower(),
        'cache_warm_deadline_lead_seconds': lead,
        'cache_warm_deadline_min_prefix_tokens': minimum})
    snapshot = {'estimated': True, 'eligible': remaining > 0, 'anchor_epoch': 'epoch',
                'anchor_ttl_seconds': 1800, 'anchor_remaining_ttl_seconds': remaining, 'context_tokens': tokens}
    paid = {'eligible': available, 'anchor_epoch': 'epoch' if matches else 'other', 'turn_id': 'turn-1',
            'anchor_ttl_seconds': ttl, 'anchor_remaining_ttl_seconds': paid_remaining,
            'prefix_tokens': target, 'decision': action}
    manager = CacheWarmDeadlineManager(
        cache_snapshot=lambda: snapshot, settings_provider=lambda: settings,
        has_active_turn=lambda: False, deliver_notice=lambda _: None, expire_notice=lambda _: None, timers=timers,
        keepalive_snapshot=lambda: paid, keepalive_step=lambda *_: None)
    scheduled = manager.schedule_after_turn_commit(route=_route(), turn_id='turn-1')
    answers.append(timers.calls if scheduled and manager._scheduled_action in {'keepalive', 'compact'} else None)
    manager.close()
print(json.dumps(answers))
"""


def test_native_paid_deadline_matches_independent_legacy(tmp_path):
    cases = [
        (True, "300", "1024", 1800., 50000, 1800, 1700., 49000, "keepalive", True, True),
        (True, "300", "1024", 600., 50000, 77, 70.5, 49000, "keepalive", True, True),
        (True, "30", "1024", 600., 50000, 77, 8.5, 49000, "keepalive", True, True),
        (True, "30", "1024", 600., 50000, 360, .125, 49000, "compact", True, True),
        (True, "30", "1024", 600., 50000, 360, 210., 49000, "compact", True, True),
        (True, "30", "1024", 600., 50000, 77, 70., 1023, "keepalive", True, True),
        (True, "30", "1024", 600., 1023, 77, 70., 49000, "keepalive", True, True),
        (True, "30", "1024", .999, 50000, 77, 70., 49000, "keepalive", True, True),
        (True, "30", "1024", 600., 50000, 77, 70., 49000, "keepalive", False, True),
        (True, "30", "1024", 600., 50000, 77, 70., 49000, "keepalive", True, False),
        (True, "30", "1024", 600., 50000, 77, 70., 49000, "stop", True, True),
        (False, "30", "1024", 600., 50000, 77, 70., 49000, "keepalive", True, True),
        (True, str(2**140 + 17), "1024", 1800., 50000, 77, 70., 49000, "keepalive", True, True),
        (True, "30", str(2**140 + 17), 1800., 2**64 - 1, 77, 70., 49000, "keepalive", True, True),
    ]
    expected = _legacy(tmp_path, PAID_LEGACY, cases)
    driver = _build() / "native_cache_deadline_noexcept_driver"
    assert driver.is_file()
    for case, oracle in zip(cases, expected, strict=True):
        arguments = [str(value).lower() if isinstance(value, bool) else str(value) for value in case]
        result = subprocess.run([str(driver), "--paid", *arguments], capture_output=True, text=True, timeout=5)
        assert result.returncode == 0, result.stderr
        if oracle is None:
            assert result.stdout.strip() == "refused", case
        else:
            assert [float(value) for value in result.stdout.split()] == pytest.approx(oracle), case
