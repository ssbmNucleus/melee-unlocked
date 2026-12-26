#!/usr/bin/env python3
"""Run one label of the tests in a worktree's host and game build folders, with one summary.

    python tools/run_tests.py quick     # no game run, no disc: the host's and the game's quick tests (< 1 min)
    python tools/run_tests.py game      # start melee_source.exe or read the disc: a match digest twice,
                                        # a p2p pair with 0 mismatched, replay refusal, print-info ...
    python tools/run_tests.py game --build  # build the client and stage the DLL and sidecars on Windows
    python tools/run_tests.py game --slow   # run the scaled Gallery registrations at 60 Hz
    python tools/run_tests.py slow      # long programs, and the port_slippi_* programs built only on request
    python tools/run_tests.py formal    # the deep rollback model searches (docs/formal-rollback.md): minutes, on demand
    python tools/run_tests.py all       # quick, game and slow
    python tools/run_tests.py quick --build   # first build every program the label's tests run
    python tools/run_tests.py quick --changed  # rebuild and recheck changed inputs
    python tools/run_tests.py quick --build --no-cache  # full uncached merge gate
    python tools/run_tests.py quick --audit-inputs  # compare Python reads with recorded inputs

Set MELEE_BUILD_JOBS for the machine's compiler budget and MELEE_BUILD_LOCK to
share a build lock from a particular local path. Defaults are 3 Ninja jobs and
2 MSBuild jobs.

The labels are set in port/tests/test_labels.cmake (host) and sourceport/game/CMakeLists.txt (game:
all quick). Build folders default to build-host and build-gcc (tools/new_worktree.py makes those);
--host and --game name others. The game tests need the disc: MELEE_TEST_ISO, else the one
tools/melee_iso.py finds on this machine. Their UDP ports (MU_TEST_BASE_PORT) are this worktree's own
range from tools/new_worktree.py. A test that cannot run here (no compiler for a fixture, a program
built only on request, no disc) reports itself skipped with the reason, not failed. A fixture
variable that is set but names the wrong path fails the run.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import hashlib
import json
import os
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from build_jobs import compile_options, compiler_pool, configured_jobs, machine_cache, ninja_pending
from game_lock import HOLDER as GAME_LOCK_HOLDER, WorkerBusy, game_lock
from game_opt_in import require_game_batch
from quick_test_results import Results
from windows_build_env import ninja_msvc_env

ROOT = Path(__file__).resolve().parents[1]
VS_CMAKE_BIN = Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions"
                    r"\Microsoft\CMake\CMake\bin")
# The Visual Studio ccache wrapper disables MSBuild's incremental dependency tracking.
MSBUILD_ARGS = ["/nologo", "/v:m", "/p:MeleeUseCompilerCache=false"]


def tool(name):
    exe = VS_CMAKE_BIN / f"{name}.exe"
    if exe.is_file():
        return str(exe)
    found = shutil.which(name)
    if not found:
        sys.exit(f"{name} not found")
    return found


def label_args(label):
    # "all" leaves out the on-demand model searches (sourceport/game/CMakeLists.txt).
    args = ["-LE", "^(formal|batch_guard)$"] if label == "all" else ["-L", f"^{label}$"]
    if label in ("game", "all"):
        # The runner checks the guard itself. Keep the fixture out of counts and selection.
        args += ["-FA", "^mu_game_batch$"]
    return args


def registered_commands(build):
    """{test: quoted command arguments} from the build folder's CTestTestfile.cmake files. ctest's
    own listing leaves the command out when the program does not exist yet, as in a fresh folder."""
    found = {}
    for testfile in build.rglob("CTestTestfile.cmake"):
        for line in testfile.read_text(encoding="utf-8", errors="replace").splitlines():
            m = re.match(r'\s*add_test\((?:\[=\[(.+?)\]=\]|"([^"]+)"|([^\s"\[]+))\s+(.*)$', line)
            if m:
                name = m.group(1) or m.group(2) or m.group(3)
                found.setdefault(name, []).extend(re.findall(r'"([^"]+)"', m.group(4)))
    return found


def ninja_executables(build, config):
    """{absolute path: Ninja output} for executable link rules, including unbuilt programs."""
    manifest = f"build-{config}.ninja"
    config_args = ["-f", manifest] if (build / manifest).is_file() else []
    ninja = cache_value(build, "CMAKE_MAKE_PROGRAM") or tool("ninja")
    listing = subprocess.check_output([ninja, "-C", str(build), *config_args, "-t", "targets", "all"],
                                      text=True, errors="replace")
    executables = {}
    for line in listing.splitlines():
        output, _, rule = line.rpartition(": ")
        if rule.startswith(("C_EXECUTABLE_LINKER__", "CXX_EXECUTABLE_LINKER__")):
            executables[build / output] = output
    return executables


def cache_value(build, key):
    """The generated CMake cache supplies the tool and platform selected at configure time."""
    try:
        cache = (build / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace")
    except OSError:
        return ""
    for line in cache.splitlines():
        name, _, value = line.partition("=")
        if name.partition(":")[0] == key:
            return value
    return ""


def msbuild_solution(build, config, targets, jobs):
    """Let MSBuild schedule the requested projects as one graph instead of starting it per target."""
    if os.name != "nt" or not cache_value(build, "CMAKE_GENERATOR").startswith("Visual Studio"):
        return None
    instance = cache_value(build, "CMAKE_GENERATOR_INSTANCE")
    project = cache_value(build, "CMAKE_PROJECT_NAME")
    platform = cache_value(build, "CMAKE_GENERATOR_PLATFORM").split(",", 1)[0] or "x64"
    if not instance or not project:
        return None
    msbuild = Path(instance) / "MSBuild/Current/Bin/amd64/MSBuild.exe"
    solution = build / f"{project}.sln"
    if not msbuild.is_file() or not solution.is_file():
        return None
    return [str(msbuild), str(solution), "/t:" + ";".join(sorted(targets)), "/p:Configuration=" + config,
            "/p:Platform=" + platform, f"/m:{jobs}", *MSBUILD_ARGS]


def fixture_failure_logs(build, since):
    """The logs tools/build_quick_fixture.py leaves for fixtures that failed to build since SINCE.
    MSBuild keeps only "MSB8066 ... exited with code 1" of a failed custom build step."""
    found = []
    for log in sorted([*build.glob("quick-fixtures/*.log"), *build.glob("*/quick-fixtures/*.log")]):
        try:
            if log.stat().st_mtime >= since - 1.0:
                found.append(log)
        except OSError:
            pass
    return found


ERROR_LINE = re.compile(r"(?:\berror\b|^FAILED: |\bfatal\b)", re.IGNORECASE)


def report_build_failure(name, build, output, wall_started, started):
    # A 122-project MSBuild batch keeps building other projects after a failure, so the tail
    # alone often holds only MSB8066 "exited with code 1": print the error lines it would cut.
    tail = output[-4000:]
    earlier = [line for line in output[:-4000].splitlines() if ERROR_LINE.search(line)]
    if earlier:
        print(f"{name}: error lines from earlier in the build output ({len(earlier)}):")
        print("\n".join(earlier[-80:]))
        print(f"{name}: the end of the build output:")
    print(tail)
    # tools/build_quick_fixture.py repeats a failure as MUFIXTURE error lines; an older driver
    # (or output cut above) leaves only its log.
    for log in fixture_failure_logs(build, wall_started) if "MUFIXTURE" not in output[-4000:] else ():
        lines = log.read_text(encoding="utf-8", errors="replace").splitlines()
        print(f"--- {log} (last {min(len(lines), 60)} lines)")
        print("\n".join(lines[-60:]))
    print(f"{name}: build failed ({time.monotonic() - started:.0f} s)")


def ninja_steps(build, ninja_program, targets, manifest, env=None):
    """The steps a Ninja build of TARGETS would run ([]: up to date), or None when a dry run cannot tell."""
    return ninja_pending(ninja_program, build, sorted(targets), manifest, tool("cmake"), env=env)


def build_programs(name, build, label, config, selected=None):
    """Build the host test programs, game test programs, or the game-tier library.

    In a Ninja folder a dry run first tells whether anything is out of date: an up-to-date folder
    builds nothing and so never waits for the machine build lock, and a build of a few steps (an
    edit) uses the small-build lane when another worktree holds that lock (tools/build_jobs.py)."""
    started = time.monotonic()
    wall_started = time.time()
    ninja = (build / "build.ninja").is_file()
    jobs = configured_jobs(msbuild=os.name == "nt" and not ninja)
    build_args = ([f"-j{jobs}"] if ninja or os.name != "nt"
                  else [f"/m:{jobs}", *MSBUILD_ARGS])
    build_env = ninja_msvc_env(build) if name == "host" else None
    manifest = f"build-{config}.ninja" if (build / f"build-{config}.ninja").is_file() else "build.ninja"
    ninja_program = (cache_value(build, "CMAKE_MAKE_PROGRAM") or tool("ninja")) if ninja else None
    if name == "game":
        targets = {"melee_game"} if label == "game" else {"mu_game_tests"}
    elif label == "agent":
        targets = {"melee_source"}
    else:
        refresh = None
        steps = None
        if (ninja and cache_value(build, "CMAKE_GENERATOR").startswith("Ninja")
                and cache_value(build, "CMAKE_SUPPRESS_REGENERATION").upper() not in {"1", "ON", "YES", "TRUE"}):
            # Ninja's target-listing tools do not run CMake regeneration.
            steps = ninja_steps(build, ninja_program, [manifest], manifest, build_env)
            if steps != []:
                refresh = [ninja_program, "-C", str(build), "-f", manifest, *build_args, manifest]
        elif not ninja and (build / "ZERO_CHECK.vcxproj").is_file():
            # MSBuild reads the solution before ZERO_CHECK can regenerate it. Refresh first so
            # CTest sees current registrations and the batch knows new projects' configurations.
            refresh = msbuild_solution(build, config, {"ZERO_CHECK"}, jobs)
            if refresh is None:
                refresh = [tool("cmake"), "--build", str(build), "--config", config,
                           "--target", "ZERO_CHECK", "--", *build_args]
        if refresh:
            with compiler_pool(steps=steps, label=name):
                proc = subprocess.run(refresh, capture_output=True, text=True, errors="replace",
                                      **compile_options(build_env))
            if proc.returncode:
                print((proc.stdout + proc.stderr)[-4000:])
                print(f"{name}: build-file check failed ({time.monotonic() - started:.0f} s)")
                return proc.returncode
        list_command = [tool("ctest"), "--test-dir", str(build), "-C", config, "--show-only=json-v1", *label_args(label)]
        for attempt in range(2):
            listing = subprocess.run(list_command, check=True, capture_output=True, text=True, errors="replace")
            try:
                tests = json.loads(listing.stdout)["tests"]
            except (ValueError, KeyError, TypeError):
                if attempt == 0:
                    print(f"{name}: retrying an incomplete CTest listing", flush=True)
                    continue
                print(f"{name}: cannot read the CTest registration list ({build})\n"
                      + (listing.stdout + listing.stderr)[-2000:])
                return 1
            break
        if selected is not None:
            unknown = sorted(set(selected) - {test["name"] for test in tests})
            if unknown:
                print(f"{name}: unknown {label} tests: {', '.join(unknown)}")
                return 1
            tests = [test for test in tests if test["name"] in selected]
        executables = ninja_executables(build, config) if ninja else {}
        marker = f"/{config}/".lower()
        targets = set()
        commands = registered_commands(build) if any(not test.get("command") for test in tests) else {}
        if label in {"quick", "all"} and cache_value(build, "CMAKE_HOME_DIRECTORY") and (
                Path(cache_value(build, "CMAKE_HOME_DIRECTORY")).resolve() == ROOT):
            targets.add("mu_quick_compiler_fixtures")
        for test in tests:
            if any(p["name"] == "ENVIRONMENT" and
                   any(value.startswith("MU_QUICK_FIXTURE_ARCHIVE=") for value in p["value"])
                   for p in test.get("properties", ())):
                targets.add("mu_quick_compiler_fixtures")
            command = test.get("command") or commands.get(test["name"], [])
            for part in command:
                path = Path(part)
                # The test's program, or the program run_if_built.py / a Python test is handed.
                # Programs explicitly built on request retain their existing skip behavior.
                if path.stem.startswith("port_slippi_"):
                    continue
                if ninja and path in executables:
                    targets.add(executables[path])
                elif (not ninja and path.suffix.lower() == ".exe" and build in path.parents
                      and marker in path.as_posix().lower()):
                    targets.add(path.stem)
    if not targets:
        return 0
    cmd = msbuild_solution(build, config, targets, jobs) if name == "host" and not ninja else None
    if cmd is None:
        cmd = [tool("cmake"), "--build", str(build), "--config", config, "--target", *sorted(targets),
               "--", *build_args]
    description = 'mu_game_tests' if targets == {'mu_game_tests'} else f'{len(targets)} test targets'
    cmake_ninja = ninja and cache_value(build, "CMAKE_GENERATOR").startswith("Ninja")
    steps = ninja_steps(build, ninja_program, targets, manifest, build_env) if cmake_ninja else None
    if steps == []:
        print(f"{name}: {description} up to date ({time.monotonic() - started:.1f} s)", flush=True)
        return 0
    print(f"{name}: building {description}" + (f" ({len(steps)} steps)" if steps else ""), flush=True)
    with compiler_pool(steps=steps, label=name):
        proc = subprocess.run(cmd, capture_output=True, text=True, errors="replace", **compile_options(build_env))
    if proc.returncode:
        report_build_failure(name, build, proc.stdout + proc.stderr, wall_started, started)
    else:
        print(f"{name}: built in {time.monotonic() - started:.0f} s")
    return proc.returncode


def wrong_fixture_skip(reason, env):
    """A skip caused by a fixture variable that is set but does not name the fixture.

    An unset variable is an optional absence. A set variable is a request to run the test, so a
    missing disc, library, fighter folder or effect folder is a failure. Returns the message that
    names the fix, or None."""
    if not reason:
        return None
    low = reason.lower()
    # (variable, words that mean the skip is about it, how to know the path is the real fixture)
    checks = (
        ("MU_TEST_FIGHTERS_DIR", ("wolf", "shulk", "mufighter"), "fighters"),
        ("MELEE_TEST_ISO", ("disc", "iso"), "file"),
        ("MELEE_GAME_DLL", ("game library", "melee_game"), "file"),
        ("MU_FX_SLOTS_DIR", ("mu_fx_slots",), "directory"),
    )
    nouns = {
        "MU_TEST_FIGHTERS_DIR": "Wolf and Shulk fixture folder",
        "MELEE_TEST_ISO": "NTSC 1.02 disc",
        "MELEE_GAME_DLL": "game library",
        "MU_FX_SLOTS_DIR": "effect-slot fixture folder",
    }
    for var, words, kind in checks:
        value = env.get(var, "")
        if not value or not any(word in low for word in words):
            continue
        path = Path(value)
        if kind == "fighters":
            present = all((path / f"{name}.mufighter").is_file() for name in ("wolf", "shulk"))
        elif kind == "directory":
            present = path.is_dir()
        else:
            present = path.is_file()
        if present:
            continue
        noun = nouns[var]
        return (f"{var} is set to {value}, which is not the {noun}, but a test skipped: {reason}. "
                f"Point {var} at the {noun}, or unset it to skip. A wrong path is not a skip.")
    return None


def skip_reasons(build):
    """{test: its first line that says why it skipped}, from ctest's log of the last run."""
    log = build / "Testing" / "Temporary" / "LastTest.log"
    try:
        text = log.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return {}
    reasons = {}
    for match in re.finditer(r'^\d+/\d+ Test: (\S+)\n(.*?)<end of output>', text, re.M | re.S):
        line = next((l.strip() for l in match.group(2).splitlines() if re.search(r"skip", l, re.I)), "")
        reasons[match.group(1)] = line
    return reasons


