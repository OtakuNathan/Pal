"""Host-owned, explicitly granted model access for background assignments.

The host supplies individual configured endpoint rows on an inherited Portal
stream. Neither the task Manager nor the role receives provider credentials.
"""
from __future__ import annotations

import asyncio
import json
import os
from pathlib import Path
import sys
import tempfile

from pal.bunshin.role_model_front import ModelFront, SOCKET_HOST, model_admission, upstream_for
from pal.llm.cache_capabilities import public_policy_origin
from pal.llm.credentials import LLMCredentialResolver
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.secret_store import EncryptedFileSecretStore
from pal.plugins.sidecar import Plugin, rpc


class ModelAccess(Plugin):
    def __init__(self):
        super().__init__("model_access")
        self.directory = Path(os.environ["PAL_PLUGIN_STATE"])
        self.servers: list[ModelFront] = []

    async def operate(self, method, body):
        if method != rpc.Configure or self.servers:
            return None
        spec = json.loads(body)
        resolver = LLMCredentialResolver(secret_store=EncryptedFileSecretStore(Path(spec["secret_file"])))
        rows = []
        stage = "catalogue"
        index = -1
        try:
            for index, row in enumerate(spec["rows"]):
                stage = "declaration"
                key = row.pop("environment_key", None)
                for field in ("thinking_levels_blob", "input_modalities_blob", "output_modalities_blob", "capabilities_blob"):
                    row[field] = json.loads(row[field])
                for field in ("supports_tools", "supports_streaming", "supports_vision", "enabled"):
                    row[field] = bool(row[field])
                endpoint = LLMEndpointSpec.from_value(row)
                stage = "access"
                if not key and endpoint.auth_kind == "api_key_ref":
                    ref = resolver.secret_ref_for_endpoint(endpoint)
                    if ref:
                        key = resolver.secret_store.get_secret(ref)
                upstream = upstream_for(endpoint, key)
                stage = "listen"
                path = self.directory / f"m{index}.sock"
                listener = ModelFront(upstream, socket_path=path, allow=model_admission(endpoint))
                self.servers.append(listener)
                listener.start()
                public = endpoint.to_payload()
                public.update(credential_ref="PAL_ROLE_ACCESS",
                              base_url=public_policy_origin(endpoint.base_url) or f"http://{SOCKET_HOST}",
                              auth_kind="api_key_ref", notes=None)
                rows.append({"endpoint": public, "socket": path.name, "token": listener.token})
            stage = "publication"
            with tempfile.NamedTemporaryFile(mode="w", dir=self.directory, delete=False) as output:
                json.dump({"rows": rows, "settings": spec["settings"]}, output, allow_nan=False)
            os.replace(output.name, self.directory / "access.json")
        except Exception as exc:
            print(f"Task model access refused (row={index}, stage={stage}, {type(exc).__name__})", file=sys.stderr)
            await self.close()
            return None
        return b""

    async def close(self):
        (self.directory / "access.json").unlink(missing_ok=True)
        await asyncio.gather(*(asyncio.to_thread(listener.close) for listener in self.servers))
        self.servers.clear()


if __name__ == "__main__":
    ModelAccess().run()
