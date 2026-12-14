"""Native-owned last accepted user route, independent of prompt/history IR."""
from __future__ import annotations

import json
from typing import Protocol, cast

from pal.foundation.native_contracts import bind_native_factory
from pal.control.contracts import ControlRoute

RouteValue = tuple[str, str, str, str, str | None]
RouteReceipt = tuple[int, int, int, int, RouteValue | None]


class _RoutePort(Protocol):
    def read(self) -> RouteReceipt: ...
    def save(self, value: RouteValue) -> RouteReceipt: ...


class _Module(Protocol):
    def ChannelUserRoute(self, root: str) -> _RoutePort: ...


class NativeUserRouteError(RuntimeError):
    def __init__(self, operation: str, code: int, system: int, extent: int, cleanup: int) -> None:
        self.code, self.system, self.extent, self.cleanup = code, system, extent, cleanup
        super().__init__(
            f"native user route {operation} refused (code={code}, system={system}, extent={extent}, cleanup={cleanup})"
        )


class NativeUserRoute:
    """Pure provider DTO converter; native owns disk publication and cache."""

    def __init__(self, module: object, root: str) -> None:
        native = cast(_Module, module)
        factory = bind_native_factory(lambda: ((), native.ChannelUserRoute), (),
                                      "native user route owner contract unavailable")
        self._owner = factory(root)

    @staticmethod
    def _value(operation: str, receipt: RouteReceipt) -> RouteValue | None:
        code, system, extent, cleanup, value = receipt
        if code:
            raise NativeUserRouteError(operation, code, system, extent, cleanup)
        if (operation == "save" and (extent != 1 or value is not None)) or (operation == "read" and extent != 0):
            raise RuntimeError("native user route receipt has an inconsistent publication extent")
        return value

    def read(self) -> ControlRoute | None:
        value = self._value("read", self._owner.read())
        if value is None:
            return None
        endpoint, channel, target_json, scope, correlation = value
        # Provider-specific data is opaque to the native business owner and
        # never materializes in the model's numeric/semantic IR.
        target = json.loads(target_json)
        if not isinstance(target, dict):
            raise RuntimeError("native user route omitted its opaque object")
        return ControlRoute(endpoint, channel, target, scope, correlation)

    def save(self, route: ControlRoute) -> None:
        target_json = json.dumps(route.reply_target, ensure_ascii=False, separators=(",", ":"))
        self._value("save", self._owner.save((route.endpoint_id, route.channel_kind, target_json,
                                             route.control_scope_key, route.correlation_id)))
