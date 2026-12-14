"""Dependency-free effect and retry vocabulary of the shared tool protocol."""
from enum import Enum


class EffectOutcome(str, Enum):
    NONE = "none"
    NOT_STARTED = "not_started"
    NOT_APPLIED = "not_applied"
    APPLIED = "applied"
    UNKNOWN = "unknown"


class RetryDirective(str, Enum):
    CORRECT_INPUT = "correct_input"
    SAFE = "safe"
    RECONCILE_FIRST = "reconcile_first"
    DO_NOT_RETRY = "do_not_retry"