def run(build, label, jobs, config, env, tests=None):
    if label in ("game", "all"):
        require_game_batch(tests)
    cmd = [tool("ctest"), "--test-dir", str(build), "-j", str(jobs), "--output-on-failure"]
    if config:
        cmd += ["-C", config]
    cmd += label_args(label)
    if tests is not None and not tests:
        return {"count": 0, "failed": 0, "skipped": 0, "passed": 0, "seconds": 0,
                "failed_names": [], "skipped_names": [], "output": ""}
    if tests is not None:
        cmd += ["-R", "^(" + "|".join(re.escape(test) for test in sorted(tests)) + ")$"]
        if label == "game":
            cmd.append("--verbose")
    start = time.monotonic()
    options = {"creationflags": subprocess.BELOW_NORMAL_PRIORITY_CLASS | subprocess.CREATE_NO_WINDOW} if os.name == "nt" else {}
    proc = subprocess.run(cmd, cwd=build, capture_output=True, text=True, errors="replace", env=env, **options)
    seconds = time.monotonic() - start
    out = proc.stdout + proc.stderr
    total = re.search(r"tests passed(?:, (\d+) tests failed)? out of (\d+)", out)
    if total is None:
        if "No tests were found" in out:
            return {"count": 0, "failed": 0, "skipped": 0, "passed": 0, "seconds": seconds,
                    "failed_names": [], "skipped_names": [], "output": out}
        print(out)
        return None
    skipped_names = re.findall(r"^\s*\d+ - (\S+) \((?:Skipped|Disabled)\)", out, re.M)
    failed_names = re.findall(r"^\s*\d+ - (\S+) \(((?!Skipped|Disabled)[^)]*)\)", out, re.M)
    failed, count = int(total.group(1) or 0), int(total.group(2))
    if proc.returncode and not failed:
        print(out)
        return None
    skipped = len(skipped_names)
    return {"count": count, "failed": failed, "skipped": skipped, "passed": count - failed - skipped,
            "seconds": seconds, "failed_names": failed_names, "skipped_names": skipped_names, "output": out}


