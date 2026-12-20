"""Read the selected endpoint's provider-private physical settings.

The Native Channel owner has already admitted the endpoint identity.
This one read-only projection doesn't create a repository, change
configuration, or enumerate other endpoints.
"""
from __future__ import annotations

from contextlib import closing
import sqlite3
from typing import cast

from pal.channel.native_data import EndpointRecord, Row
from pal.channel.native_physical_provider import PhysicalBinding


def read_physical_endpoint(binding: PhysicalBinding) -> EndpointRecord:
    if binding.endpoint_record is not None:
        record = EndpointRecord.decode(binding.endpoint_record)
        if (record.endpoint_id != binding.endpoint or record.channel_kind != binding.kind
                or record.enabled is not True or record.detached_at is not None):
            raise ValueError("physical endpoint registration differs")
        return record
    database = binding.runtime_root / "pal.sqlite3"
    if database.is_symlink() or not database.is_file():
        raise ValueError("physical endpoint database unavailable")
    uri = database.resolve(strict=True).as_uri() + "?mode=ro"
    with closing(sqlite3.connect(uri, uri=True)) as connection:
        row = connection.execute(
            "SELECT endpoint_id,channel_kind,binding_key,enabled,max_message_chars,"
            "preferred_parse_mode,segment_by_default,preserve_code_blocks,supports_typing,"
            "supports_receipt_marker,supports_message_edit,binding_metadata,send_policy_blob,"
            "created_at,updated_at,detached_at FROM channel_endpoints WHERE endpoint_id=?",
            (binding.endpoint,),
        ).fetchone()
    if row is None or row[0] != binding.endpoint or row[1] != binding.kind or row[3] != 1 or row[15] is not None:
        raise ValueError("physical endpoint registration differs")
    if any(type(row[index]) is not int or row[index] not in (0, 1) for index in (3, 6, 7, 8, 9, 10)):
        raise ValueError("physical endpoint flags are invalid")
    values = list(row)
    for index in (3, 6, 7, 8, 9, 10):
        values[index] = bool(values[index])
    return EndpointRecord.decode(cast(Row, tuple(values)))
