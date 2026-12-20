"""Represent one scoped local file without granting the caller directory access."""
import base64
from collections.abc import Callable
from pathlib import Path
from typing import Any

_REPRESENTATIONS = frozenset({'path', 'url', 'data_url', 'base64'})
_MAX_ENCODED_SOURCE_BYTES = 8 * 1024 * 1024


def represent(info: Callable[[], dict[str, Any]], representation: str) -> str:
    """Convert only the representation returned by a scoped Artifact lookup."""
    if representation not in _REPRESENTATIONS:
        raise ValueError('Unsupported artifact representation')
    try:
        artifact = dict(info().get('artifact') or {})
        local = dict((artifact.get('metadata') or {}).get('local_file') or {})
        path_text = str(local.get('preferred_path') or '')
        if not path_text:
            raise ValueError('Artifact has no available local representation')
        path = Path(path_text)
        if not path.is_file():
            raise ValueError('Artifact local representation is unavailable')
        if representation == 'path':
            return str(path.resolve())
        # Read a bounded amount even if the file grows after stat().
        with path.open('rb') as source:
            raw = source.read(_MAX_ENCODED_SOURCE_BYTES + 1)
        if len(raw) > _MAX_ENCODED_SOURCE_BYTES:
            raise ValueError('Artifact exceeds the 8 MiB inline conversion limit; use a path-capable tool')
        encoded = base64.b64encode(raw).decode('ascii')
        if representation == 'base64':
            return encoded
        mime = str(local.get('preferred_mime_type') or artifact.get('mime_type') or 'application/octet-stream')
        # URL adaptation uses a data URL. No file publishing, HTTP fetching or
        # forwarding of credential-bearing ingestion URLs is implied.
        return f'data:{mime};base64,{encoded}'
    except ValueError:
        raise
    except (KeyError, ValueError, OSError) as exc:
        raise ValueError('Artifact is unavailable in this conversation or its local file cannot be read') from exc
