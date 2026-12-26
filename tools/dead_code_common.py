"""Shared build and source scope for the opt-in dead-code reports."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

from build_jobs import compile_options, compiler_pool, configured_jobs, machine_cache
from run_tests import ROOT, cache_value, tool
from windows_build_env import configure_ninja_msvc, ninja_msvc_env

REPORTS = ROOT / "build-gcc/dead-code"
HOST = ROOT / "build-host"
GAME = ROOT / "build-gcc"
CACHE = machine_cache() / "dead-code-tools"
SOURCE_SUFFIXES = {".c", ".cc", ".cpp", ".cxx", ".h", ".hpp", ".inl", ".mm", ".py"}
VENDORED = {"third_party", "extern", "generated", "MexTK", "vendor"}
GENERATED = {"port/runtime/host/user_gecko_targets.h"}
IMPORTED = ("melee/src/", "tools/mexft/m-ex/")


def first_party_files(*roots):
    """Use tracked source paths so generated build and staging files cannot enter the reports."""
    git = shutil.which("git")
    data = subprocess.check_output([git, "ls-files", "-z", "--", *roots], cwd=ROOT)
    return sorted(
        path.as_posix() for name in data.decode("utf-8").split("\0")
        if (path := Path(name)).suffix.lower() in SOURCE_SUFFIXES
        and not VENDORED.intersection(path.parts) and not name.endswith(".gen.h")
        and name not in GENERATED and not name.startswith(IMPORTED)
        and (ROOT / path).is_file()
    )


def save_json(path, report):
    path.parent.mkdir(parents=True, exist_ok=True)
    pending = path.with_name(f".{path.name}.{os.getpid()}.tmp")
    pending.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    pending.replace(path)
    print(path, flush=True)


def local_tool(name):
    path = CACHE / "venv" / ("Scripts" if os.name == "nt" else "bin") / (
        name + (".exe" if os.name == "nt" else "")
    )
    if not path.is_file():
        sys.exit(f"Install {name} in {CACHE / 'venv'} (see docs/guide/build-and-run.md)")
    return str(path)


def configure(build, seed, *options):
    """Reuse the worktree's Ninja profile and toolchain in a separate analysis build."""
    source = cache_value(seed, "CMAKE_HOME_DIRECTORY")
    generator = cache_value(seed, "CMAKE_GENERATOR")
    if not generator.startswith("Ninja"):
        sys.exit(f"Configure the worktree's Ninja developer profile first: {seed}")
    keys = (
        "CMAKE_MAKE_PROGRAM", "CMAKE_C_COMPILER", "CMAKE_CXX_COMPILER",
        "CMAKE_BUILD_TYPE", "CMAKE_CONFIGURATION_TYPES", "CMAKE_TOOLCHAIN_FILE",
        "MELEE_MINGW_ROOT", "MELEE_DECOMP_DIR", "TMCE_UPSTREAM_DIR",
        "MELEE_CCACHE_DIR", "MELEE_CCACHE_MAXSIZE", "MELEE_CCACHE_PROGRAM",
    )
    settings = [f"-D{key}={value}" for key in keys if (value := cache_value(seed, key))]
    for line in (seed / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace").splitlines():
        key, marker, value = line.partition(":BOOL=")
        if marker and key.startswith(("MELEE_", "MU_")):
            settings.append(f"-D{key}={value}")
    host = Path(source).resolve() == ROOT
    env = ninja_msvc_env(seed) if host else None
    if host and env is None:
        compiler = Path(cache_value(seed, "CMAKE_CXX_COMPILER"))
        vs = next(parent.parent for parent in compiler.parents if parent.name == "VC")
        env = configure_ninja_msvc(build, vs)
    if host:
        build.mkdir(parents=True, exist_ok=True)
        if (metadata := seed / "msvc-build-environment.json").is_file():
            shutil.copyfile(metadata, build / metadata.name)
    subprocess.run(
        [tool("cmake"), "-S", source, "-B", str(build), "-G", generator, *settings,
         f"-DPython3_EXECUTABLE={sys.executable}", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", *options],
        check=True, **compile_options(env),
    )


def build_targets(build, *targets, log, verbose_link=False):
    cmd = [tool("cmake"), "--build", str(build), "--config", "Release",
           "--target", *targets, "--", f"-j{configured_jobs()}"]
    options = compile_options(ninja_msvc_env(build))
    if verbose_link:
        options["env"]["VERBOSE"] = "1"  # CMake's vs_link_exe otherwise drops successful linker output.
    with compiler_pool(label=build.name), log.open("w", encoding="utf-8") as output:
        print(f"Building {', '.join(targets)}; log: {log}", flush=True)
        subprocess.run(cmd, check=True, stdout=output, stderr=subprocess.STDOUT, **options)
