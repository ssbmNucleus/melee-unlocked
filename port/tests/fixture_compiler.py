"""The C and C++ compilers the source-fixture tests build with, or a CTest skip when there is none.

CTest runs these tests with CXX and CC naming the compilers CMake found for them (MU_FIXTURE_CXX and
MU_FIXTURE_CC in port/tests/test_labels.cmake: MinGW's g++/gcc on Windows, linking statically so the fixtures run
without MinGW on PATH). Run by hand, a test uses CXX/CC if set, else the first compiler on PATH.
A test that needs a compiler and finds none exits 77, which CTest reports as skipped
(SKIP_RETURN_CODE 77), with the reason on its output."""
from contextlib import contextmanager
import os
import shlex
import shutil
import sys
import subprocess
import tempfile
from zipfile import ZipFile
from pathlib import Path

_build = None
SKIP = 77
HERE = Path(__file__).resolve().parent


def _split(value):
    # CMake hands over forward-slash paths; a backslash path from a user's shell is kept whole.
    return shlex.split(value) if '\\' not in value else value.split()


def _find(variable, names):
    if os.environ.get(variable):
        return _split(os.environ[variable])
    for name in names:
        if path := shutil.which(name):
            return [path]
    return None


def cxx():
    """The C++ compiler command as a list (with the Windows setenv/unsetenv shim), or None."""
    command = _find('CXX', ('c++', 'g++', 'clang++'))
    if command and os.name == 'nt':
        command += ['-include', str(HERE / 'posix_fixture_compat.h')]
    return command


def cc():
    """The C compiler command as a list, or None."""
    return _find('CC', ('cc', 'gcc', 'clang'))


def skip(reason):
    print('SKIP: ' + reason, flush=True)
    sys.exit(SKIP)


def require_cxx():
    command = cxx()
    if command is None:
        skip('this test compiles a fixture and no C++ compiler was found (set CXX, or put g++/clang++ on PATH)')
    return command


def require_cc():
    command = cc()
    if command is None:
        skip('this test compiles a fixture and no C compiler was found (set CC, or put gcc/clang on PATH)')
    return command

@contextmanager
def executable(name, body, compiler, arguments, suffix=".cpp"):
    """Build during CMake's fixture step, or materialize a built fixture for a test."""
    configured = os.environ.get("MU_QUICK_FIXTURE_ARCHIVE")
    filename = name + (".exe" if os.name == "nt" else "")
    if _build is not None:
        folder, target, archive, dependencies = _build
        source, program = folder / (name + suffix), folder / filename
        source.write_text(body, encoding="utf-8")
        depfile = folder / (name + ".d")
        subprocess.run([*compiler, *arguments, "-MD", "-MF", str(depfile), "-MQ", target,
                        str(source), "-o", str(program)], check=True)
        archive.write(program, filename)
        # Use the compiler's make escaping, but omit the freshly generated
        # input. Its generator and every file it read already form the depfile.
        _, _, deps = depfile.read_text(encoding="utf-8").partition(": ")
        generated = source.as_posix().replace(" ", "\\ ")
        deps = deps.replace(generated, "").replace(str(source).replace(" ", "\\ "), "")
        dependencies.append(deps.rstrip().removesuffix("\\").rstrip())
        yield None
        return
    with tempfile.TemporaryDirectory(prefix=name + "-") as directory:
        program = Path(directory) / filename
        if configured:
            try:
                with ZipFile(configured) as archive:
                    program.write_bytes(archive.read(filename))
            except (FileNotFoundError, KeyError) as error:
                raise RuntimeError("fixture build is missing; run tools/run_tests.py quick --build") from error
            program.chmod(0o700)
        else:
            source = Path(directory) / (name + suffix)
            source.write_text(body, encoding="utf-8")
            subprocess.run([*compiler, *arguments, str(source), "-o", str(program)], check=True)
        yield program
