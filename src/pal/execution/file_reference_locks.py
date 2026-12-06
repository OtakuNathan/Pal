"""Process stripes loaded only by the reference file CAS implementation."""
import threading

from pal.execution.file_tool_contracts import MUTATION_LOCK_BUCKET_COUNT

MUTATION_LOCKS = tuple(threading.RLock() for _ in range(MUTATION_LOCK_BUCKET_COUNT))
