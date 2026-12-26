"""Run the Menus fixtures with a synthetic disc and loopback HTTP. No game process."""
# SPDX-License-Identifier: GPL-2.0-or-later
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from menu_archive_site import site


def archive(marker, door_tone, icon_tone=50, displayed_icon=50, door_shift=0):
    data = bytearray(0x100)
    data[0] = marker
    reloc = []

    def alloc(size):
        at = len(data)
        data.extend(bytes(size))
        return at

    def link(field, target):
        struct.pack_into(">I", data, field, target)
        reloc.append(field)

    joints = alloc(164 * 0x40)
    link(0x40, joints)
    for j in range(163):
        link(joints + j * 0x40 + 0x0c, joints + (j + 1) * 0x40)
    dobj, material, texture, image = (alloc(size) for size in (0x10, 0x18, 0x5c, 0x18))
    for j in (138, 139, 146, 147, 154, 155, 162, 163):
        link(joints + j * 0x40 + 0x10, dobj)
    for j in (138, 146, 154, 162):
        struct.pack_into(">ff", data, joints + j * 0x40 + 0x2c, door_shift, door_shift)
    link(dobj + 8, material)
    link(material + 8, texture)
    link(texture + 0x4c, image)
    link(image, len(data))
    struct.pack_into(">HHI", data, image + 4, 128, 200, 3)
    data.extend(bytes([255, door_tone]) * (128 * 200))
    plate, fg, material, texture, image = (alloc(size) for size in (0x10, 0x10, 0x18, 0x5c, 0x18))
    link(joints + 16 * 0x40 + 0x10, plate)
    link(plate + 4, fg)
    link(fg + 8, material)
    link(material + 8, texture)
    link(texture + 0x4c, image)
    link(image, len(data))
    struct.pack_into(">HHI", data, image + 4, 64, 56, 3)
    data.extend(bytes([255, icon_tone]) * (64 * 56))
    # The texture animation selects the displayed fighter image. An editor can
    # replace the static image field and leave that frame on its original pixels.
    mats = alloc(17 * 12)
    link(0x48, mats)
    for j in range(16):
        link(mats + j * 12 + 4, mats + (j + 1) * 12)
    back, front, anim, frames = (alloc(size) for size in (16, 16, 24, 4))
    link(mats + 16 * 12 + 8, back)
    link(back, front)
    link(front + 8, anim)
    link(anim + 12, frames)
    struct.pack_into(">HH", data, anim + 20, 1, 0)
    if displayed_icon != icon_tone:
        image = alloc(0x18)
        link(image, len(data))
        struct.pack_into(">HHI", data, image + 4, 64, 56, 3)
        data.extend(bytes([255, displayed_icon]) * (64 * 56))
    link(frames, image)
    body = data + struct.pack(f">{len(reloc)}I", *sorted(reloc)) + bytes(8) + b"MnSelectChrDataTable\0"
    return struct.pack(">8I", 32 + len(body), len(data), len(reloc), 1, 0, 0, 0, 0) + body


def mountable_disc(asset):
    header = bytearray(0x440)
    header[:6] = b"GALE01"
    fst = struct.pack(">6I", 0x01000000, 0, 2, 0, 0x480, len(asset)) + b"MnSlChr.usd\0"
    struct.pack_into(">III", header, 0x424, len(header), len(fst), len(fst))
    disc = header + fst
    return disc.ljust(0x480, b"\0") + asset


def main(kind, exe):
    exe = str(Path(exe).resolve())
    priority = subprocess.BELOW_NORMAL_PRIORITY_CLASS if os.name == "nt" else 0
    with tempfile.TemporaryDirectory(prefix="menu_archive_", dir=Path.cwd()) as scratch:
        root = Path(scratch)
        if kind == "disc":
            subprocess.run([exe, scratch], cwd=root, check=True, timeout=20, creationflags=priority)
            return
        (root / "fixture.iso").write_bytes(mountable_disc(archive(1, 30)))
        (root / "door-alignment.dat").write_bytes(archive(1, 30, door_shift=-0.125))
        with site(archive(2, 240, 180), archive(3, 30, displayed_icon=180), b"bad") as (url, requests, _):
            env = dict(os.environ, MELEE_AGENT_COPY="1", MELEE_TEST_MOD_BROWSER_API=url,
                       TMP=scratch, TEMP=scratch, TMPDIR=scratch)
            subprocess.run([exe, str(root)], cwd=root, env=env, timeout=35, check=True, creationflags=priority)
        listing = "/api/public/v1/mods"
        assert requests[listing, "other", ""] >= 1 and requests[listing, "other", "outage"] >= 1, requests
        assert not requests[listing, "menu", ""], requests
        assert [requests[f"/files/{file}", "", ""] for file in range(101, 106)] == [2, 3, 0, 1, 1], requests
        assert requests["/preview.png", "", ""] >= 1, requests
        print("Menus list, install and preview calls stayed on the expected loopback routes")


if __name__ == "__main__":
    main(*sys.argv[1:])
