"""Share a per-machine compiler budget between the developer entry points."""

from contextlib import contextmanager
import errno
import os
from pathlib import Path
import re
import subprocess
import time

# A build of at most this many compiles and steps in all (an edit: a source file in the runtime
# library is two compiles, the library and about 20 relinks) may use the one small-build lane
# instead of queueing behind another worktree's long build.
SMALL_BUILD_COMPILES = 8
SMALL_BUILD_STEPS = 64
_STEP = re.compile(r"^\[\d+/\d+\] (.*)$")
# CMake's regeneration steps. A dry run cannot evaluate the glob check, so it always lists both.
_REGENERATION = {"Re-checking globbed directories...", "Re-running CMake..."}


def machine_cache():
    configured = os.environ.get("MELEE_MACHINE_CACHE_DIR")
    if configured:
        return Path(configured)
    if os.name == "nt":
        large_data = Path("D:/")
        if large_data.is_dir():
            return large_data / "melee-unlocked-cache"
        return Path(os.environ.get("LOCALAPPDATA", Path.home() / "AppData/Local")) / "MeleeUnlocked/cache"
    return Path(os.environ.get("XDG_CACHE_HOME", Path.home() / ".cache")) / "melee-unlocked"


def configured_jobs(msbuild=False):
    value = os.environ.get("MELEE_BUILD_JOBS")
    jobs = int(value) if value else (2 if msbuild else 3)
    if jobs < 1:
        raise ValueError("MELEE_BUILD_JOBS must be a positive integer")
    return jobs


def try_lock(stream):
    """Take an exclusive lock on the first byte of STREAM without waiting; True when taken."""
    stream.seek(0)
    if os.name == "nt":
        import msvcrt

        try:
            msvcrt.locking(stream.fileno(), msvcrt.LK_NBLCK, 1)
            return True
        except OSError as error:
            if error.errno not in (errno.EACCES, errno.EAGAIN, errno.EDEADLK):
                raise
            return False
    import fcntl

    try:
        fcntl.flock(stream, fcntl.LOCK_EX | fcntl.LOCK_NB)
        return True
    except BlockingIOError:
        return False


def machine_lock_path():
    lock = os.environ.get("MELEE_BUILD_LOCK")
    if lock:
        return Path(lock)
    directory = machine_cache()
    directory.mkdir(parents=True, exist_ok=True)
    return directory / "build.lock"


def small_build(steps):
    """Whether STEPS (step descriptions from ninja_pending) are an edit-sized build."""
    if steps is None:
        return False
    compiles = sum(1 for step in steps if step.startswith(("Building ", "Generating ")))
    return compiles <= SMALL_BUILD_COMPILES and len(steps) <= SMALL_BUILD_STEPS


@contextmanager
def compiler_pool(lock=None, steps=None, label=None):
    """Hold LOCK (default: the machine build lock) for the body. The OS releases it on exit even
    if a runner is interrupted.

    A build can use the entire budget; other worktrees wait for it. A caller that knows its build
    is small (STEPS, from ninja_pending: see small_build) and finds the machine lock taken uses the
    machine's one small-build lane instead, so an edit's few compiles do not wait for another
    worktree's full rebuild. At most one big and one small build then run at once."""
    machine = lock is None
    lock = Path(lock) if lock else machine_lock_path()
    small = machine and small_build(steps)
    with open(lock, "a+b") as stream, \
            (open(str(lock) + ".small", "a+b") if small else open(os.devnull, "rb")) as lane:
        waited = None
        while not try_lock(stream):
            if small and try_lock(lane):
                break
            if waited is None:
                waited = time.monotonic()
                if machine:
                    print(f"{label + ': ' if label else ''}waiting for the machine build lock "
                          "(another worktree is compiling)", flush=True)
            time.sleep(0.05)
        if waited is not None and machine:
            print(f"{label + ': ' if label else ''}build lock after {time.monotonic() - waited:.0f} s", flush=True)
        yield


def compile_options(env=None):
    options = {"env": dict(os.environ if env is None else env, MSBUILDDISABLENODEREUSE="1")}
    if os.name == "nt":
        options["creationflags"] = subprocess.CREATE_NO_WINDOW | subprocess.IDLE_PRIORITY_CLASS
    return options


