#!/usr/bin/env python3
"""Turn a firmware binary into an update image: a 20-byte header and then the body.

    python3 tools/boot_image.py app.bin 2 app-2.img

Header, little endian: magic "MKMI", version, body size, CRC-32 of the body, CRC-32 of
the 16 bytes before it. The CRC finds damage. It is not a signature.
"""
import struct
import sys
import zlib
from pathlib import Path


def make_image(body, version):
    header = struct.pack("<4sIII", b"MKMI", version, len(body), zlib.crc32(body))
    return header + struct.pack("<I", zlib.crc32(header)) + body


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    Path(sys.argv[3]).write_bytes(make_image(Path(sys.argv[1]).read_bytes(), int(sys.argv[2])))
