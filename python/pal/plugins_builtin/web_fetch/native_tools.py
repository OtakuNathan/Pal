"""Resident browser plugin. Browser processes and profiles stay in the sidecar."""
from __future__ import annotations

from collections.abc import Callable
from copy import copy
from dataclasses import replace
from pathlib import Path

from pal.skill.native_publication import publish_declarations
from pal.skill.decorators import descriptor_from_skill_blueprint
from pal.core.module_registry import MODULE_TIER_DETACHABLE
from pal.execution import native_tool_facet as facet
from pal.execution.contracts import CapabilityResult
from pal.execution.result_snapshots import SnapshotFileEffects
from pal.plugins_builtin.native_service_guard import check_service_root, private_attachment
from pal.plugins_builtin.native_tool_support import FacetRegister, NativeToolMountError, bind_indirect_handler, mount_native_tool_provider
from pal.shared import IntrospectionCall, RuntimeStatus
from pal.shared.result_snapshot import ResultSnapshotRef
from pal.shared.tool_outcomes import EffectOutcome
from pal.web_fetch import BrowserServiceManager, WebFetchIntrospectionProvider, WebFetchService, browser_session_key
from pal.web_fetch.tools import BrowserScreenshotTool


_ACTIONS = (
    "inspect_browser_status", "read_browser_page", "capture_browser_snapshot", "find_browser_text",
    "click_browser_target", "fill_browser_field", "type_browser_text", "press_browser_key",
    "hover_browser_target", "select_browser_option", "set_browser_checked_state", "scroll_browser",
    "drag_browser_target", "resize_browser_viewport", "navigate_browser_history", "manage_browser_tabs",
    "handle_browser_dialog", "inspect_browser_layout", "evaluate_browser_script", "manage_browser_network_capture",
    "capture_browser_screenshot", "manage_browser_extension", "manage_browser_session",
)


class _Captures(SnapshotFileEffects):
    """Only unpublished browser files are held here. Portal decides their fate."""

    def __init__(self, root: Path):
        super().__init__(root)
        self.pending: set[ResultSnapshotRef] = set()

    def _publish_capture(self, ref: ResultSnapshotRef, *, lifetime: str, call_id: str) -> None:
        self.pending.add(ref)

    def discard(self, refs: tuple[ResultSnapshotRef, ...]) -> None:
        for ref in refs:
            if ref in self.pending:
                Path(ref.path).unlink(missing_ok=True)
                self.pending.remove(ref)


class _Browser(WebFetchIntrospectionProvider):
    def __init__(self, root: Path):
        super().__init__(WebFetchService(BrowserServiceManager(root)))
        self.root = str(root)
        self.captures = _Captures(root)
        self.published_snapshot_ids = private_attachment.get() == (root, "web_fetch")
        self.artifacts: facet.FacetArtifactPort | None = None

    def bind_artifacts(self, port: facet.FacetArtifactPort, descriptor: facet.FacetToolDescriptor) -> facet.FacetToolHandler:
        # This view borrows the mounted browser service and capture ledger.
        # Import and delivery custody must always see the same Artifact port.
        view = copy(self)
        view.artifacts = port
        return bind_indirect_handler(
            view, descriptor, lifecycle_scope=MODULE_TIER_DETACHABLE, custody=view.screenshot_custody,
        )

    def _lifetime(self, call: IntrospectionCall) -> str:
        lifetime = facet.turn_scope(self.root, call.meta.get("turn_id"))
        if not lifetime:
            raise ValueError("browser requires an active resident turn")
        return lifetime

    def _scope(self, call: IntrospectionCall) -> tuple[str, bool]:
        return browser_session_key(self._lifetime(call)), True

    def _capture(self, call: IntrospectionCall, label: str, text: str) -> ResultSnapshotRef:
        return self.captures.capture(text, call_id=call.meta["call_id"], lifetime=self._lifetime(call),
                                     coverage=f"captured {label.removesuffix('_file')} content")

    def _screenshot_tool(self, call: IntrospectionCall) -> BrowserScreenshotTool:
        port = self.artifacts
        return BrowserScreenshotTool(self.service, port.import_stored if port else None)

    def screenshot_custody(self, result: CapabilityResult) -> facet.FacetDeliveryHandle | None:
        if (result.structured or {}).get("registration") != "registered":
            return None
        port = self.artifacts
        handle = port.custody(result) if port else None
        if handle is None:
            raise NativeToolMountError("missing screenshot delivery owner")
        return handle

    def custody(self, result: CapabilityResult) -> facet.FacetDeliveryHandle | None:
        # A page mutation cannot be undone or retried on a conversation abort.
        if result.status == RuntimeStatus.OK and (
            result.effect_receipt is None or result.effect_receipt.outcome is not EffectOutcome.APPLIED
        ):
            raise NativeToolMountError("missing browser operation receipt")
        refs = tuple(result.snapshot_refs)
        if not refs:
            return None
        if not self.captures.pending.issuperset(refs):
            raise NativeToolMountError("unowned browser snapshot")
        return facet.FacetDeliveryHandle(
            commit=lambda: True, abort=lambda: self.captures.discard(refs),
            acknowledge=lambda: self.captures.discard(refs) if self.published_snapshot_ids else self.captures.pending.difference_update(refs),
        )


PAL_TOOL_FACET_API = 2


def register_native_tools(register: FacetRegister, runtime_root: Path,
                          set_approval_policy: Callable[[facet.FacetApprovalPolicy], None]) -> facet.FacetToolSession:
    raise NativeToolMountError("web_fetch requires an installed resident attachment")


def register_service_native_tools(register: FacetRegister, runtime_root: Path,
                                  set_approval_policy: Callable[[facet.FacetApprovalPolicy], None], *, enabling: bool = False) -> facet.FacetToolSession:
    check_service_root(runtime_root, "web_fetch", enabling=enabling)
    provider = _Browser(runtime_root)
    publication = publish_declarations(descriptor_from_skill_blueprint(item, module_id="web_fetch")
                                       for item in provider.__skill_blueprints__)
    custody = dict.fromkeys(_ACTIONS, provider.custody)
    custody["capture_browser_screenshot"] = provider.screenshot_custody
    session = mount_native_tool_provider(
        register, provider, module_id="web_fetch", lifecycle_scope=MODULE_TIER_DETACHABLE,
        detachable=True, actions=_ACTIONS, custody=custody, run_coroutines=True,
    )

    def close() -> None:
        try:
            if session.close:
                session.close()
        finally:
            try:
                provider.service.shutdown_sync()
            finally:
                provider.captures.discard(tuple(provider.captures.pending))

    return replace(session, close=close, publication=publication, artifact_consumer=("capture_browser_screenshot", provider.bind_artifacts))
