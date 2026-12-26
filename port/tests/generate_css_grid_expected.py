"""Generate reference layout checksums using the Nucleus app's Python port."""
import argparse
import importlib.util
import math
import struct

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("menu_grid", help="path to the app's menu_grid.py")
args = parser.parse_args()
spec = importlib.util.spec_from_file_location("menu_grid", args.menu_grid)
app = importlib.util.module_from_spec(spec)
spec.loader.exec_module(app)

for count in range(26, 59):
    layout = app.auto_css_layout([{"fighter": slot} for slot in range(count)], {})
    digest = 2166136261
    for cell in layout["icons"]:
        x, y, sx, sy = (cell[key] for key in ("x", "y", "scaleX", "scaleY"))
        half_w = cell["collisionSizeX"] * sx / 2
        half_h = cell["collisionSizeY"] * sy / 2
        for value in (x, y, sx, sy, x - half_w, x + half_w, y + half_h, y - half_h):
            for byte in struct.pack("<i", math.floor(value * 10000 + 0.500001)):
                digest = ((digest ^ byte) * 16777619) & 0xFFFFFFFF
    print(f"    0x{digest:08X}u,  // {count} cells")
