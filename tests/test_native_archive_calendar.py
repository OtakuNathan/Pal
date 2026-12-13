"""Independent datetime/ZoneInfo parity of the native archive calendar."""
from __future__ import annotations

from datetime import datetime, timedelta, timezone
from importlib.util import find_spec
import os
from pathlib import Path
import random
import subprocess
from zoneinfo import ZoneInfo

import pytest


@pytest.fixture
def calendar_driver():
    # The standalone C++ driver needs no mixed-host extension.
    build = os.environ.get("PAL_NATIVE_MODEL_BUILD") or os.environ.get("PAL_NATIVE_LIVE_DIR")
    if not build:
        extension = find_spec("_pal_native_resident")
        if not extension or not extension.origin:
            pytest.skip("native build directory not supplied")
        build = str(Path(extension.origin).parent)
    executable = Path(build) / "native_archive_calendar_driver"
    if not executable.is_file():
        pytest.skip("opt-in native archive calendar driver not built")
    return executable


def dates(driver, zone: str, stamps: list[str]) -> list[str]:
    result = subprocess.run([str(driver), zone, *stamps], check=True, capture_output=True,
                            text=True, timeout=15)
    return result.stdout.splitlines()


def portable(zone: ZoneInfo, stamp: str) -> str:
    try:
        moment = datetime.fromisoformat(stamp)
    except ValueError:
        return "undated"
    return moment.astimezone(zone).date().isoformat() if moment.tzinfo is not None else "undated"


def compare_timed(driver, zone: ZoneInfo, stamps: list[str]) -> None:
    result = subprocess.run([str(driver), "--timed", str(zone), *stamps], check=True,
                            capture_output=True, text=True, timeout=15)
    expected = []
    epoch = datetime(1970, 1, 1, tzinfo=timezone.utc)
    for stamp in stamps:
        day = portable(zone, stamp)
        if day == "undated":
            expected.append("undated\t-")
        else:
            elapsed = datetime.fromisoformat(stamp) - epoch
            micros = (elapsed.days * 86400 + elapsed.seconds) * 1_000_000 + elapsed.microseconds
            expected.append(f"{day}\t{micros}")
    assert result.stdout.splitlines() == expected


@pytest.mark.parametrize("name", [
    "UTC", "Asia/Shanghai", "America/New_York", "Europe/London", "Pacific/Apia",
    "Asia/Kathmandu", "Africa/Casablanca", "Australia/Lord_Howe",
])
def test_native_calendar_matches_system_zoneinfo_and_legacy_iso_dates(calendar_driver, name):
    zone = ZoneInfo(name)
    stamps = [
        "2020-01-01T12Z", "2020-01-01T12.5Z", "2020-01-01T1230.5Z",
        "2020-01-01T12:30.5Z", "2020-01-01T12:00:00+01.5",
        "2020-01-01T12:00:00+00:00:00.5", "2020-01-01T12:00:00+00:60",
        "2020-01-01T12:00:00+01:99:99", "2020-01-01T12:00:00+23:60",
        "2020-01-01T1200:00Z", "2020-01-01T12:0000Z", "2020-W01T12Z",
        "2020W01T12Z", "2020-W01-3T12Z", "2020W013T12Z",
        "2020-01-01🌚12Z", "2020-01-01T12z", "2020-01-01T12:00:00.123456789Z",
        "2020-01-01T00:00:00-00:00:00.1", "2020-01-01T12:00:00+24",
        "2020-01-01T12:00:00+001", "2020-01-01T12:00:00+01:",
        "2020-01-01T12:00:00.1+01:00:00.2", "2020-13-01T12Z",
        "2020-W54T12Z", "2021-W53-1T12Z", "2020-01-01T24:00Z",
        "2020-01-01T23:59:60Z", "2020-01-01T12:01:00", "", "not a clock",
        "2011-12-30T09:59:59Z", "2011-12-30T10:00:00Z",
    ]
    rng = random.Random(3100)
    for _ in range(220):
        y, m, d = rng.randrange(1850, 2100), rng.randrange(1, 13), rng.randrange(1, 29)
        stamp = datetime(y, m, d, rng.randrange(24), rng.randrange(60), rng.randrange(60),
                         rng.randrange(1_000_000),
                         timezone(timedelta(seconds=rng.randrange(-86399, 86400))))
        stamps.append(stamp.isoformat())
        # Compare both sides of the civil midnight including the fractional
        # second boundary, historic zone offsets, and future TZif rules.
        midnight = datetime(y, m, d, tzinfo=zone).astimezone(timezone.utc)
        stamps.append((midnight - timedelta(microseconds=1)).isoformat())
        stamps.append(midnight.isoformat())
    assert dates(calendar_driver, name, stamps) == [portable(zone, stamp) for stamp in stamps]
    compare_timed(calendar_driver, zone, stamps)


def test_native_calendar_matches_ambiguous_legacy_week_separator(calendar_driver):
    from itertools import product
    forms = ("2020W01", "2020W013", "2020-W01", "2020-W01-3", "20200101", "2020-01-01")
    separators = ("T", " ", "🌚", "-", "+", "0", "1", "9", ".", ":")
    clocks = ("12Z", "1200Z", "120000Z", "12:00Z", "12:00:00Z", "1200+02",
              "12:30:00+00:00", "123456.5Z", "1230.5Z")
    stamps = [date + sep + clock for date, sep, clock in product(forms, separators, clocks)]
    assert dates(calendar_driver, "UTC", stamps) == [portable(ZoneInfo("UTC"), stamp) for stamp in stamps]
    compare_timed(calendar_driver, ZoneInfo("UTC"), stamps)


def test_native_calendar_matches_legacy_clock_and_offset_grammar(calendar_driver):
    from itertools import product
    clocks = ("00", "00:00", "0000", "000000", "00:00:00", "24", "23:59:60", "12.", "12,0",
              "12:30.123", "12:30,", "12:3000", "1230:00", "12:30:00.000", "12:30:00,",
              "12:30:00.123456789", "12:30:00.000001")
    offsets = ("Z", "z", "+00", "-00", "+0100", "+010000", "+01:00:00", "+01:99:99",
               "+00:00:00.3", "-00:00:00.3", "+01.5", "+01:00.5", "+00:60", "+23:60",
               "+24", "+01:", "+01:00:00.", "+01:00:00,3", "+0100.4", "+0100:00")
    stamps = ["2020-01-01T" + clock + offset for clock, offset in product(clocks, offsets)]
    zone = ZoneInfo("UTC")
    assert dates(calendar_driver, "UTC", stamps) == [portable(zone, stamp) for stamp in stamps]
    compare_timed(calendar_driver, zone, stamps)


def test_native_calendar_refuses_unknown_zone_and_unrepresentable_dates(calendar_driver):
    assert dates(calendar_driver, "No/Such/Zone", ["2024-01-01T00:00:00Z"]) == ["!1:0"]
    assert dates(calendar_driver, "../UTC", ["2024-01-01T00:00:00Z"]) == ["!1:0"]
    assert dates(calendar_driver, "UTC", ["2024-01-01T00:00:00Z", "0001-01-01T00:00:00+01:00"]) == ["!2:1"]
