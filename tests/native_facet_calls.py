"""Blocking observations of asynchronous fixture calls outside the resident."""
from concurrent.futures import Future

from pal.execution import native_tool_facet as facet


def invoke_tool_facet(root: str, request: facet.ToolFacetRequest) -> facet.ToolFacetReply:
    return invoke_tool_generation(root, 1, request)


def invoke_tool_generation(root: str, generation: int, request: facet.ToolFacetRequest) -> facet.ToolFacetReply:
    reply: Future[facet.ToolFacetReply] = Future()

    def receive(value: facet.ToolFacetReply) -> bool:
        reply.set_result(value)
        return True

    def decide(required: bool, mode: str, allowed: bool) -> str | None:
        return mode if not required or allowed else None

    if facet.start_admitted_tool_generation(root, generation, (request, decide), receive):
        return (False, False, "error", "", "", "python.tool_facet", "submission refused", False, False, None, None, None, (), None)
    return reply.result(timeout=60)


def invoke_service_deadline(root: str, generation: int, routes: facet.FacetDestinations) -> int:
    result: Future[int] = Future()

    def receive(value: int) -> bool:
        result.set_result(value)
        return True

    assert facet.start_service_deadline(root, generation, routes, receive) == 0
    return result.result(timeout=60)


def settle_tool_delivery_facet(root: str, token: str, action: int) -> int:
    result: Future[int] = Future()

    def receive(value: int) -> bool:
        result.set_result(value)
        return True

    if facet.start_tool_delivery(root, token, action, receive):
        return 1
    return result.result(timeout=60)


def release_tool_generation(root: str, generation: int) -> int:
    result: Future[int] = Future()

    def receive(value: int) -> bool:
        result.set_result(value)
        return True

    if facet.start_release_tool_generation(root, generation, receive):
        return 1
    return result.result(timeout=60)


def stage_tool_generation(root, base, generation, *args, **kwargs):
    import json
    value = facet.stage_tool_generation(root, base, generation, *args, **kwargs)
    if json.loads(value).get("rollback") and release_tool_generation(root, generation):
        return json.dumps({"ok": False, "error": "tool provider rollback failed"})
    return value
