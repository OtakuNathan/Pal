"""Private artifact attachment. All capabilities share this process."""
import asyncio
import hashlib
import json
from dataclasses import replace
from tempfile import TemporaryDirectory
import logging
import os
from secrets import token_hex
from time import monotonic
from pal.execution.native_tool_facet import IncomingArtifact, private_call_scope
from pal.shared.artifact_representation import represent
from pathlib import Path

from pal.foundation.artifact import ArtifactIngestor
from pal.plugins.image_peer import IMAGE_SERVICE, MAX_IMAGE
from pal.plugins.sidecar import Delivery
from pal.plugins.tool_sidecar import ToolProcess, reservation
from pal.shared import RuntimeStatus
from pal.plugins_builtin.artifact.native_tools import register_native_tools


class _ArtifactOwner(ToolProcess):
    def __init__(self, root: Path):
        super().__init__("artifact", root, register_native_tools)
        # The private database belongs to one resident. Preserve visibility
        # across idle eviction, attachment replacement and host restart.
        self.scope = "pal:resident"
        self._staged: dict[tuple[str, str], tuple[float, IncomingArtifact]] = {}
        self._images: dict[tuple[str, str], tuple[float, Delivery]] = {}
        self._writing = 0

    def _expire(self) -> None:
        # A missing acknowledgement does not prove refusal. Keep the original
        # under its normal TTL and release only the short-lived abort right.
        for key, (expiry, _) in tuple(self._images.items()):
            if expiry <= monotonic():
                self._images.pop(key)
                logging.warning("Image delivery not confirmed, keeping managed original")
        for key, (expiry, _) in tuple(self._staged.items()):
            if expiry <= monotonic():
                self._staged.pop(key)
                logging.warning("Attachment acceptance not confirmed, keeping managed original")

    def idle(self) -> bool:
        self._expire()
        return not self._staged and not self._images and not self._writing and super().idle()

    def _coordinates(self, turn: str, reference: str) -> bytes:
        from PIL import Image

        item = self.session.artifacts.info_for_turn(reference, turn)["artifact"]
        if item["source_channel"] != "android_browser" or item["kind"] != "image":
            raise ValueError("Not a phone screenshot")
        data = item["metadata"]
        path = Path(data["local_file"]["preferred_path"])
        with Image.open(path) as image:
            width, height = image.size
        with path.open("rb") as stream:
            digest = hashlib.file_digest(stream, "sha256").hexdigest()
        return json.dumps(dict(basis=data["android_image"], width=width, height=height, sha256=digest)).encode()

    async def image(self, peer: str, body: bytes) -> bytes:
        self._expire()
        pos = body.find(b"\n", 0, 4097)
        if pos < 0 and len(body) > 4096:
            raise ValueError("Invalid image request")
        row = json.loads(body if pos < 0 else body[:pos])
        if not isinstance(row, list) or not row:
            raise ValueError("Invalid image request")
        if pos < 0 and row[0] in ("commit", "acknowledge", "abort"):
            action, ticket = row
            key = peer, ticket
            _, receipt = self._images.pop(key)
            if action == "commit":
                await receipt.commit()
                self._images[key] = monotonic() + 120, receipt
            elif action == "acknowledge":
                await receipt.acknowledge()
            else:
                await receipt.abort()
            return b"ok"
        if (len(row) < 3 or not all(isinstance(s, str) and s and "\0" not in s and len(s) <= 512
                                   for s in row[1:3])):
            raise ValueError("Invalid image scope")
        turn = row[1]
        token = private_call_scope.set((str(self.root), turn, self.scope))
        try:
            if pos < 0 and row[0] == "coordinates" and len(row) == 3 and peer == "android_browser":
                return await asyncio.to_thread(self._coordinates, turn, row[2])
            if (len(row) != 4 or row[0] != "register" or pos < 0 or not 0 < len(body)-pos-1 <= MAX_IMAGE
                    or not body.startswith(b"\x89PNG\r\n\x1a\n", pos+1) or Path(row[2]).name != row[2]
                    or not row[2].lower().endswith(".png") or not isinstance(row[3], dict)):
                raise ValueError("Invalid screenshot")
            meta = row[3]
            if meta:
                basis = meta.get("android_image")
                if (peer != "android_browser" or set(meta) != {"android_image"} or not isinstance(basis, dict)
                        or set(basis) != {"v", "device", "session", "viewport_width", "viewport_height"}
                        or basis["v"] != 1 or not all(isinstance(basis[k], str) and basis[k] for k in ("device", "session"))
                        or not all(type(basis[k]) is int and 0 < basis[k] <= 65536
                                   for k in ("viewport_width", "viewport_height"))):
                    raise ValueError("Invalid phone screenshot basis")
            if self._writing >= 4 or len(self._images) + self._writing >= 32:
                raise BufferError("Image intake busy")
            self._writing += 1
            try:
                with TemporaryDirectory(dir=self.root) as staging:
                    stored = await asyncio.to_thread(
                        ArtifactIngestor(Path(staging)).store_bytes, channel_kind=peer, bucket_id="screenshot",
                        file_name=row[2], content=body[pos+1:], mime_type="image/png",
                    )
                    result = await self.session.artifacts.import_stored(replace(stored, metadata=meta), turn, peer)
                info = result.structured or {}
                reference = info.get("artifact_id")
                if result.status != RuntimeStatus.OK:
                    return json.dumps(["refused", info.get("reason", "image_registration_failed"), reference]).encode()
                handle = self.session.artifacts.custody(result)
                message, = result.context_messages
                if (not reference or handle is None or message.semantic_kind != "artifact_import"
                        or message.artifact_ids != (reference,)):
                    raise ValueError("Missing image import receipt")
                ticket = token_hex(16)
                self._images[peer, ticket] = monotonic() + 120, reservation(handle)
                return json.dumps(["registered", reference, ticket, message.content]).encode()
            finally:
                self._writing -= 1
        finally:
            private_call_scope.reset(token)

    async def ingest(self, peer: str, body: bytes) -> bytes:
        self._expire()
        pos = body.find(b"\n", 0, 4097)
        if pos < 0 and len(body) > 256:
            raise ValueError("Invalid settlement")
        row = json.loads(body if pos < 0 else body[:pos])
        if not isinstance(row, list) or not all(isinstance(s, str) and "\0" not in s for s in row):
            raise ValueError("Invalid attachment request")
        if pos < 0:
            if len(row) != 2 or row[0] not in ("accept", "abort"):
                raise ValueError("Invalid attachment decision")
            key = peer, row[1]
            _, receipt = self._staged.pop(key)
            if row[0] == "abort" and not await asyncio.to_thread(receipt.abort):
                return b"cleanup_pending"
            return b"ok"
        if (len(row) != 3 or row[0] != "receive" or not row[1] or len(row[1]) > 1024
                or len(row[2]) > 128 or len(body) - pos - 1 > 20 * 1024 * 1024):
            raise ValueError("Invalid incoming attachment")
        if self._writing >= 4 or len(self._staged) + self._writing >= 32:
            raise BufferError("Attachment intake busy")
        self._writing += 1
        try:
            receipt = await asyncio.to_thread(self.session.artifacts.receive, self.scope, peer, row[1], row[2], body[pos+1:])
            ticket = token_hex(16)
            self._staged[peer, ticket] = monotonic() + 120, receipt
            return json.dumps([receipt.artifact_id, receipt.file_name, receipt.size_bytes, ticket]).encode()
        finally:
            self._writing -= 1


def build(root: Path) -> ToolProcess:
    service = _ArtifactOwner(root)
    service.peers.services[IMAGE_SERVICE] = service.image
    service.peers.services["artifact.ingest.v1"] = service.ingest

    async def read(_peer: str, body: bytes) -> bytes:
        reference, representation, turn = json.loads(body)
        if not all(isinstance(s, str) and s and len(s) <= 512 for s in (reference, representation, turn)):
            raise ValueError("Invalid representation request")
        token = private_call_scope.set((str(root), turn, service.scope))
        try:
            return represent(lambda: service.session.artifacts.info_for_turn(reference, turn), representation).encode()
        finally:
            private_call_scope.reset(token)

    service.peers.services["artifact.read.v1"] = read
    return service


if __name__ == "__main__":
    build(Path(os.environ["PAL_PLUGIN_STATE"])).run()
