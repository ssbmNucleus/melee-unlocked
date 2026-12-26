"""Pin the local texture source with tiny generated PNGs and a private executable directory."""
# SPDX-License-Identifier: GPL-2.0-or-later
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

IDENTITY = "tex1_4x4_bc5f813b4fab17b8_6"
COMPANION = "tex1_108x20_c68e0bb8472069de_14"


def png(path, rgba):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(b"\x89PNG\r\n\x1a\n"
                     + chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(b"\0" + bytes(rgba)))
                     + chunk(b"IEND", b""))


def main():
    built = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix="mu_texture_source_") as tmp:
        root = Path(tmp)
        exe = root / built.name
        shutil.copyfile(built, exe)
        local = root / "TexturePacks" / "A test pack"
        dolphin = root / "Load" / "Textures" / "GALE01" / "A test pack"
        red, blue = (255, 0, 0, 255), (0, 0, 255, 255)
        png(dolphin / (IDENTITY + ".png"), red)
        png(local / (IDENTITY + ".png"), blue)
        png(local / (IDENTITY + "_mip1.png"), red)
        png(local / (COMPANION + ".png"), blue)
        png(root / "companion.png", red)
        subprocess.run([str(exe)], cwd=root, timeout=20, check=True)


if __name__ == "__main__":
    main()
