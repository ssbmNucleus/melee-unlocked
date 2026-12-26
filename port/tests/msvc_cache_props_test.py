"""Check generated Visual Studio compiler-cache properties using a stand-in ccache."""
import argparse
from pathlib import Path
import shlex
import subprocess
import tempfile
import sys
import xml.etree.ElementTree as ET

from fixture_compiler import executable, require_cxx
from online_menu_test import ROOT
sys.path.insert(0, str(ROOT / "tools"))
from run_tests import tool


def native_path(value):
    # CMake quotes paths on Windows and shell-escapes them on POSIX hosts.
    if sys.platform == "win32":
        return Path(value.strip('"'))
    path, = shlex.split(value)
    return Path(path)


def props(directory, ccache, source, cmake):
    module = directory / "sourceport/cmake/ccache.cmake"
    module.parent.mkdir(parents=True)
    module.write_text(source, encoding="utf-8")
    cache = directory / "compiler cache"
    script = directory / "generate.cmake"
    script.write_text(f'''
cmake_minimum_required(VERSION 3.25)
set(CMAKE_GENERATOR "Visual Studio 17 2022")
set(MSVC TRUE)
set(CMAKE_BINARY_DIR "{directory.as_posix()}")
set(CMAKE_CXX_COMPILER "{ccache.as_posix()}")
set(MELEE_CCACHE ON CACHE BOOL "")
set(MELEE_CCACHE_PROGRAM "{ccache.as_posix()}" CACHE FILEPATH "")
set(MELEE_CCACHE_DIR "{cache.as_posix()}" CACHE PATH "")
include("{module.as_posix()}")
melee_ccache()
''', encoding="utf-8")
    subprocess.run([cmake, "-P", str(script)], cwd=directory, check=True, timeout=10)
    return ET.parse(directory / "Directory.Build.props").getroot(), cache


def run(case, cmake, override=None):
    source = (override or ROOT) / "sourceport/cmake/ccache.cmake"
    contents = source.read_text(encoding="utf-8")
    with executable("fake-ccache-version", '#include <cstdio>\nint main() { std::puts("ccache version 4.14.3"); }\n',
                    require_cxx(), []) as ccache:
        if ccache is None:
            return
        with tempfile.TemporaryDirectory(prefix="ccache-props-") as folder:
            projects = [props(Path(folder) / name, ccache, contents, cmake) for name in ("one", "two")]
            for project, cache in projects:
                groups = project.findall("PropertyGroup")
                assert len(groups) == 1
                properties = {child.tag: child.text for child in groups[0]}
                if case == "environment":
                    # Yielding a node during compilation could pass another project's cache configuration.
                    assert properties.get("ClYieldDuringToolExecution") == "false", properties
                    macros = {item.attrib["Include"]: item for item in project.findall("ItemGroup/BuildMacro")}
                    cache_macro = macros["CCACHE_DIR"]
                    assert cache_macro.findtext("EnvironmentVariable") == "true"
                    assert native_path(cache_macro.findtext("Value")) == cache
                    assert native_path(macros["CCACHE_BASEDIR"].findtext("Value")) == cache.parent
                else:
                    # Independent compile tasks otherwise start as many compilers as there are cores per project.
                    assert properties.get("UseMultiToolTask") == "true", properties
                    assert properties.get("MultiProcMaxCount") == "$(MSBuildNodeCount)", properties
                    assert properties.get("EnforceProcessCountAcrossBuilds") == "true", properties


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("case", choices=["environment", "parallelism"])
    parser.add_argument("--cmake")
    parser.add_argument("--override", type=Path)
    args = parser.parse_args()
    run(args.case, args.cmake or tool("cmake"), args.override)
