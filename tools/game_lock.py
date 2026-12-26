#!/usr/bin/env python3
"""One machine-wide lock for automated game clients, so two workers' game runs take turns cleanly.

When two worktrees' game tiers overlap on this PC, the clients of both share six cores: tests that
assert real-time deadlines run out of time, and the two clients of a pair test start too far apart
to meet. Each of those failed and then passed when run again (findings in
docs/guide/areas/testing-and-machines.md). Holding this lock, a run's clients have the machine's
game capacity to themselves; another run waits for the lock instead of failing.

Who takes it: tools/run_tests.py for every tier but quick (around the CTest run, after its build),
tools/agent_launch.py for each client it starts, tools/p2p_pair.py for a whole pair. It is
re-entrant: a holder hands it to its child processes in MU_GAME_LOCK_HOLDER, and repeated
acquisitions in one process nest, so a game test that starts tools/p2p_pair.py does not wait for
its own tier.

    python tools/game_lock.py --status            # who holds it, and agent clients running now
    python tools/game_lock.py -- CMD ARGS...      # run a command holding it

MELEE_GAME_SLOTS (default 1) lets that many runs hold it at once on a machine with more capacity.
Right after taking the lock, a run also waits (up to MELEE_GAME_FOREIGN_WAIT seconds, default 900)
for hidden clients started by tools that predate the lock, so a run never starts on top of one.
A player's own (visible) client is never waited for.
"""
import json
import os
import shutil
import socket
import subprocess
import sys
import threading
import time
from contextlib import contextmanager
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build_jobs import machine_cache, try_lock  # noqa: E402

HOLDER = "MU_GAME_LOCK_HOLDER"
_state = {"depth": 0, "stream": None, "info": None, "token": None}
_mutex = threading.Lock()
_acquire_mutex = threading.Lock()


def lock_dir():
    configured = os.environ.get("MELEE_GAME_LOCK_DIR")   # a test's private lock
    directory = Path(configured) if configured else machine_cache() / "game-locks"
    directory.mkdir(parents=True, exist_ok=True)
    return directory


def slots():
    value = os.environ.get("MELEE_GAME_SLOTS", "1")
    count = int(value) if value.isdigit() else 1
    return max(1, count)


def holders():
    """[(slot, info dict)] for the slots whose lock is held right now."""
    found = []
    for slot in range(slots()):
        path = lock_dir() / f"slot-{slot}.lock"
        with open(path, "a+b") as stream:
            if try_lock(stream):
                continue    # free (released again when the file closes)
        try:
            info = json.loads((lock_dir() / f"slot-{slot}.json").read_text(encoding="utf-8"))
        except (OSError, ValueError):
            info = {}
        found.append((slot, info))
    return found


def describe(info):
    if not info:
        return "a run that left no description"
    since = time.time() - info.get("since", time.time())
    return f"PID {info.get('pid')} ({info.get('purpose', '?')}, in {info.get('cwd', '?')}, for {since:.0f} s)"


def agent_clients(exclude_tree_of=None):
    """[(pid, command line)] of hidden or headless melee_source.exe clients on this machine."""
    if os.name != "nt":
        return []
    shell = shutil.which("pwsh") or shutil.which("powershell")
    if not shell:
        return []
    script = ("Get-CimInstance Win32_Process -Filter \"Name='melee_source.exe'\" | ForEach-Object { "
              "\"$($_.ProcessId)`t$($_.ParentProcessId)`t$($_.CommandLine)\" }")
    try:
        out = subprocess.run([shell, "-NoProfile", "-NonInteractive", "-Command", script], capture_output=True,
                             text=True, errors="replace", timeout=30,
                             creationflags=subprocess.CREATE_NO_WINDOW).stdout
    except (OSError, subprocess.TimeoutExpired):
        return []
    clients = []
    for line in out.splitlines():
        pid, _, rest = line.partition("\t")
        parent, _, command = rest.partition("\t")
        if pid.isdigit() and ("--hidden" in command or "--headless" in command):
            clients.append((int(pid), int(parent) if parent.isdigit() else 0, command))
    return [(pid, command) for pid, parent, command in clients if parent != exclude_tree_of]


