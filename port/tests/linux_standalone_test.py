"""Test Nucleus.sh data-folder routing, locks, agent-path guards, and `--move-standalone-data`
without opening a game window (uses a stand-in `getent` home for agent guard cases).

    python3 port/tests/linux_standalone_test.py <Nucleus.sh> <melee_source> [--migration-errors]
"""
# SPDX-License-Identifier: GPL-2.0-or-later
import contextlib
import fcntl
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import traceback

FAKE_GAME = """#!{python}
import json, os, sys
if sys.argv[1:2] == ['--move-standalone-data']:
    os.execv({real!r}, [{real!r}] + sys.argv[1:])
print(json.dumps([os.getenv('MELEE_STANDALONE_DATA'), sys.argv[1:], os.getenv('MELEE_FOLDER_LOCK_FD')]))
"""

# Inject a non-busy folder lock error, or a drive without hard links and no-replace renames.
MIGRATION_FAULT_SHIM = r"""
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
int flock(int fd, int operation) {
  const char* folder = getenv("MU_TEST_LOCK_ERROR");
  struct stat target, held;
  if (folder && operation == (LOCK_EX | LOCK_NB) && stat(folder, &target) == 0 &&
      fstat(fd, &held) == 0 && target.st_dev == held.st_dev && target.st_ino == held.st_ino) {
    errno = EOPNOTSUPP;
    return -1;
  }
  return ((int (*)(int, int))dlsym(RTLD_NEXT, "flock"))(fd, operation);
}
static int there(const char* path) {
  const char* prefix = getenv("MU_TEST_NO_LINKS");
  return prefix && *prefix && path && strncmp(path, prefix, strlen(prefix)) == 0;
}
int link(const char* from, const char* to) {
  if (there(to)) { errno = EPERM; return -1; }
  return ((int (*)(const char*, const char*))dlsym(RTLD_NEXT, "link"))(from, to);
}
int linkat(int a, const char* from, int b, const char* to, int flags) {
  if (there(to)) { errno = EPERM; return -1; }
  return ((int (*)(int, const char*, int, const char*, int))dlsym(RTLD_NEXT, "linkat"))(a, from, b, to, flags);
}
long syscall(long number, ...) {
  va_list ap;
  va_start(ap, number);
  long a[6];
  for (int i = 0; i < 6; ++i) a[i] = va_arg(ap, long);
  va_end(ap);
  if (number == SYS_renameat2 && (a[4] & 1) && there((const char*)a[3])) { errno = EINVAL; return -1; }
  return ((long (*)(long, ...))dlsym(RTLD_NEXT, "syscall"))(number, a[0], a[1], a[2], a[3], a[4], a[5]);
}
"""

FAILURES = []


@contextlib.contextmanager
def case(name):
    try:
        yield
    except Exception:   # an assertion, or the launcher not answering as it should
        FAILURES.append(name)
        print(f"FAIL {name}\n{traceback.format_exc()}", flush=True)
    else:
        print(f"PASS {name}", flush=True)


def other_drive(root):
    """A writable folder on another filesystem than `root`, or None."""
    here = os.stat(root).st_dev
    candidates = [os.environ.get("MU_TEST_OTHER_FS"), "/dev/shm", os.environ.get("XDG_RUNTIME_DIR"),
                  f"/run/user/{os.getuid()}", "/var/tmp", os.environ.get("HOME")]
    for candidate in candidates:
        if not candidate or not os.path.isdir(candidate) or not os.access(candidate, os.W_OK):
            continue
        if os.stat(candidate).st_dev != here:
            return Path(tempfile.mkdtemp(prefix="mu_standalone_other_", dir=candidate))
    return None


