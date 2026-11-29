"""Create deterministic, distinct preview/full PNGs for the offline host build."""
import argparse
import hashlib
import json
import struct
import zlib
from pathlib import Path


ROLES = ("poster", "hero", "logo", "icon")
DIMENSIONS = {"poster": (6, 9), "hero": (16, 9), "logo": (12, 4), "icon": (6, 6)}


def chunk(kind, payload):
    return (struct.pack(">I", len(payload)) + kind + payload
            + struct.pack(">I", zlib.crc32(kind + payload)))


def png(stem, width, height=None):
    if height is None:
        height = width
    color = hashlib.sha256(stem.encode("ascii")).digest()[:3]
    pixels = (b"\x00" + color * width) * height
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(pixels, 9)) + chunk(b"IEND", b""))


def create(directory):
    directory.mkdir(mode=0o700, parents=False, exist_ok=False)
    images = directory / "images"
    images.mkdir(mode=0o700)
    hashes = {}
    for match in (701, 702):
        for role in ROLES:
            for choice in (1, 2):
                for purpose, scale in (("preview", 1), ("full", 4)):
                    stem = f"{match}-{role}-{choice}-{purpose}"
                    width, height = DIMENSIONS[role]
                    data = png(stem, width * scale, height * scale)
                    (images / f"{stem}.png").write_bytes(data)
                    hashes[stem] = hashlib.sha256(data).hexdigest()
    (directory / "expected.json").write_text(json.dumps(hashes, indent=2) + "\n")
    (directory / "mode").write_text("ready\n")
    (directory / "counts.json").write_text(json.dumps(
        {"search": 0, "list": 0, "preview": 0, "full": 0, "by_role": {}}) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fresh_directory", type=Path)
    create(parser.parse_args().fresh_directory)
