"""Legacy SDK exception contracts without loading SDKs for native failures.

A provider SDK can only have produced one of its concrete exception classes
if its Python package is already loaded. Use explicit class imports inside
that legacy boundary rather than probing arbitrary module attributes.
"""
from __future__ import annotations

import sys
from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from anthropic import APIStatusError as AnthropicStatusError
    from openai import APIStatusError as OpenAIStatusError


def openai_status_error(error: BaseException) -> OpenAIStatusError | None:
    if sys.modules.get("openai") is None:
        return None
    from openai import APIStatusError
    return error if isinstance(error, APIStatusError) else None


def sdk_status_error(error: BaseException) -> OpenAIStatusError | AnthropicStatusError | None:
    openai = openai_status_error(error)
    if openai is not None:
        return openai
    if sys.modules.get("anthropic") is not None:
        from anthropic import APIStatusError
        if isinstance(error, APIStatusError):
            return error
    return None


def is_openai_item_conflict(error: BaseException) -> bool:
    if sys.modules.get("openai") is None:
        return False
    from openai import APIError
    return isinstance(error, APIError) and error.code == "item_conflict"
