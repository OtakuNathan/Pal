"""Human-only pairing command. No phone credential or model tool is registered here."""
from pathlib import Path

from pal.control.contracts import ControlAction, ControlCommandInvocation, ControlCommandSpec
from pal.core.control_action_registry import ControlActionSpec
from pal.execution.native_tool_facet import FacetToolSession
from pal.foundation.sidecar import SidecarEndpoint, SidecarRpcClient, SidecarRpcError
from pal.plugins.native_controls import reply
from pal.plugins_builtin.native_service_guard import check_service_root

PAL_TOOL_FACET_API = 2


def register_service_native_tools(register, root: Path, set_approval_policy, *, enabling: bool = False, pairing=None) -> FacetToolSession:
    check_service_root(root, "android_pairing", enabling=enabling)
    client = None if pairing else SidecarRpcClient(SidecarEndpoint(root, "android_companion"), request_timeout_seconds=8, unix_only=True)

    def parse(invocation: ControlCommandInvocation) -> ControlAction:
        return ControlAction("android_pair", "android_pairing", args={"usage": bool(invocation.argv)})

    async def execute(action: ControlAction) -> None:
        if action.args["usage"]:
            await reply(action, "用法 /android_pair，请勿在命令里输入配对码。")
            return
        try:
            response = await pairing() if pairing else await client.request("open_pairing")
            message = response.get("message")
            if not isinstance(message, str) or not message or len(message) > 512:
                message = "手机配对服务响应异常，请检查 Android Companion。"
        except (OSError, SidecarRpcError, EOFError, ValueError, LookupError, BufferError, RuntimeError, AttributeError):
            message = "未收到配对回执，请检查 Android Companion 通道是否在线，再重新获取配对码。"
        await reply(action, message)

    return FacetToolSession(
        control_commands=(ControlCommandSpec(
            name="android_pair", handler=parse, description="配对一台新的 Android 手机",
            usage="/android_pair", show_in_panel=True, panel_button=True, panel_label="配对手机",
        ),),
        control_action_handlers={"android_pair": ControlActionSpec(execute)},
    )