class Launcher:
    def __init__(self, launcher, real, root):
        self.launcher, self.real, self.root = launcher, real, root
        self.env = {k: v for k, v in os.environ.items() if k not in ("DISPLAY", "WAYLAND_DISPLAY")}
        self.env.update(HOME=str(root / "home"), XDG_DATA_HOME=str(root / "xdg"), MELEE_AGENT_COPY="1")
        self.disc = root / "melee.iso"
        self.disc.write_bytes(b"GALE01\0\2")

    def extraction(self, name, parent=None):
        folder = (parent or self.root) / name
        folder.mkdir(parents=True)
        shutil.copyfile(self.launcher, folder / "Nucleus.sh")
        exe = folder / "melee_source"
        exe.write_text(FAKE_GAME.format(python=sys.executable, real=str(self.real)))
        exe.chmod(0o700)
        (folder / "melee_source_compat").symlink_to(exe)
        return folder

    def start(self, folder, *args, data=None, env=None, shell="/bin/sh"):
        env = dict(self.env, **(env or {}))   # a value None: the variable is unset
        if data is not None:
            env["XDG_DATA_HOME"] = str(data)
        env = {k: v for k, v in env.items() if v is not None}
        return subprocess.run([shell, str(folder / "Nucleus.sh"), *map(str, args)], cwd=self.root, env=env,
                              capture_output=True, text=True, timeout=60)

    def run(self, folder, *args, data=None, env=None, shell="/bin/sh"):
        done = self.start(folder, *args, data=data, env=env, shell=shell)
        assert done.returncode == 0, (done.returncode, done.stdout, done.stderr)
        standalone, argv, lock = json.loads(done.stdout)
        return standalone, dict(zip(argv[::2], argv[1::2])), lock, done.stderr


def markers(data):
    return sorted(p.name for p in data.glob(".migrated-*"))


