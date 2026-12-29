"""The SDK grants trust to directories. Adding a file must require review."""

from pathlib import Path

import pytest

from scripts.native.check_limited_cpp import TRUSTED_HEADERS, check_trusted_headers


def test_reviewed_abi_directories_contain_only_the_audited_files():
    repo = Path(__file__).resolve().parents[1]
    check_trusted_headers(repo, {repo / name for name in TRUSTED_HEADERS})


def test_audit_refuses_broader_directory_or_sibling(tmp_path):
    root = tmp_path / "src/transport/abi/curl"
    root.mkdir(parents=True)
    (root / "handles.hpp").touch()
    check_trusted_headers(tmp_path, {root})
    with pytest.raises(ValueError, match="Unreviewed"):
        check_trusted_headers(tmp_path, {root.parent})
    (root / "policy.hpp").touch()
    with pytest.raises(ValueError, match="contents changed"):
        check_trusted_headers(tmp_path, {root})


def test_audit_refuses_abi_header_redirected_to_business_code(tmp_path):
    root = tmp_path / "src/transport/abi/curl"
    root.mkdir(parents=True)
    source = tmp_path / "src/business.hpp"
    source.touch()
    (root / "handles.hpp").symlink_to(source)
    with pytest.raises(ValueError, match="contents changed"):
        check_trusted_headers(tmp_path, {root})
