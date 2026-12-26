"""Generated notices shared by the native client packagers."""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def json_notice():
    """nlohmann/json's MIT notice: json.hpp carries only an SPDX tag, so the text is in LICENSE.MIT beside it."""
    text = (ROOT / "port/third_party/nlohmann/LICENSE.MIT").read_text(encoding="utf-8")
    if not re.search(r"Permission is hereby\s+granted", text):
        raise SystemExit("port/third_party/nlohmann/LICENSE.MIT: MIT notice not found")
    return text.strip("\n") + "\n"


def imgui_font_notice():
    """The fonts compiled into Dear ImGui carry their own MIT notices (imgui_draw.cpp)."""
    text = (ROOT / "port/third_party/imgui/imgui_draw.cpp").read_text(encoding="utf-8")
    blocks = re.findall(r"// \[SECTION\] Default font data \(([^)]+)\)\n//-+\n((?://.*\n)+?)//-+\n", text)
    if not blocks:
        raise SystemExit("imgui_draw.cpp: embedded font notices not found")
    mit = (ROOT / "port/third_party/imgui/LICENSE.txt").read_text(encoding="utf-8")
    grant = re.search(r"Permission is hereby\s+granted", mit)
    if not grant:
        raise SystemExit("imgui LICENSE.txt: MIT permission text not found")
    lines = ["Fonts compiled into Dear ImGui (port/third_party/imgui/imgui_draw.cpp), MIT License:", ""]
    for name, notice in blocks:
        lines += [name] + ["  " + line[2:].strip() for line in notice.splitlines()] + [""]
    return "\n".join(lines) + "\n" + mit[grant.start():]
