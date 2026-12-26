"""Load the x64 MSVC toolchain for a Ninja build outside a Developer Prompt."""

from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess


ENV_FILE = "msvc-build-environment.json"


def configure_ninja_msvc(build: Path, vs: Path) -> dict[str, str]:
    vcvars = vs / "VC/Auxiliary/Build/vcvars64.bat"
    cmd = Path(os.environ["SystemRoot"]) / "System32/cmd.exe"
    result = subprocess.run(f'"{cmd}" /d /s /u /c ""{vcvars}" >nul && set"',
                            executable=cmd, check=True, capture_output=True, encoding="utf-16-le",
                            errors="replace", creationflags=subprocess.CREATE_NO_WINDOW)
    values = dict(line.split("=", 1) for line in result.stdout.splitlines()
                  if "=" in line and not line.startswith("="))
    values = {key.upper(): value for key, value in values.items()}
    old_path = {os.path.normcase(item) for item in os.environ.get("PATH", "").split(os.pathsep)}
    sdk_paths = [Path(values[key]) for key in ("WINDOWSSDKDIR", "UNIVERSALCRTSDKDIR") if key in values]
    tool_roots = [vs, *sdk_paths]
    tool_paths = [item for item in values["PATH"].split(os.pathsep)
                  if item and (os.path.normcase(item) not in old_path
                               or any(Path(item).is_relative_to(root) for root in tool_roots))]
    overrides = {key: values[key] for key in ("INCLUDE", "LIB", "LIBPATH")}
    overrides["PATH"] = os.pathsep.join(tool_paths)
    build.mkdir(parents=True, exist_ok=True)
    (build / ENV_FILE).write_text(json.dumps(overrides) + "\n", encoding="utf-8")
    return ninja_msvc_env(build)


def ninja_msvc_env(build: Path) -> dict[str, str] | None:
    env_file = build / ENV_FILE
    if not env_file.is_file():
        return None
    overrides = json.loads(env_file.read_text(encoding="utf-8"))
    path = overrides.pop("PATH")
    env = {**os.environ, **overrides}
    if path:
        env["PATH"] = path + os.pathsep + env.get("PATH", "")
    return env
