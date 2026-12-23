"""Generate a new Bot binding offline without handling its Bot Token."""
import argparse
import json
import os
from pathlib import Path
import re
import secrets

parser = argparse.ArgumentParser()
parser.add_argument("identifier")
parser.add_argument("bot_id")
parser.add_argument("endpoint")
parser.add_argument("origin")
parser.add_argument("destination", type=Path)
args = parser.parse_args()
if not re.fullmatch("[A-Za-z0-9_-]{1,128}", args.identifier):
    parser.error("invalid tenant identifier")
if not re.fullmatch("[1-9][0-9]{0,18}", args.bot_id) or not args.endpoint:
    parser.error("invalid Bot ID or endpoint")
if not re.fullmatch(r"https://[a-zA-Z0-9.-]+(:[0-9]+)?", args.origin):
    parser.error("use a bare HTTPS origin without a trailing slash")
os.umask(0o077)
args.destination.mkdir(mode=0o700)
secret, consumer = secrets.token_urlsafe(32), secrets.token_urlsafe(32)
identity = dict(id=args.identifier, origin=args.origin, bot=args.bot_id)
for filename, data in (
    ("tenants.json", {args.identifier: dict(bot=args.bot_id, secret=secret, consumer=consumer)}),
    ("webhook.json", dict(identity, secret=secret)),
    ("update-source.json", dict(identity, consumer=consumer, mode="webhook_relay", endpoint=args.endpoint)),
):
    with (args.destination / filename).open("x") as out:
        json.dump(data, out)