def _wait_for_foreign_clients(say):
    """Clients running while this process holds the lock (and has started none) belong to a run
    whose tools do not take the lock. Wait for them to end, bounded."""
    limit = float(os.environ.get("MELEE_GAME_FOREIGN_WAIT", "900"))
    if limit <= 0:
        return
    deadline = time.monotonic() + limit
    reported = set()
    while True:
        clients = agent_clients(exclude_tree_of=os.getpid())
        if not clients:
            return
        if os.environ.get("MU_LANDING_LOCK"):
            raise WorkerBusy("Another hidden client is running. Retry locally.")
        if time.monotonic() >= deadline:
            say(f"game lock: still {len(clients)} foreign client(s) after {limit:.0f} s; going on")
            return
        fresh = [pid for pid, _ in clients if pid not in reported]
        if fresh:
            say("game lock: waiting for %d hidden client(s) from a run without the lock: PID %s"
                % (len(clients), ", ".join(str(pid) for pid, _ in clients)))
            reported.update(fresh)
        time.sleep(2)


class WorkerBusy(Exception):
    """No game started. The submitting PC may take over."""


def acquire(purpose, say=None):
    """Take (or nest into) the lock; returns the holder token for child environments."""
    say = say or (lambda text: print(text, flush=True))
    with _mutex:
        if _state["depth"]:
            _state["depth"] += 1
            return _state["token"]
        inherited = os.environ.get(HOLDER)
        if inherited:
            _state.update(depth=1, token=inherited)
            return inherited
    with _acquire_mutex:
        with _mutex:
            if _state["depth"]:
                _state["depth"] += 1
                return _state["token"]
            inherited = os.environ.get(HOLDER)
            if inherited:
                _state.update(depth=1, token=inherited)
                return inherited
        directory = lock_dir()
        started = time.monotonic()
        landing = os.environ.get("MU_LANDING_LOCK")
        last_note = 0.0
        while True:
            for slot in range(slots()):
                stream = open(directory / f"slot-{slot}.lock", "a+b")
                try:
                    locked = try_lock(stream)
                    if locked and landing:
                        # Probe after taking the game lock, so a queued landing always wins.
                        with open(landing, "a+b") as priority:
                            locked = try_lock(priority)
                except BaseException:
                    stream.close()
                    raise
                if locked:
                    break
                stream.close()
            else:
                now = time.monotonic()
                if landing and now - started >= float(os.environ["MU_WORKER_WAIT"]):
                    raise WorkerBusy("Laptop busy. Retry locally.")
                if now - last_note >= 60:
                    taken = "; ".join(describe(info) for _, info in holders()) or "another run"
                    say(f"game lock: waiting for {taken}" if not last_note else
                        f"game lock: still waiting after {now - started:.0f} s for {taken}")
                    last_note = now
                time.sleep(1)
                continue
            break
        info = directory / f"slot-{slot}.json"
        token = f"{os.getpid()}:{slot}"
        try:
            info.write_text(json.dumps({"pid": os.getpid(), "purpose": purpose, "cwd": os.getcwd(),
                                        "host": socket.gethostname(), "since": time.time()}), encoding="utf-8")
            if last_note:
                say(f"game lock: taken after {time.monotonic() - started:.0f} s")
            with _mutex:
                _state.update(depth=1, stream=stream, info=info, token=token)
            os.environ[HOLDER] = token
        except BaseException:
            stream.close()
            raise
        if slots() == 1:
            try:
                _wait_for_foreign_clients(say)
            except BaseException:
                release()
                raise
        return token


def release():
    with _mutex:
        if not _state["depth"]:
            return
        _state["depth"] -= 1
        if _state["depth"]:
            return
        stream, info = _state["stream"], _state["info"]
        _state.update(stream=None, info=None, token=None)
    if stream is None:
        return    # nested into a holder this process inherited; that process releases it
    os.environ.pop(HOLDER, None)
    try:
        info.unlink()
    except OSError:
        pass
    stream.close()   # closing the file releases the lock


@contextmanager
def game_lock(purpose, say=None):
    token = acquire(purpose, say)
    try:
        yield token
    finally:
        release()


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    if argv[:1] == ["--status"]:
        taken = holders()
        for slot, info in taken:
            print(f"slot {slot}: {describe(info)}")
        if not taken:
            print(f"free ({slots()} slot{'s' if slots() != 1 else ''})")
        for pid, command in agent_clients():
            print(f"agent client PID {pid}: {command[:160]}")
        return 0
    if argv[:1] == ["--"] and len(argv) > 1:
        with game_lock("command: " + " ".join(argv[1:3])) as token:
            return subprocess.run(argv[1:], env=dict(os.environ, **{HOLDER: token})).returncode
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main())
