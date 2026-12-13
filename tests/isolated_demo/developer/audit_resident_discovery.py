"""Compare every advertised search domain through two private, offline CLIs.

Run with python -m tests.isolated_demo.developer.audit_resident_discovery.
Exit 1 means a visible difference. Exit 2 means incomplete evidence.
"""
from __future__ import annotations

from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess
import sys

from tests.isolated_demo.developer.test_native_independent_legacy_resident import run_discovery_queries
from tests.isolated_demo.developer.test_native_independent_legacy_wire import LEGACY_COMMIT


def inventory(root, cli):
    listing, = run_discovery_queries(root, cli, ({},))
    domains = listing["available_domains"]
    assert domains and domains == sorted(set(domains))
    owners = {}
    for offset in range(0, len(domains), 5):
        batch = domains[offset:offset + 5]
        replies = run_discovery_queries(root, cli, tuple({"domain": domain} for domain in batch))
        for domain, result in zip(batch, replies, strict=True):
            assert result["applied_filters"] == {"domain": domain} and not result["hits"]
            page = result["directory"]
            assert page["domain"] == domain
            entries = {item["alias"]: item for item in page["tools"]}
            assert len(entries) == page["total_count"] == len(page["tools"]) > 0
            owners[domain] = entries
    return owners


def differences(before, after):
    delta = {}
    for domain in sorted(before.keys() | after.keys()):
        left, right = before.get(domain, {}), after.get(domain, {})
        if left != right:
            delta[domain] = {
                "missing": sorted(left.keys() - right.keys()),
                "added": sorted(right.keys() - left.keys()),
                "changed": sorted(key for key in left.keys() & right.keys() if left[key] != right[key]),
            }
    return delta


def main():
    if not __debug__:
        return 2
    root = Path(os.environ["PAL_NATIVE_LEGACY_ORACLE_ROOT"]).resolve()
    git = ["git", "-C", str(root)]
    assert subprocess.check_output([*git, "rev-parse", "HEAD"], text=True).strip() == LEGACY_COMMIT
    assert not subprocess.check_output([*git, "status", "--porcelain", "--untracked-files=no"])
    cli = Path(os.environ["PAL_NATIVE_RELEASE_TEST_PREFIX"]).resolve() / "bin/pal"
    digest = sha256(cli.with_name("pal-native").read_bytes()).hexdigest()
    before = inventory(root, None)
    after = inventory(root, cli)
    assert digest == sha256(cli.with_name("pal-native").read_bytes()).hexdigest()
    delta = differences(before, after)
    print(json.dumps({
        "legacy": LEGACY_COMMIT, "native_sha256": digest,
        "legacy_owners": len(before), "native_owners": len(after),
        "legacy_entries": sum(map(len, before.values())), "native_entries": sum(map(len, after.values())),
        "domains": delta,
    }, indent=2))
    return int(bool(delta))


if __name__ == "__main__":
    try:
        code = main()
    except Exception:
        import traceback
        traceback.print_exc()
        code = 2
    sys.exit(code)
