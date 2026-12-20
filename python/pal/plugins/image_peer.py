"""One screenshot producer call, one artifact receipt on the granted peer stream."""
from __future__ import annotations

import asyncio
import hashlib
import json
from pathlib import Path

from pal.execution.contracts import CapabilityResult
from pal.execution.native_tool_facet import FacetArtifactPort, FacetDeliveryHandle
from pal.foundation.artifact import StoredArtifact
from pal.plugins.peers import Client
from pal.shared import RuntimeStatus
from pal.shared.tool_protocol import ToolContextMessageIR

IMAGE_SERVICE = "artifact.image.v1"
MAX_IMAGE = 20 * 1024 * 1024


def _read(stored: StoredArtifact) -> bytes:
    if not 0 < stored.size_bytes <= MAX_IMAGE:
        raise ValueError("Screenshot must fit the artifact intake limit")
    with Path(stored.local_cached_path).open("rb") as stream:
        content = stream.read(stored.size_bytes + 1)
    if len(content) != stored.size_bytes or hashlib.sha256(content).hexdigest() != stored.sha256:
        raise ValueError("Screenshot changed before import")
    return content


class ImagePeer:
    def __init__(self, client: Client, turn: str):
        self._client = client
        self._turn = turn
        self._receipt: tuple[str, str] | None = None

    async def import_stored(self, stored: StoredArtifact, turn: str, channel: str) -> CapabilityResult:
        if self._receipt or turn != self._turn:
            raise ValueError("Image registration outside its delivery")
        content = await asyncio.to_thread(_read, stored)
        header = json.dumps(["register", turn, Path(stored.local_cached_path).name, stored.metadata]).encode()
        row = json.loads(await self._client.call(header + b"\n" + content))
        if row[0] == "refused":
            return CapabilityResult(status=RuntimeStatus.ERROR, llm_text="Image import failed",
                                    structured={"reason": row[1], "artifact_id": row[2]})
        status, reference, token, context = row
        if status != "registered" or not all(isinstance(s, str) and s for s in (reference, token, context)):
            raise ValueError("Incomplete image receipt")
        self._receipt = reference, token
        message = ToolContextMessageIR(content=context, semantic_kind="artifact_import", artifact_ids=(reference,))
        return CapabilityResult(status=RuntimeStatus.OK, llm_text="Image registered",
                                structured={"artifact_id": reference}, context_messages=(message,))

    async def coordinates(self, reference: str) -> dict:
        return json.loads(await self._client.call(json.dumps(["coordinates", self._turn, reference]).encode()))

    def custody(self, result: CapabilityResult) -> FacetDeliveryHandle | None:
        if not self._receipt or (result.structured or {}).get("artifact_id") != self._receipt[0]:
            return None
        _, token = self._receipt
        self._receipt = None

        async def decide(action: str) -> bool:
            # Never reacquire or replay against a replacement artifact owner.
            if await self._client.call(json.dumps([action, token]).encode()) != b"ok":
                raise RuntimeError("Image delivery was not confirmed")
            return True

        async def abort() -> None:
            await decide("abort")

        async def acknowledge() -> None:
            await decide("acknowledge")

        return FacetDeliveryHandle(commit=lambda: decide("commit"), abort=abort, acknowledge=acknowledge)

    def port(self) -> FacetArtifactPort:
        def unavailable(_reference: str, _turn: str) -> dict:
            raise PermissionError("Image import grants no artifact read authority")

        return FacetArtifactPort(self.import_stored, self.custody, unavailable)