def registered_tests(build, label, config):
    output = subprocess.check_output([tool("ctest"), "--test-dir", str(build), "-C", config,
                                      *label_args(label), "--show-only=json-v1"], encoding="utf-8")
    return {row["name"]: row for row in json.loads(output)["tests"]}


def worktree_ports():
    """The first port of this worktree's range in tools/new_worktree.py's registry, or None."""
    common = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "--git-common-dir"], capture_output=True, text=True)
    if common.returncode:
        return None
    path = Path(common.stdout.strip())
    path = path if path.is_absolute() else (ROOT / path).resolve()
    try:
        registry = json.loads((path / "netlee-worktrees.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    for folder, entry in registry.items():
        if os.path.normcase(os.path.abspath(folder)) == os.path.normcase(str(ROOT)):
            return entry["ports"][0]
    return None


def shared_cache_dir(env_name, folder, fallback=None):
    """MELEE_TEST_* when set (mkdir failures propagate), else the machine cache, else FALLBACK."""
    configured = os.environ.get(env_name)
    if configured:
        path = Path(configured)
        path.mkdir(parents=True, exist_ok=True)
        return path
    try:
        path = machine_cache() / folder
        path.mkdir(parents=True, exist_ok=True)
        return path
    except OSError:
        return Path(fallback) if fallback is not None else None


def shared_sysgen_dir(fallback=None):
    """Shared SysGenerated cache. sysgen.cpp checks SHA-1 and writes atomically, so game tests
    do not re-extract the disc deltas on every launch."""
    return shared_cache_dir("MELEE_TEST_SYSGEN_CACHE", "test-sysgen", fallback)


def shared_shader_dir(fallback=None):
    """Shared shader pipeline cache for non-headless game-tier tests."""
    return shared_cache_dir("MELEE_TEST_SHADER_CACHE", "test-shaders", fallback)


def test_env(label):
    env = dict(os.environ, MELEE_AGENT_COPY="1")
    if label in ("game", "all"):
        if not env.get("MELEE_TEST_ISO"):
            sys.path.insert(0, str(ROOT / "tools"))
            from melee_iso import find_iso
            iso = find_iso()
            if iso:
                env["MELEE_TEST_ISO"] = str(iso)
                print(f"disc: {iso} (set MELEE_TEST_ISO to use another)")
            else:
                print("disc: none found (set MELEE_TEST_ISO); the tests that need it skip")
        if not env.get("MU_TEST_BASE_PORT"):
            port = worktree_ports()
            if port:
                env["MU_TEST_BASE_PORT"] = str(port)
        if not env.get("MELEE_TEST_SYSGEN_CACHE"):
            sysgen = shared_sysgen_dir()
            if sysgen is not None:
                env["MELEE_TEST_SYSGEN_CACHE"] = str(sysgen)
        if not env.get("MELEE_TEST_SHADER_CACHE"):
            shaders = shared_shader_dir()
            if shaders is not None:
                env["MELEE_TEST_SHADER_CACHE"] = str(shaders)
    return env


def same_file_contents(source, target):
    with source.open("rb") as built:
        try:
            with target.open("rb") as staged:
                return hashlib.file_digest(built, "sha256").digest() == hashlib.file_digest(staged, "sha256").digest()
        except FileNotFoundError:
            return False


def prepare_game_dll(host, game, stage):
    """Validate the Windows DLL or, after building, refresh it and its runtime sidecars."""
    host_dir = host / "port" / "Release"
    try:
        # The host turns Training Mode CE on only when TM/ is beside the library it loads.
        names = ("melee_game.dll", "melee_game.syms", "melee_game.snapexcl",
                 *sorted(f"TM/{data.name}" for data in (game / "TM").glob("*.dat")))
        changed = [name for name in names if not same_file_contents(game / name, host_dir / name)]
        if not changed:
            return True
        if stage:
            # Copy the complete bundle before replacing anything. Publish the DLL last and check
            # the sidecars on every --build so a retry can repair an interrupted stage.
            with tempfile.TemporaryDirectory(prefix=".stage-game-", dir=host_dir) as scratch:
                pending = Path(scratch)
                previous = pending / "previous"
                previous.mkdir()
                for name in changed:
                    for folder in (pending, previous, host_dir):
                        (folder / name).parent.mkdir(exist_ok=True)
                    shutil.copy2(game / name, pending / name)
                    try:
                        shutil.copy2(host_dir / name, previous / name)
                    except FileNotFoundError:
                        pass
                installed = []
                try:
                    for name in changed:
                        (pending / name).replace(host_dir / name)
                        installed.append(name)
                except OSError:
                    for name in reversed(installed):
                        backup = previous / name
                        if backup.exists():
                            backup.replace(host_dir / name)
                        else:
                            (host_dir / name).unlink()
                    raise
            print(f"game: staged {', '.join(changed)} beside the host", flush=True)
            return True
        problem = (f"{', '.join(changed)} beside the host differs from the game build "
                   "(rerun with --build to stage the library and its sidecars)")
    except OSError as error:
        problem = str(error)
    print(f"Game tests cannot run: {problem}.\n  Game build: {game}\n  Host directory: {host_dir}",
          file=sys.stderr, flush=True)
    return False


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("label", choices=("quick", "game", "slow", "formal", "all"))
    ap.add_argument("--agent", nargs=argparse.REMAINDER, help=argparse.SUPPRESS)
    ap.add_argument("--host", default=str(ROOT / "build-host"), help="host build folder (default %(default)s)")
    ap.add_argument("--game", default=str(ROOT / "build-gcc"), help="game build folder (default %(default)s)")
    ap.add_argument("--build", action="store_true", help="build the programs the label's tests run first")
    ap.add_argument("--test", action="append", metavar="NAME", help="run only this game test (repeatable)")
    ap.add_argument("-j", "--jobs", type=int, default=8,
                    help="CTest job limit, shared by the two quick test folders (default %(default)s)")
    ap.add_argument("--changed", action="store_true",
                    help="rebuild quick targets and reuse passing results whose inputs are unchanged")
    ap.add_argument("--since", metavar="REF", help="compatibility option for --changed; the cache checks current inputs")
    ap.add_argument("--slow", action="store_true",
                    help="run the scaled game tests at 60 Hz (MU_GAME_SLOW=1)")
    modes = ap.add_mutually_exclusive_group()
    modes.add_argument("--no-cache", action="store_true", help="run every registration, ignoring saved quick results")
    modes.add_argument("--audit-inputs", action="store_true",
                       help="run every quick registration and compare Python reads with saved input records")
    args = ap.parse_args()
    try:
        configured_jobs()
    except ValueError as error:
        ap.error(str(error))
    if (args.changed and args.label != "quick") or (args.since and not args.changed):
        ap.error("--changed requires quick, and --since requires --changed")
    if args.jobs < 1:
        ap.error("--jobs must be positive")
    if args.slow and args.label not in ("game", "all"):
        ap.error("--slow requires game or all")
    if args.agent is not None and (args.label != "game" or not args.build or args.test or not args.agent
                                   or not os.environ.get("MU_WORKER_RUN")):
        ap.error("--agent requires a worker game build")
    if args.test and args.label != "game":
        ap.error("--test requires game")
    if args.audit_inputs and args.label != "quick":
        ap.error("--audit-inputs requires quick")
    if args.label in ("game", "all"):
        require_game_batch(args.test or args.agent)
    # Absolute: ctest runs inside the folder, where a relative --test-dir would name another one.
    host, game = Path(args.host).resolve(), Path(args.game).resolve()
    folders = [] if args.label == "formal" else [("host", host, "Release")]
    if args.label in ("quick", "formal", "all"):   # the game folder's tests are quick or formal
        folders.append(("game", game, None))
    check_dll = os.name == "nt" and args.label in ("game", "all")
    # CTest writes logs in its build folder and can read the same programs a
    # second runner would otherwise replace between listing and execution.
    locks = machine_cache() / "test-locks"
    locks.mkdir(parents=True, exist_ok=True)
    scratch = Path(os.environ.get("MU_WORKER_RUN", machine_cache() / "tmp"))
    scratch.mkdir(parents=True, exist_ok=True)
    with ExitStack() as stack:
        build_dirs = {build for _, build, _ in folders}
        if check_dll:
            build_dirs.add(game)
        for folder in sorted({os.path.normcase(str(build)) for build in build_dirs}):
            lock = hashlib.sha256(os.fsencode(folder)).hexdigest()
            stack.enter_context(compiler_pool(locks / (lock + ".lock")))
        if check_dll:
            if args.build and build_programs("game", game, "game", "Release"):
                return 1
            if not args.build and not prepare_game_dll(host, game, stage=False):
                return 1
        if args.agent:
            import agent_launch

            if build_programs("host", host, "agent", "Release"):
                return 1
            with game_lock("worker agent launch"):
                if not prepare_game_dll(host, game, stage=True):
                    return 1
                os.environ.update(test_env("game"))
                out = os.environ["MU_WORKER_RUN"]
                return agent_launch.main(["--exe", str(host / "port/Release/melee_source.exe"),
                                          "--iso", os.environ["MELEE_TEST_ISO"], "--run-dir", out,
                                          "--timeout", args.agent[0], "--", *args.agent[1:]])
        temp = stack.enter_context(tempfile.TemporaryDirectory(prefix="q-", dir=scratch))
        return run_tier(args, folders, temp, game if check_dll and args.build else None)


def run_tier(args, folders, temp, stage_game=None):
    # The trace must see the source Python executes. A shared __pycache__ can
    # otherwise supply stale bytecode after a branch switch or a same-size edit.
    env = dict(test_env(args.label), TMP=temp, TEMP=temp, TMPDIR=temp,
               PYTHONPYCACHEPREFIX=temp, PYTHONDONTWRITEBYTECODE="1")
    # CTest sets the pace from the registration. --slow supplies the override for this invocation.
    env.pop("MU_GAME_SLOW", None)
    env.pop("MELEE_TEST_TIME_SCALE", None)
    if args.slow:
        env["MU_GAME_SLOW"] = "1"
        print("pace: scaled game tests at 60 Hz (--slow)", flush=True)
    cache = None
    if args.label == "quick" and not args.no_cache:
        try:
            cache = Results(ROOT, tool("ctest"), env, temp)
        except (OSError, subprocess.CalledProcessError, sqlite3.Error) as error:
            print(f"Quick result cache unavailable: {error}", flush=True)
            if args.audit_inputs:
                return 1
    worst = 0
    def prepared_folders():
        nonlocal worst
        for name, build, config in folders:
            if not (build / "CTestTestfile.cmake").is_file():
                print(f"{name}: {build} is not a configured build folder (--{name} names another)")
                worst = 1
                continue
            if (args.build or args.changed) and build_programs(name, build, args.label, config or "Release",
                                                               args.test):
                worst = 1
                continue
            yield name, build, config

    def run_folder(folder, jobs):
        name, build, config = folder

        def ctest(test_env, tests):
            return run(build, args.label, jobs, config, test_env, tests)

        if args.label != "quick" and name == "host":
            # These tiers start game clients: one worktree's run at a time, the next one waits
            # here instead of failing on deadlines (tools/game_lock.py). Taken after the build.
            with game_lock(f"run_tests {args.label} in {build}") as token:
                if stage_game is not None and not prepare_game_dll(build, stage_game, stage=True):
                    return None
                if os.environ.get("MU_WORKER_RUN"):
                    print(f"Worker starting {args.test} at {time.time():.3f}", flush=True)
                return ctest(dict(env, **{GAME_LOCK_HOLDER: token}), args.test)
        if cache is not None:
            try:
                return cache.run(name, build, config, ctest, audit=args.audit_inputs)
            except (OSError, ValueError, subprocess.CalledProcessError, sqlite3.Error) as error:
                print(f"{name}: quick result cache unavailable: {error}", flush=True)
                if args.audit_inputs:
                    return None
        return ctest(env, None)

    if args.label == "quick" and args.jobs > 1 and len(folders) == 2:
        # Start the host's tests once its programs are ready, while the game programs
        # build. The two suites have separate working directories and share the job limit.
        game_jobs = max(1, args.jobs // 4)
        jobs = {"host": args.jobs - game_jobs, "game": game_jobs}
        with ThreadPoolExecutor(max_workers=2) as executor:
            pending = []
            for folder in prepared_folders():
                pending.append((folder, executor.submit(run_folder, folder, jobs[folder[0]])))
            results = [(folder, future.result()) for folder, future in pending]
    else:
        results = [(folder, run_folder(folder, args.jobs)) for folder in prepared_folders()]

    for (name, build, _), r in results:
        if r is None:
            worst = 1
            continue
        reused = r.get("cached", 0)
        count = r["count"] + reused
        if args.test and count != len(set(args.test)):
            print(f"{name}: selected {count} of {len(set(args.test))} requested game tests")
            worst = 1
        if args.label == "quick" and not count:
            print(f"{name}: no quick tests were registered ({build})")
            worst = 1
            continue
        print(f"{name:5} {r['passed'] + reused:4} passed {r['skipped']:4} skipped {r['failed']:4} failed "
              f"of {count:4}  {r['seconds']:6.1f} s  ({build})")
        if "cached" in r:
            print(f"      reused {r['cached']} passing quick results")
        for test, message in r.get("audit_failures", ()):
            print(f"      audit: {test}: {message}")
            worst = 1
        reasons = skip_reasons(build) if r["skipped_names"] else {}
        for test in r["skipped_names"]:
            reason = reasons.get(test, "")
            print(f"      skipped: {test}" + (f": {reason}" if reason else ""))
            if args.label in ("game", "all"):
                failure = wrong_fixture_skip(reason, env)
                if failure:
                    print(f"      {failure}")
                    worst = 1
        for test, why in r["failed_names"]:
            hint = " (its program is not built: --build)" if why == "Not Run" else ""
            print(f"      failed: {test}{hint}")
        if args.label == "game" and args.test:
            print(r["output"], end="")
        if r["failed"] or (r["skipped"] and os.environ.get("MU_WORKER_RUN")):
            worst = 1
    return worst


if __name__ == "__main__":
    try:
        sys.exit(main())
    except WorkerBusy as error:
        print(error)
        (Path(os.environ["MU_WORKER_RUN"]).parent / "busy").touch()
        sys.exit(75)