def manifest_current(ninja, build, manifest, cmake, env=None):
    """Whether Ninja's manifest needs no CMake regeneration: no glob changed and no CMake input is
    newer than the manifest."""
    flags = {"creationflags": subprocess.CREATE_NO_WINDOW} if os.name == "nt" else {}
    globs = build / "CMakeFiles" / "VerifyGlobs.cmake"
    if globs.is_file():
        check = subprocess.run([cmake, "-P", str(globs)], cwd=build, capture_output=True, text=True,
                               errors="replace", env=env, **flags)
        if check.returncode or (check.stdout + check.stderr).strip():
            return False
    query_args = [ninja, "-C", str(build)]
    if manifest != "build.ninja":
        query_args += ["-f", manifest]
    query = subprocess.run([*query_args, "-t", "query", manifest], capture_output=True,
                           text=True, errors="replace", env=env, **flags)
    lines = query.stdout.splitlines()
    if query.returncode or lines[1:2] != ["  input: RERUN_CMAKE"]:
        return False
    generated = (build / manifest).stat().st_mtime_ns
    for line in lines[2:]:
        if not line.startswith("    "):
            break
        path = build / line.strip().removeprefix("|| ").removeprefix("| ")
        try:
            if path.stat().st_mtime_ns > generated:
                return False
        except FileNotFoundError:
            return False
    return True


_REGEN_EDGE = re.compile(r"^build\s+[^:]*:\s*(?:RERUN_CMAKE|VERIFY_GLOBS)\b")


def _dry_run_without_regen(ninja, build, targets, manifest, env, flags):
    """Dry-run TARGETS after manifest_current() has proved MANIFEST needs no CMake regeneration.

    When a CMake Ninja manifest uses CONFIGURE_DEPENDS globs, `ninja -n` stops after planning
    VERIFY_GLOBS/RERUN_CMAKE and never inspects TARGETS. Stripping those two generator edges from
    a temporary copy of MANIFEST lets Ninja plan the real target steps in ~0.2 s."""
    text = (build / manifest).read_text(encoding="utf-8", errors="replace")
    kept = []
    skip = False
    continued = False
    for line in text.splitlines(True):
        if continued:
            continued = line.rstrip("\r\n").endswith("$")
            continue
        if skip:
            if line.startswith((" ", "\t")):
                continued = line.rstrip("\r\n").endswith("$")
                continue
            skip = False
        if _REGEN_EDGE.match(line):
            skip = True
            continued = line.rstrip("\r\n").endswith("$")
            continue
        kept.append(line)
    temp = build / f".mu-dryrun-{os.getpid()}.ninja"
    temp.write_text("".join(kept), encoding="utf-8")
    try:
        result = subprocess.run([ninja, "-C", str(build), "-f", temp.name, "-n", *targets],
                                capture_output=True, text=True, errors="replace", env=env, **flags)
    finally:
        temp.unlink(missing_ok=True)
    output = getattr(result, "stdout", None)
    if result.returncode or not isinstance(output, str):
        return None
    return [m[1] for line in output.splitlines() if (m := _STEP.match(line))]


def ninja_pending(ninja, build, targets, manifest="build.ninja", cmake="cmake", env=None):
    """The descriptions of the steps building TARGETS in the Ninja folder BUILD would run, from a
    dry run (about 0.2 s, no lock); None when that cannot be told. An empty list: nothing to build."""
    build = Path(build)
    args = [ninja, "-C", str(build)]
    if manifest != "build.ninja":
        args += ["-f", manifest]
    flags = {"creationflags": subprocess.CREATE_NO_WINDOW} if os.name == "nt" else {}
    try:
        result = subprocess.run([*args, "-n", *targets], capture_output=True, text=True, errors="replace",
                                env=env, **flags)
    except OSError:
        return None
    output = getattr(result, "stdout", None)
    if result.returncode or not isinstance(output, str):
        return None
    steps = [m[1] for line in output.splitlines() if (m := _STEP.match(line))]
    if any(step in _REGENERATION for step in steps):
        try:
            if not manifest_current(ninja, build, manifest, cmake, env):
                return None
            if list(targets) == [manifest]:
                return []
            return _dry_run_without_regen(ninja, build, targets, manifest, env, flags)
        except OSError:
            return None
    return steps
