"""Capability declarations and physical ingress boundaries for in-tree providers."""
from pathlib import Path
from types import SimpleNamespace
import tomllib

import pytest

from pal.channel.contracts import ChannelDeliveryError
from providers.telegram.native_physical import native_registration as telegram
from providers.websocket_bridge.native_physical import WebSocketBridgePhysical, native_registration as bridge


@pytest.mark.parametrize("factory,interactive", [(telegram, True), (bridge, False)])
def test_physical_provider_contract(factory, interactive):
    registration = factory()
    root = Path(__file__).resolve().parents[1] / "providers" / registration.provider
    manifest = tomllib.loads((root / "provider.toml").read_text())
    assert manifest["version"] == registration.version
    assert manifest["native_physical"]["endpoint_types"] == [registration.provider]
    assert registration.interactive is interactive
    assert registration.model_menu is registration.model_confirmation is interactive
    assert registration.control_panel is registration.reset_confirmation is interactive
    assert registration.task_card is registration.cache_notice is interactive


@pytest.mark.parametrize("text", ["/control", "  /interrupt", "\n/model example", '{"type":"slash_command","text":"/reset"}'])
def test_websocket_bridge_never_promotes_peer_text_to_local_control(text):
    envelope = SimpleNamespace(event=SimpleNamespace(payload={"text": text}))
    with pytest.raises(ChannelDeliveryError):
        WebSocketBridgePhysical._project(None, envelope)


def test_websocket_bridge_registers_default_active_message_destination():
    registration = bridge()
    assert registration.current_turn_final_only is True
    assert registration.task_notice is True
    assert registration.task_destination is not None
    provider = SimpleNamespace(binding=SimpleNamespace(endpoint="petra"))
    assert registration.task_destination(provider) == ("petra:default", '{"session_id":"default"}')
