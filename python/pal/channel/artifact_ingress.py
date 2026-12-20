"""Narrow, single-use channel custody at the file owner's process boundary."""
from __future__ import annotations

from dataclasses import dataclass
import json

from pal.channel.native_physical_provider import PeerCall

SERVICE = "artifact.ingest.v1"


@dataclass(frozen=True, slots=True)
class FileReceipt:
    artifact_id: str
    file_name: str
    size_bytes: int
    ticket: str
    call: PeerCall

    async def settle(self, accepted: bool) -> bool:
        operation = "accept" if accepted else "abort"
        return await self.call(SERVICE, json.dumps([operation, self.ticket]).encode()) == b"ok"


async def ingest(call: PeerCall, name: str, mime: str, data: bytes) -> FileReceipt:
    header = json.dumps(["receive", name, mime], ensure_ascii=False).encode()
    if len(header) > 4096:
        raise ValueError("Invalid attachment metadata")
    raw = await call(SERVICE, header + b"\n" + data)
    identity, filename, size, ticket = json.loads(raw)
    if (not all(isinstance(v, str) and v and len(v) <= 4096 for v in (identity, filename, ticket))
            or type(size) is not int or size != len(data)):
        raise ValueError("Malformed attachment receipt")
    return FileReceipt(identity, filename, size, ticket, call)
