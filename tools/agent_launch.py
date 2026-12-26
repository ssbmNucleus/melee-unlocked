#!/usr/bin/env python3
"""Start one hidden, muted agent client with an isolated run folder."""

import argparse
import math
import os
import re
import shutil
import subprocess
import sys
import threading
import time
import uuid
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import game_lock  # noqa: E402

SOURCE_SYS = Path(__file__).resolve().parents[1] / "port/slippi_sys"
WINDOW_FLAGS = {"--fullscreen", "--settings-window"}
FIXED_FLAGS = {"--iso", "-e", "--log-file", "--volume", "--music", "--music-volume"}
HIDDEN_ARGS = ("--hidden", "--no-dialogs", "--volume", "0", "--no-music")
COVERAGE_TIMEOUT_FACTOR = int(os.environ.get("MU_COVERAGE_TIMEOUT_FACTOR", 1))


def test_backend_args(extra=()):
    backend = os.environ.get("MU_AGENT_TEST_BACKEND")
    if not backend or "--headless" in extra:
        return []
    if any(arg.lower().partition("=")[0] == "--backend" for arg in extra):
        raise ValueError("The SSH game slot manages the renderer for this launch.")
    return ["--backend", backend]


def _outside_player(path):
    local = os.environ.get("LOCALAPPDATA")
    if not local:
        return path.resolve()
    player = Path(local) / "Nucleus Client"
    resolved_player = player.parent.resolve() / player.name
    lexical = Path(os.path.abspath(path))
    if lexical.is_relative_to(player) or lexical.is_relative_to(resolved_player):
        raise ValueError(f"player data folder is forbidden: {path}")
    resolved = path.resolve()
    if resolved.is_relative_to(player) or resolved.is_relative_to(resolved_player):
        raise ValueError(f"player data folder is forbidden: {path}")
    return resolved


def run_path(run_dir, path):
    """Resolve a run-relative path and check it before reading or writing it."""
    root = _outside_player(Path(run_dir))
    candidate = root / path
    if not Path(os.path.abspath(candidate)).is_relative_to(root):
        raise ValueError(f"path must be inside the run folder {root}: {candidate}")
    resolved = _outside_player(candidate)
    if resolved == root or not resolved.is_relative_to(root):
        raise ValueError(f"path must be inside the run folder {root}: {candidate}")
    return resolved


def _launch_options(extra, paths):
    """Consume path overrides used by existing pair and quad fixtures."""
    remaining = []
    tokens = iter(extra)
    for arg in tokens:
        name, equals, _ = arg.lower().partition("=")
        if name in WINDOW_FLAGS:
            raise ValueError(f"{arg} would show a window")
        if name in FIXED_FLAGS:
            raise ValueError(f"{arg} is managed by the agent launcher")
        if name in paths:
            if paths[name] is not None:
                raise ValueError(f"{name} can be supplied only once")
            value = next(tokens, None) if not equals else None
            if not value or value.startswith("--"):
                raise ValueError(f"{name} needs a separate path argument")
            paths[name] = Path(value)
        else:
            remaining.append(arg)
    return remaining


class AgentRun:
    def __init__(self, process, log_path, run_dir, timeout, release=None, finish_file=None):
        self.process = process
        self.log_path = log_path
        self.run_dir = run_dir
        self.finish_file = finish_file
        self.timeout = timeout
        self.timed_out = False
        self._release = release
        self._timer = threading.Timer(timeout, self._expire)
        self._timer.daemon = True
        self._timer.start()

    def _expire(self):
        if self.process.poll() is None:
            self.timed_out = True
            self.process.kill()

    def _done(self):
        release, self._release = self._release, None
        if release:
            release()   # this client's hold on the machine game lock (tools/game_lock.py)
            # CTest fixtures remove their temporary directories as soon as the client exits.
            if (folder := os.environ.get("MU_WORKER_RUN")) and Path(folder) != self.run_dir:
                dest = Path(folder) / f"{self.run_dir.name}-{self.process.pid}"
                dest.mkdir(exist_ok=True)
                for path in [self.log_path, self.run_dir / "log.txt", *self.run_dir.glob("*.ppm"),
                             *self.run_dir.glob("*.png"), *self.run_dir.glob("*.mfr1")]:
                    if path.is_file():
                        shutil.copyfile(path, dest / path.name)
        if self.finish_file is not None:
            self.finish_file.unlink(missing_ok=True)

    def wait(self):
        code = self.process.wait()
        self._timer.cancel()
        self._done()
        return code

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self._timer.cancel()
        if self.process.poll() is None:
            self.process.kill()
        self.process.wait()
        self._done()