def put(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return path


def tree(folder):
    """Everything under `folder`: each file's bytes, each link's target, each folder."""
    return {str(p.relative_to(folder)): ("link", os.readlink(p)) if p.is_symlink() else
            p.read_bytes() if p.is_file() else "folder" for p in sorted(folder.rglob("*"))}


def migration_fault_shim(root):
    compiler = shutil.which("cc") or shutil.which("gcc")
    if compiler is None:
        print("SKIP no C compiler: migration faults are not checked")
        return None
    source, shim = root / "migration_faults.c", root / "migration_faults.so"
    source.write_text(MIGRATION_FAULT_SHIM)
    subprocess.run([compiler, "-shared", "-fPIC", "-O1", "-o", str(shim), str(source), "-ldl"],
                   check=True, capture_output=True, timeout=120)
    return shim


def check_migration_errors(real, root, shim):
    for fault in ("source lock", "destination lock", "no atomic publication"):
        with case(f"{fault}: old files and existing destination are kept"):
            folder = root / fault
            old, data = folder / "old", folder / "data"
            put(old / "port-settings.ini", b"volume 17\n")
            put(old / "GeckoCodes.ini", b"old codes")
            put(data / "GeckoCodes.ini", b"current codes")
            marker = data / ".migrated-test"
            old_tree = tree(old)
            env = dict(os.environ, LD_PRELOAD=str(shim), LC_ALL="C", MELEE_AGENT_COPY="1")
            if fault == "no atomic publication":
                env["MU_TEST_NO_LINKS"] = str(data)
                message = "Operation not supported"
            else:
                lock_folder = old if fault == "source lock" else data
                env["MU_TEST_LOCK_ERROR"] = str(lock_folder)
                message = f"could not lock {lock_folder}"
            done = subprocess.run([str(real), "--move-standalone-data", str(old), str(data), str(marker)],
                                  cwd=folder, env=env, capture_output=True, text=True, timeout=20)
            assert done.returncode == 1 and message in done.stdout, (done.returncode, done.stdout, done.stderr)
            assert tree(old) == old_tree
            assert {name: value for name, value in tree(data).items() if name != "migration.log"} == {
                "GeckoCodes.ini": b"current codes",
            }


def main(launcher, real, migration_errors_only=False):
    with tempfile.TemporaryDirectory(prefix="mu_standalone_") as scratch:
        root = Path(scratch).resolve()   # agent runs hand the game the data folder with every link resolved
        shim = migration_fault_shim(root)
        if shim is not None:
            check_migration_errors(real, root, shim)
        if migration_errors_only:
            return
        game = Launcher(launcher, real, root)
        data = root / "xdg" / "Nucleus Client"
        old, fresh = game.extraction("old"), game.extraction("fresh")
        legacy_card = old / "User" / "GC" / "CardA"
        saved_card = data / "User" / "GC" / "CardA"
        for folder in (legacy_card, saved_card, old / "Replays"):
            folder.mkdir(parents=True)
        (legacy_card / "memory.gci").write_bytes(b"old save")
        (legacy_card / "keep.gci").write_bytes(b"old copy")
        (saved_card / "keep.gci").write_bytes(b"new copy")
        (old / "Replays" / "Game.slp").write_bytes(b"old replay")
        (old / "Replays" / "latest.slp").symlink_to("Game.slp")
        (old / "port-settings.ini").write_text("volume 17\n")

        with case("a managed launch (the desktop app's own folders) moves nothing"):
            explicit = ("--user-dir", str(root / "app-user"), "--settings-path", str(root / "app.ini"))
            standalone, args, _, _ = game.run(old, game.disc, *explicit)
            assert standalone is None and args["--user-dir"] == explicit[1] and args["--settings-path"] == explicit[3]
            assert (legacy_card / "memory.gci").exists() and not markers(data)

        with case("the old data merged in, the data folder's own file kept, the player told, the lock passed on"):
            standalone, args, lock, err = game.run(old, game.disc)
            assert standalone == str(data) and args["--settings-path"] == str(data / "port-settings.ini")
            assert args["--user-dir"] == str(data / "User" / "Slippi")
            assert args["--card-dir"] == str(saved_card) and args["--replay-dir"] == str(data / "Replays")
            assert (saved_card / "memory.gci").read_bytes() == b"old save"
            assert (saved_card / "keep.gci").read_bytes() == b"new copy"
            assert (legacy_card / "keep.gci").read_bytes() == b"old copy"
            assert not (legacy_card / "memory.gci").exists()
            assert (data / "port-settings.ini").read_text() == "volume 17\n"
            assert (data / "Replays" / "Game.slp").read_bytes() == b"old replay"
            assert (data / "Replays" / "latest.slp").read_bytes() == b"old replay"
            assert len(markers(data)) == 1 and "still in" in err, err
            assert lock == "8,9", lock

        with case("each extraction has its own marker; with XDG_DATA_HOME unset, ~/.local/share"):
            (fresh / "port-settings.ini").write_text("volume 99\n")
            standalone, args, _, _ = game.run(fresh)
            assert standalone == str(data) and args["--iso"] == str(game.disc)
            assert args["--sys-dir"] == str(fresh / "Sys")
            assert (fresh / "port-settings.ini").read_text() == "volume 99\n"
            assert (data / "port-settings.ini").read_text() == "volume 17\n"
            assert len(markers(data)) == 2, markers(data)
            env = dict(game.env)
            env.pop("XDG_DATA_HOME")
            done = subprocess.run(["/bin/sh", str(fresh / "Nucleus.sh"), str(game.disc)], cwd=root, env=env,
                                  capture_output=True, text=True, timeout=60)
            assert json.loads(done.stdout)[0] == str(root / "home" / ".local" / "share" / "Nucleus Client")

        with case("fresh then old: an extraction started after a fresh one still has its data moved"):
            data2 = root / "xdg2"
            new_first, older = game.extraction("new-first"), game.extraction("older")
            (older / "User" / "GC" / "CardA").mkdir(parents=True)
            (older / "User" / "GC" / "CardA" / "memory.gci").write_bytes(b"older save")
            (older / "port-settings.ini").write_text("volume 5\n")
            game.run(new_first, game.disc, data=data2)
            game.run(older, game.disc, data=data2)
            moved_to = data2 / "Nucleus Client"
            assert (moved_to / "User" / "GC" / "CardA" / "memory.gci").read_bytes() == b"older save"
            assert (moved_to / "port-settings.ini").read_text() == "volume 5\n"
            assert not (older / "User").exists() and not (older / "port-settings.ini").exists()

        with case("same drive: a replay open for writing keeps every byte written after the move"):
            data3 = root / "xdg3"
            writing = game.extraction("writing")
            (writing / "Replays").mkdir()
            with open(writing / "Replays" / "live.slp", "ab") as writer:
                writer.write(b"first half ")
                writer.flush()
                game.run(writing, game.disc, data=data3)
                writer.write(b"second half")
            live = data3 / "Nucleus Client" / "Replays" / "live.slp"
            assert live.read_bytes() == b"first half second half", live.read_bytes()
            assert not (writing / "Replays").exists()

        with case("a relative symbolic link keeps leading to the same folder"):
            data4 = root / "xdg4"
            linked = game.extraction("linked", parent=root / "games")
            storage = root / "games" / "legacy-storage"
            (storage / "GC" / "CardA").mkdir(parents=True)
            (storage / "GC" / "CardA" / "memory.gci").write_bytes(b"linked save")
            (linked / "User").symlink_to("../legacy-storage")
            game.run(linked, game.disc, data=data4)
            user = data4 / "Nucleus Client" / "User"
            assert user.is_symlink() and os.path.realpath(user) == os.path.realpath(storage), os.readlink(user)
            assert (user / "GC" / "CardA" / "memory.gci").read_bytes() == b"linked save"
            assert not os.path.lexists(linked / "User")

        with case("a staging folder a cut-short move left is removed on the next start"):
            data7 = root / "xdg7"
            again = game.extraction("again")
            game.run(again, game.disc, data=data7)
            orphan = data7 / "Nucleus Client" / ".migration.Ab12Cd"
            orphan.mkdir()
            (orphan / "file").write_bytes(b"half a copy")
            game.run(again, game.disc, data=data7)
            assert not orphan.exists()

        with case("Gecko codes, plugin approvals, controller profiles and PhobGCC calibrations move with the settings"):
            data8 = root / "xdg8" / "Nucleus Client"
            kin = game.extraction("settings-kin")
            kept_beside = {"port-settings.ini": b"volume 6\n", "GeckoCodes.ini": b"[Gecko]\n$Player code\n",
                           "plugin-approvals.json": b'{"wolf": 1}', "ControllerProfiles/pad.ini": b"[pad]\nport 1\n",
                           "PhobGCC/calibration.json": b'{"notch": 3}'}
            for name, body in kept_beside.items():
                put(kin / name, body)
            game.run(kin, game.disc, data=data8.parent)
            for name, body in kept_beside.items():
                assert (data8 / name).read_bytes() == body, name
                assert not (kin / name).exists(), name
            assert not (kin / "ControllerProfiles").exists() and not (kin / "PhobGCC").exists()

        with case("nothing to move: the game starts even where a move would fail (a read-only data folder)"):
            data11 = root / "xdg11" / "Nucleus Client"
            unpacked = game.extraction("unpacked")
            for sub in ("User/Slippi", "Replays"):   # the empty folders the package makes
                (unpacked / sub).mkdir(parents=True)
            data11.mkdir(parents=True)
            data11.chmod(0o555)
            try:
                standalone, args, _, _ = game.run(unpacked, game.disc, data=data11.parent)
            finally:
                data11.chmod(0o755)
            assert standalone == str(data11) and args["--iso"] == str(game.disc), (standalone, args)
            assert (unpacked / "User" / "Slippi").is_dir() and (unpacked / "Replays").is_dir()

        if os.geteuid() == 0:
            print("SKIP an entry that cannot be read: running as root, every entry can be read")
        else:
            with case("an entry that cannot be read stops the start with what failed and what to do"):
                data10 = root / "xdg10" / "Nucleus Client"
                closed = game.extraction("unreadable")
                hidden = closed / "User" / "GC"
                put(hidden / "CardA" / "memory.gci", b"closed save")
                hidden.chmod(0)
                try:
                    done = game.start(closed, game.disc, data=data10.parent)
                finally:
                    hidden.chmod(0o755)
                assert done.returncode == 1 and not done.stdout, (done.returncode, done.stdout, done.stderr)
                assert f"not allowed to read {hidden}" in done.stderr, done.stderr
                assert "Give your account access" in done.stderr and "Nothing was lost" in done.stderr, done.stderr
                assert (hidden / "CardA" / "memory.gci").read_bytes() == b"closed save" and not markers(data10)

        with case("a game of another copy on the same data folder: nothing moves until it is closed"):
            data12 = root / "xdg12" / "Nucleus Client"
            data12.mkdir(parents=True)
            second = game.extraction("second-copy")
            (second / "port-settings.ini").write_text("volume 8\n")
            held = os.open(data12, os.O_RDONLY)
            try:
                fcntl.flock(held, fcntl.LOCK_SH)   # what a running game holds
                done = game.start(second, game.disc, data=data12.parent)
                assert done.returncode == 1 and "Another copy" in done.stderr, (done.returncode, done.stderr)
                assert (second / "port-settings.ini").exists() and not (data12 / "port-settings.ini").exists()
                assert not markers(data12)
            finally:
                os.close(held)
            game.run(second, game.disc, data=data12.parent)
            assert (data12 / "port-settings.ini").read_text() == "volume 8\n"
            assert not (second / "port-settings.ini").exists()

        with case("two starts of one extraction at once: one of them always moves the data"):
            for n in range(10):   # a race: before the fix about one round in six refused both
                twice, data17 = game.extraction(f"twice-{n}"), root / f"xdg17-{n}"
                put(twice / "Replays" / "game.slp", b"replay")
                env = dict(game.env, XDG_DATA_HOME=str(data17))
                starts = [subprocess.Popen(["/bin/sh", str(twice / "Nucleus.sh"), str(game.disc)], cwd=root, env=env,
                                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
                          for _ in range(2)]
                results = [(start.communicate(timeout=60), start.returncode) for start in starts]
                assert min(code for _, code in results) == 0, (n, results)
                assert (data17 / "Nucleus Client" / "Replays" / "game.slp").read_bytes() == b"replay"

        with case("the game holds both folders' locks shared, and waits for a move under way"):
            holder, data9 = game.extraction("holder"), root / "xdg9"
            data9.mkdir()
            fds = [os.open(holder, os.O_RDONLY), os.open(data9, os.O_RDONLY)]
            mover = os.open(data9, os.O_RDONLY)
            try:
                fcntl.flock(mover, fcntl.LOCK_EX)   # a move under way
                env = dict(game.env, MELEE_FOLDER_LOCK_FD=",".join(map(str, fds)))
                started = subprocess.Popen([str(game.real), "--version"], cwd=root, env=env, pass_fds=fds,
                                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
                try:
                    time.sleep(1.5)
                    assert started.poll() is None, "the game did not wait for the move"
                    fcntl.flock(mover, fcntl.LOCK_UN)
                    out, err = started.communicate(timeout=30)
                finally:
                    if started.poll() is None:
                        started.kill()
                        started.wait(timeout=10)
                assert started.returncode == 0 and "Waiting" in err, (started.returncode, out, err)
                fcntl.flock(mover, fcntl.LOCK_SH | fcntl.LOCK_NB)   # shared: a second game is never kept out
            finally:
                for fd in fds + [mover]:
                    os.close(fd)

        with case("a game started without Nucleus.sh's descriptors (the desktop app's way) holds its settings "
                  "folder: it waits for a move, and a move waits for it"):
            data16 = root / "xdg16" / "Nucleus Client"
            data16.mkdir(parents=True)
            env = {k: v for k, v in game.env.items() if k != "MELEE_FOLDER_LOCK_FD"}
            own_paths = ["--user-dir", str(root / "game16-user"),
                         "--settings-path", str(data16 / "port-settings.ini")]
            mover = os.open(data16, os.O_RDONLY)
            try:
                fcntl.flock(mover, fcntl.LOCK_EX)   # a move under way
                started = subprocess.Popen([str(game.real), *own_paths, "--version"], cwd=root, env=env,
                                           stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                           text=True)
                try:
                    time.sleep(1.5)
                    assert started.poll() is None, "the game did not wait for the move"
                    fcntl.flock(mover, fcntl.LOCK_UN)
                    out, err = started.communicate(timeout=30)
                finally:
                    if started.poll() is None:
                        started.kill()
                        started.wait(timeout=10)
                assert started.returncode == 0 and "Waiting" in err, (started.returncode, out, err)
            finally:
                os.close(mover)
            # The game stops at opening its input script, a pipe nobody writes yet, holding its folder; then
            # it reads an empty script and ends there (exit 1) with nothing of a match started.
            script = root / "game16.script"
            os.mkfifo(script)
            app_copy = game.extraction("app-folder-copy")
            (app_copy / "port-settings.ini").write_text("volume 9\n")
            started = subprocess.Popen([str(game.real), "--hidden", "--no-dialogs", *own_paths,
                                        "--script", str(script)], cwd=root, env=env, stdin=subprocess.DEVNULL,
                                       stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            try:
                probe = os.open(data16, os.O_RDONLY)
                try:
                    deadline = time.monotonic() + 10
                    while True:   # held once a lock of our own can no longer be had
                        try:
                            fcntl.flock(probe, fcntl.LOCK_EX | fcntl.LOCK_NB)
                        except BlockingIOError:
                            break
                        fcntl.flock(probe, fcntl.LOCK_UN)
                        assert started.poll() is None and time.monotonic() < deadline, (
                            "the game never held its folder")
                        time.sleep(0.05)
                finally:
                    os.close(probe)
                done = game.start(app_copy, game.disc, data=data16.parent)
                assert done.returncode == 1 and "Another copy" in done.stderr, (done.returncode, done.stderr)
                assert (app_copy / "port-settings.ini").exists() and not (data16 / "port-settings.ini").exists()
                assert not markers(data16)
                os.close(os.open(script, os.O_WRONLY | os.O_NONBLOCK))   # ENXIO if the game is not reading it
                out, err = started.communicate(timeout=60)
                assert started.returncode == 1 and "cannot load input script" in err, (started.returncode, err)
            finally:
                if started.poll() is None:
                    started.kill()
                    started.wait(timeout=10)
            game.run(app_copy, game.disc, data=data16.parent)   # the game has ended: the move goes ahead
            assert (data16 / "port-settings.ini").read_text() == "volume 9\n"

        # The account's own data folder, a stand-in: a getent first on PATH answers this account with a home
        # inside the test folder, so a route that wrongly leads there writes nothing real.
        account = root / "account-home"
        own = account / ".local" / "share" / "Nucleus Client"
        tools = root / "account-tools"
        tools.mkdir()
        (tools / "getent").write_text("#!/bin/sh\n"   # the password database's answer for this account
                                      '[ "$1" = passwd ] && [ "$2" = "$(id -u)" ] && '
                                      f"echo 'player:x:{os.getuid()}:{os.getgid()}:Player:{account}:/bin/sh'\n")
        (tools / "getent").chmod(0o700)
        path = f"{tools}:{os.environ.get('PATH', '/usr/bin:/bin')}"

        def seed():   # the player's data folder as a player left it
            shutil.rmtree(account, ignore_errors=True)
            put(own / "User" / "disc-path", b"/player/own/melee.iso\n")
            put(own / "port-settings.ini", b"player settings\n")

        seed()
        with case("an agent run never starts on the account's own home (HOME, or XDG_DATA_HOME there)"):
            refused = game.extraction("refused")
            (refused / "port-settings.ini").write_text("volume 4\n")
            before = tree(account)
            for change in ({"HOME": str(account)}, {"XDG_DATA_HOME": str(account / ".local" / "share")},
                           {"HOME": str(account) + "/"}):
                done = game.start(refused, game.disc, env=dict(change, PATH=path))
                assert done.returncode == 2 and "refuses a standalone start" in done.stderr, (
                    change, done.returncode, done.stdout, done.stderr)
                assert not done.stdout and tree(account) == before, (change, tree(account))
                assert (refused / "port-settings.ini").read_text() == "volume 4\n"
            game.run(refused, game.disc, data=root / "xdg15", env={"PATH": path})   # a test HOME: as usual
            assert (root / "xdg15" / "Nucleus Client" / "port-settings.ini").read_text() == "volume 4\n"

        # Every route by which a test HOME or XDG_DATA_HOME still leads to the account's data folder.
        linked_local, linked_data, linked_xdg = root / "route-home-local", root / "route-home-data", root / "route-xdg"
        linked_local.mkdir()
        (linked_local / ".local").symlink_to(account / ".local")
        (linked_data / ".local" / "share").mkdir(parents=True)
        (linked_data / ".local" / "share" / "Nucleus Client").symlink_to(own)
        linked_xdg.mkdir()
        (linked_xdg / "Nucleus Client").symlink_to(own)
        routes = [
            ("a test HOME whose .local links to the account's .local",
             {"HOME": str(linked_local), "XDG_DATA_HOME": None}, "/bin/sh"),
            ("a test HOME whose .local/share/Nucleus Client links to the account's",
             {"HOME": str(linked_data), "XDG_DATA_HOME": None}, "/bin/sh"),
            ("a test XDG_DATA_HOME whose Nucleus Client links to the account's",
             {"XDG_DATA_HOME": str(linked_xdg)}, "/bin/sh"),
            ("HOME spelled //<the account's home> under bash",
             {"HOME": "/" + str(account), "XDG_DATA_HOME": None}, shutil.which("bash")),
            ("an XDG_DATA_HOME through a missing folder and ..",
             {"XDG_DATA_HOME": f"{root}/missing/../{account.name}/.local/share"}, "/bin/sh"),
            ("the older flag YOUGAME_AGENT_COPY=1 (no MELEE_AGENT_COPY) with HOME the account's home",
             {"MELEE_AGENT_COPY": None, "YOUGAME_AGENT_COPY": "1", "HOME": str(account), "XDG_DATA_HOME": None},
             "/bin/sh"),
        ]
        for number, (name, change, shell) in enumerate(routes):
            if shell is None:
                print(f"SKIP an agent run on the account's data folder, {name}: no bash here")
                continue
            seed()
            with case(f"an agent run never writes into the account's own data folder: {name}"):
                route = game.extraction(f"route-{number}")
                put(route / "port-settings.ini", b"agent settings\n")
                put(route / "GeckoCodes.ini", b"agent codes\n")
                before = tree(account)
                done = game.start(route, game.disc, env=dict(change, PATH=path), shell=shell)
                assert done.returncode == 2 and "refuses a standalone start" in done.stderr and not done.stdout, (
                    done.returncode, done.stdout, done.stderr)
                assert tree(account) == before, sorted(k for k, v in tree(account).items() if before.get(k) != v)
                assert (route / "port-settings.ini").exists() and (route / "GeckoCodes.ini").exists()
                assert not (root / "missing").exists()   # refused before any folder was made
        seed()
        with case("an agent run with a plain test HOME still starts, its data in that HOME, the account's untouched"):
            plain = root / "route-plain-home"
            plain.mkdir()
            started_plain = game.extraction("route-plain")
            put(started_plain / "GeckoCodes.ini", b"agent codes\n")
            before = tree(account)
            standalone, args, _, _ = game.run(started_plain, game.disc,
                                              env={"HOME": str(plain), "XDG_DATA_HOME": None, "PATH": path})
            moved = plain / ".local" / "share" / "Nucleus Client"
            assert standalone == str(moved) and args["--settings-path"] == str(moved / "port-settings.ini"), (
                standalone, args)
            assert (moved / "GeckoCodes.ini").read_bytes() == b"agent codes\n" and tree(account) == before

        data5 = root / "xdg5"
        busy = game.extraction("busy")
        (busy / "port-settings.ini").write_text("volume 1\n")
        with case("nothing moves while a game started from the folder holds its lock"):
            held = os.open(busy, os.O_RDONLY)
            try:
                fcntl.flock(held, fcntl.LOCK_SH)
                done = game.start(busy, game.disc, data=data5)
                assert done.returncode == 1 and "running from this folder" in done.stderr, (done.returncode, done.stderr)
                assert (busy / "port-settings.ini").exists() and not markers(data5 / "Nucleus Client")
            finally:
                os.close(held)
        with case("nothing moves while a program from the folder runs (the earlier launcher's game)"):
            shutil.copy("/bin/sleep", busy / "earlier-game")
            earlier = subprocess.Popen(["sleep", "60"], executable=str(busy / "earlier-game"))
            try:
                done = game.start(busy, game.disc, data=data5)
                assert done.returncode == 1 and "running from this folder" in done.stderr, (done.returncode, done.stderr)
                assert (busy / "port-settings.ini").exists() and not markers(data5 / "Nucleus Client")
            finally:
                earlier.kill()
                earlier.wait(timeout=10)
            game.run(busy, game.disc, data=data5)
            assert (data5 / "Nucleus Client" / "port-settings.ini").read_text() == "volume 1\n"

        other = other_drive(root)
        if other is None:
            print("SKIP no second filesystem here (set MU_TEST_OTHER_FS): the move across drives is not checked")
            return
        with case("another drive: a replay open for writing waits for a later start, then moves whole"):
            try:
                data6 = other / "xdg"
                across = game.extraction("across")
                (across / "Replays").mkdir()
                (across / "Replays" / "done.slp").write_bytes(b"finished")
                (across / "port-settings.ini").write_text("volume 3\n")
                moved = data6 / "Nucleus Client"
                with open(across / "Replays" / "live.slp", "ab") as writer:
                    writer.write(b"first half ")
                    writer.flush()
                    _, _, _, err = game.run(across, game.disc, data=data6)
                    assert (moved / "Replays" / "done.slp").read_bytes() == b"finished"
                    assert (moved / "port-settings.ini").read_text() == "volume 3\n"
                    assert not (moved / "Replays" / "live.slp").exists() and (across / "Replays" / "live.slp").exists()
                    assert not markers(moved) and "in use" in err, err
                    assert "open for writing" in (moved / "migration.log").read_text()
                    writer.write(b"second half")
                game.run(across, game.disc, data=data6)
                assert (moved / "Replays" / "live.slp").read_bytes() == b"first half second half"
                assert not (across / "Replays").exists() and len(markers(moved)) == 1
                assert not list(moved.glob(".migration.*"))
            finally:
                shutil.rmtree(other / "xdg", ignore_errors=True)
        if shim is None:
            shutil.rmtree(other, ignore_errors=True)
            return
        with case("another drive without hard links or no-replace renames: the old data stays in place"):
            try:
                data14 = other / "no-links"
                bare = game.extraction("no-links")
                put(bare / "Replays" / "Game.slp", b"copied replay")
                put(bare / "port-settings.ini", b"volume 2\n")
                put(bare / "User" / "GC" / "CardA" / "memory.gci", b"copied save")
                put(bare / "User" / "GC" / "CardA" / "keep.gci", b"old copy")
                moved = data14 / "Nucleus Client"
                put(moved / "User" / "GC" / "CardA" / "keep.gci", b"already here")
                done = game.start(bare, game.disc, data=data14,
                                  env={"LD_PRELOAD": str(shim), "MU_TEST_NO_LINKS": str(data14), "LC_ALL": "C"})
                assert done.returncode == 1 and "Operation not supported" in done.stderr, (done.returncode, done.stderr)
                assert not (moved / "Replays" / "Game.slp").exists()
                assert not (moved / "port-settings.ini").exists()
                assert not (moved / "User" / "GC" / "CardA" / "memory.gci").exists()
                assert (moved / "User" / "GC" / "CardA" / "keep.gci").read_bytes() == b"already here"
                assert (bare / "Replays" / "Game.slp").read_bytes() == b"copied replay"
                assert (bare / "port-settings.ini").read_bytes() == b"volume 2\n"
                assert (bare / "User" / "GC" / "CardA" / "memory.gci").read_bytes() == b"copied save"
                assert (bare / "User" / "GC" / "CardA" / "keep.gci").read_bytes() == b"old copy"
                assert not markers(moved) and not list(moved.glob(".migration.*"))
            finally:
                shutil.rmtree(other, ignore_errors=True)


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), sys.argv[3:] == ["--migration-errors"])
    print("FAILED: " + "; ".join(FAILURES) if FAILURES else "all passed")
    sys.exit(1 if FAILURES else 0)
