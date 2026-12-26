#!/usr/bin/env python3
"""Generate and compile one source-reading quick fixture registration.

Everything the step prints, the compiler's own output included, is captured. On success it is
passed through unchanged. On a failure it stays in quick-fixtures/<name>.log beside the archive and
is printed again as "error" lines: MSBuild reports a custom build step's plain output only at
normal verbosity, so under /v:m a failure would otherwise show nothing but MSB8066's exit code.
"""

import os
from pathlib import Path
import runpy
import sys
import tempfile
import traceback
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "port/tests"))
import fixture_compiler

ERROR_CODE = "MUFIXTURE"   # tools/run_tests.py looks for it before printing the log itself


def escape(path):
    return path.replace("$", "$$").replace(" ", "\\ ").replace("#", "\\#")


def build(archive, depfile, script, ignored):
    sys.argv = sys.argv[3:]
    sys.path.insert(0, str(script.parent))
    inputs, compiler_deps = {script.as_posix()}, []

    def record(event, args):
        if event != "open":
            return
        path, _mode, flags = args
        if isinstance(path, (str, bytes)) and not flags & (os.O_WRONLY | os.O_RDWR):
            path = Path(os.path.abspath(os.fsdecode(path)))
            if path.is_relative_to(ROOT) and path.is_file() and path.as_posix() not in ignored:
                if path.suffix == ".pyc":
                    if path.parent.name == "__pycache__":
                        path = path.parent.parent / (path.name.split(".")[0] + ".py")
                    else:
                        path = path.with_suffix(".py")
                inputs.add(path.as_posix())

    with tempfile.TemporaryDirectory(prefix=archive.stem + "-", dir=archive.parent) as directory:
        temporary = Path(directory)
        sys.addaudithook(record)
        try:
            with ZipFile(temporary / archive.name, "w") as out:
                fixture_compiler._build = temporary, archive.as_posix(), out, compiler_deps
                try:
                    runpy.run_path(str(script), run_name="__main__")
                except SystemExit as error:
                    if error.code:
                        raise
                finally:
                    fixture_compiler._build = None
        finally:
            inputs.difference_update(path for path in list(inputs) if Path(path).is_relative_to(temporary))
        dependencies = [*(escape(path) for path in sorted(inputs)), *compiler_deps]
        depfile.write_text(escape(archive.as_posix()) + ": " + " \\\n  ".join(dependencies) + "\n",
                           encoding="utf-8")
        (temporary / archive.name).replace(archive)


def main():
    archive, depfile, script = map(Path, sys.argv[1:4])
    archive.parent.mkdir(parents=True, exist_ok=True)
    log = archive.with_suffix(".log")
    ignored = {Path(os.path.abspath(log)).as_posix()}
    sys.stdout.flush()
    sys.stderr.flush()
    sys.stdout.reconfigure(line_buffering=True)   # the script's lines stay in order with the compiler's
    saved = os.dup(1), os.dup(2)
    failure = None
    with open(log, "wb") as capture:
        # At the descriptor level, so the compiler processes the fixture starts write here too.
        os.dup2(capture.fileno(), 1)
        os.dup2(capture.fileno(), 2)
        try:
            build(archive, depfile, script, ignored)
        except SystemExit as error:
            if error.code not in (None, 0):
                failure = error
                trace = traceback.format_exc()
        except BaseException as error:   # noqa: BLE001 - reported below with the captured output
            failure = error
            trace = traceback.format_exc()
        finally:
            sys.stdout.flush()
            sys.stderr.flush()
            os.dup2(saved[0], 1)
            os.dup2(saved[1], 2)
            for descriptor in saved:
                os.close(descriptor)
    text = log.read_text(encoding="utf-8", errors="replace")
    if failure is None:
        sys.stdout.write(text)
        log.unlink(missing_ok=True)
        return 0
    with open(log, "a", encoding="utf-8") as full:
        full.write("\n" + trace)
    lines = [line.rstrip() for line in text.splitlines() if line.strip()]
    lines += traceback.format_exception_only(failure)[-1:]
    print(f"{script.name} : error {ERROR_CODE} : building {archive.name} failed; "
          f"the whole output and the traceback are in {log}")
    for line in lines[-60:]:
        print(f"{script.name} : error {ERROR_CODE} : {line.rstrip()}")
    sys.stdout.flush()
    return 1


if __name__ == "__main__":
    sys.exit(main())