def launch_agent(exe, disc, run_dir, *, timeout, sys_dir=None, user_dir=None,
                 settings_path=None, extra=(), env=None, cwd=None,
                 log_name="port.log", use_shared_caches=True, finish_on_request=False):
    """Start a client and return its handle, game log path and run folder in an AgentRun.

    User and settings overrides are relative to the run folder. Sys is relative to the
    caller, and defaults to Sys beside the executable or the checkout's Slippi Sys.
    Use the result as a context manager to stop the client early on errors or interrupts.
    """
    timeout *= COVERAGE_TIMEOUT_FACTOR
    if not math.isfinite(timeout) or timeout <= 0:
        raise ValueError("the launch timeout must be a positive finite number of seconds")
    paths = {"--sys-dir": sys_dir, "--user-dir": user_dir, "--settings-path": settings_path}
    extra = _launch_options(extra, paths)
    exe = _outside_player(Path(exe))
    disc = _outside_player(Path(disc))
    if not exe.is_file():
        raise ValueError(f"missing client executable: {exe}")
    if not disc.is_file():
        raise ValueError(f"missing disc: {disc}")
    sys_dir = paths["--sys-dir"]
    if sys_dir is None:
        installed_sys = exe.parent / "Sys"
        sys_dir = installed_sys if installed_sys.is_dir() else SOURCE_SYS
    sys_dir = _outside_player(Path(sys_dir))
    if not sys_dir.is_dir():
        raise ValueError(f"missing Sys folder: {sys_dir}")

    root = _outside_player(Path(run_dir))
    work_dir = root if cwd is None else _outside_player(Path(cwd))
    user = run_path(root, paths["--user-dir"] or "user")
    settings = run_path(root, paths["--settings-path"] or "settings.ini")
    log = run_path(root, log_name)
    console = run_path(root, "log.txt")
    try:
        with settings.open(encoding="utf-8-sig", errors="replace") as file:
            for line in file:
                if re.fullmatch(r"\s*(?:fullscreen|exclusivefullscreen)\s+1\s*", line, re.IGNORECASE):
                    raise ValueError(f"fullscreen 1 is forbidden in agent settings: {settings}")
    except FileNotFoundError:
        pass

    child_env = {key: value for key, value in (os.environ if env is None else env).items()
                 if key.upper() != "MELEE_AGENT_COPY"}
    child_env["MELEE_AGENT_COPY"] = "1"
    finish_file = None
    if finish_on_request:
        finish_file = run_path(root, f".finish-{uuid.uuid4().hex}")
        child_env["MELEE_TEST_FINISH_FILE"] = str(finish_file)
    cache_opts = []
    if use_shared_caches:
        flags = {arg.lower().partition("=")[0] for arg in extra}
        for var, option in (("MELEE_TEST_SYSGEN_CACHE", "--sysgen-data-dir"),
                            ("MELEE_TEST_SHADER_CACHE", "--shader-cache")):
            configured = os.environ.get(var)
            if not configured or option in flags or (option == "--shader-cache" and "--headless" in flags):
                continue
            cache = _outside_player(Path(configured))
            cache.mkdir(parents=True, exist_ok=True)
            cache_opts += [option, str(cache)]
    command = [str(exe), "--iso", str(disc), "--sys-dir", str(sys_dir), "--user-dir", str(user),
               "--settings-path", str(settings), "--log-file", str(log),
               *HIDDEN_ARGS, *test_backend_args(extra), *cache_opts, *extra]
    user.mkdir(parents=True, exist_ok=True)
    settings.parent.mkdir(parents=True, exist_ok=True)
    flags = subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS if os.name == "nt" else 0
    # Another worktree's clients run first, or after: never at the same time (tools/game_lock.py).
    # A caller that already holds the lock (a game-tier test, tools/p2p_pair.py) nests into it.
    game_lock.acquire(f"agent client {exe.name} in {root}")
    try:
        with console.open("wb") as output:
            process = subprocess.Popen(command, cwd=work_dir, env=child_env, stdin=subprocess.DEVNULL,
                                       stdout=output, stderr=subprocess.STDOUT, creationflags=flags)
    except BaseException:
        game_lock.release()
        raise
    return AgentRun(process, log, root, timeout, release=game_lock.release, finish_file=finish_file)


def finish_when(runs, ready):
    """Keep the peers running until READY sees the required evidence in their logs.

    Each launch still has its frame limit and wall-clock watchdog. The caller reaps the
    peers and checks their final logs and artifacts after the normal game shutdown.
    """
    while True:
        live = [run for run in runs if run.process.poll() is None]
        logs = []
        for run in runs:
            try:
                logs.append(run.log_path.read_text(encoding="utf-8", errors="replace"))
            except FileNotFoundError:
                logs.append("")
        if ready(logs):
            for run in live:
                run.finish_file.touch()
            return True
        if not live:
            return False
        time.sleep(0.1)


def wait_for_log_line(path, line, timeout, *, process=None):
    """Return whether the log contains a line with this text before the deadline."""
    deadline = time.monotonic() + timeout * COVERAGE_TIMEOUT_FACTOR
    path = Path(path)
    while True:
        try:
            with path.open(encoding="utf-8", errors="replace") as log:
                if any(line in entry for entry in log):
                    return True
        except FileNotFoundError:
            pass
        remaining = deadline - time.monotonic()
        if remaining <= 0 or (process is not None and process.poll() is not None):
            return False
        time.sleep(min(0.05, remaining))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--exe", required=True)
    parser.add_argument("--iso", required=True)
    parser.add_argument("--run-dir", required=True)
    parser.add_argument("--sys-dir")
    parser.add_argument("--user-dir")
    parser.add_argument("--settings-path")
    parser.add_argument("--timeout", type=float, required=True, help="seconds until the client is stopped")
    parser.add_argument("extra", nargs=argparse.REMAINDER, help="client options after --")
    args = parser.parse_args(argv)
    try:
        extra = args.extra[1:] if args.extra[:1] == ["--"] else args.extra
        with launch_agent(args.exe, args.iso, args.run_dir, timeout=args.timeout, sys_dir=args.sys_dir,
                          user_dir=args.user_dir, settings_path=args.settings_path, extra=extra) as run:
            print(f"PID {run.process.pid}\nLog {run.log_path}\nRun folder {run.run_dir}", flush=True)
            status = run.wait()
            if run.timed_out:
                print(f"agent launch timed out after {run.timeout:g}s (PID {run.process.pid})", file=sys.stderr)
                return 124
            return status
    except (OSError, ValueError) as error:
        parser.exit(2, f"agent launch: {error}\n")


if __name__ == "__main__":
    sys.exit(main())
