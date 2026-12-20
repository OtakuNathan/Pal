import asyncio
from pathlib import Path

import pytest

from pal.plugins import docker_relay as relay
from scripts.native.check_sidecar_docker import exercise


def test_mac_private_relay_protocol_without_docker():
    asyncio.run(exercise())


def test_docker_only_accepts_pinned_images_and_explicit_mappings(tmp_path):
    pinned = "local/pal@sha256:" + "3" * 64
    code, data = tmp_path.resolve() / "plugin", tmp_path.resolve() / "private"
    code.mkdir()
    data.mkdir()
    grants = [(str(code), "/pal/plugin", False), (str(data), "/pal/state", True)]

    def build(*, image=pinned, mounts=grants, network=False):
        return relay.docker_arguments(image, mounts, ["/pal/plugin/sidecar"], network=network, cid_file="test-id")

    policy = build()
    assert all(value in policy for value in [
        "--read-only", "--rm", "--network=none", "--pull=never", "--cap-drop=ALL",
        "--security-opt=no-new-privileges", pinned,
    ])
    assert f"type=bind,src={code},dst=/pal/plugin,readonly" in policy
    assert f"type=bind,src={data},dst=/pal/state" in policy
    assert not any("docker.sock" in item or "/home/" in item.split("dst=")[-1] for item in policy)
    assert "--network=bridge" in build(network=True)
    for image in ("latest", "pal:dev", pinned[:-1], "--privileged", "local/pal@sha256:" + "z" * 64):
        with pytest.raises(ValueError):
            build(image=image)
    alias = tmp_path / "alias"
    alias.symlink_to(code)
    for grant in [(str(code), "/pal/plugin", True), (str(alias), "/pal/plugin", False),
                  (str(code), "/outside", False), (str(code), "/pal/../invalid", False)]:
        with pytest.raises(ValueError):
            build(mounts=[grant, grants[1]])
    with pytest.raises(ValueError):
        build(mounts=grants + [grants[0]])


def test_container_cannot_create_streams():
    relay_host = relay.Relay(None, None, host=True)
    with pytest.raises(ValueError, match="Unannounced"):
        relay_host.grant(1, relay._STREAM, b"123")
