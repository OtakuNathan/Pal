"""Extract a private forensic copy. Never write to the resident journal."""
import argparse
import json
import os
from pathlib import Path

from pal.foundation.encryption import EncryptedJsonEnvelopeCodec


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="new private plaintext file")
    args = parser.parse_args()
    source = args.runtime_root / "data/diagnostics/resident-l1.fernet"
    purpose = "pal-resident-debug-v1"
    codec = EncryptedJsonEnvelopeCodec(args.runtime_root, purpose, read_only=True)
    try:
        data = codec.decrypt(source.read_text("ascii"))
        if data.get("format") != purpose or not isinstance(data.get("l1_turns"), list):
            parser.error("unexpected resident diagnostic format")
        fd = os.open(args.output, os.O_WRONLY | os.O_EXCL | os.O_CREAT, 0o600)
        with os.fdopen(fd, "w", encoding="utf-8") as output:
            json.dump(data, output, indent=2, ensure_ascii=False)
            output.write("\n")
    except (ValueError, OSError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
