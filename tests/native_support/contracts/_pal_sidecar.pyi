"""Static interface of the extension in src/live/sidecar_module.cpp."""
from typing import Final

def unpack(frame: bytes, /) -> tuple[int, int, int, bytes]: ...
def respond(method: int, attachment: int, serial: int, accepted: bool, body: bytes, /) -> bytes: ...
def post_event(link: int, serial: int, body: bytes, /) -> bytes: ...
def event_receipt(link: int, serial: int, frame: bytes, /) -> tuple[bool, bytes]: ...
def acquire(link: int, serial: int, service: bytes, /) -> bytes: ...
def peer_request(link: int, serial: int, body: bytes, /) -> bytes: ...
def peer_receipt(link: int, serial: int, frame: bytes, /) -> tuple[bool, bytes]: ...

Handshake: Final[int]
Describe: Final[int]
ProbeIdle: Final[int]
Drain: Final[int]
Shutdown: Final[int]
Invoke: Final[int]
Cancel: Final[int]
Commit: Final[int]
Abort: Final[int]
Acknowledge: Final[int]
Control: Final[int]
Observation: Final[int]
Deadline: Final[int]
Projection: Final[int]
Configure: Final[int]
Turn: Final[int]
Links: Final[int]
Deliver: Final[int]
Receive: Final[int]
Attachment: Final[int]
Menu: Final[int]
Review: Final[int]
Recall: Final[int]
Mutation: Final[int]
Tokenize: Final[int]
Text: Final[int]
PostEvent: Final[int]
Task: Final[int]
Decision: Final[int]
Snapshot: Final[int]
Peer: Final[int]
Acquire: Final[int]
