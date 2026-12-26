"""Two processes load the same INI, then change it through the PC and game paths."""
from pathlib import Path
from queue import Queue
import subprocess
import sys
import tempfile
from threading import Thread


def start_writer(exe, mode, path, **options):
    if "cwd" not in options:
        options["cwd"] = path.parent / mode
        options["cwd"].mkdir()
    return subprocess.Popen([exe, mode, str(path)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            text=True, **options)


def wait_ready(writer, timeout):
    ready = Queue()

    def read():
        for line in writer.stdout:
            if line.strip() == "writer ready":
                ready.put(True)
                # Keep draining diagnostics while the writer retries a contended save.
                for _ in writer.stdout:
                    pass
                return
        ready.put(False)

    Thread(target=read, daemon=True).start()
    if not ready.get(timeout=timeout):
        raise RuntimeError("settings writer exited before loading its settings")


def resume_writer(writer):
    writer.stdin.write("\n")
    writer.stdin.flush()


def run(exe, root, concurrent):
    root.mkdir()
    path = root / "settings.ini"
    path.write_text("volume 70\nnoscreenshake 0\nhide_match_hud 0\n"
                    "lcancel_flash_mode 6\nfuture_setting words go here\n")
    names = ("--pc-writer", "--game-writer")
    writers = [start_writer(exe, name, path) for name in names]
    try:
        for writer in writers:
            wait_ready(writer, 10)
        for name, process in zip(names, writers):
            resume_writer(process)
            if not concurrent and process.wait(timeout=10):
                raise RuntimeError(f"{name} failed")
        if any(process.wait(timeout=10) for process in writers):
            raise RuntimeError("settings writer failed")
        subprocess.run([exe, "--check-merge", str(path)], cwd=root, timeout=10, check=True)
    finally:
        for process in writers:
            if process.poll() is None:
                process.kill()
            process.wait()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="melee-settings-merge-") as temp:
        root = Path(temp)
        run(str(Path(sys.argv[1]).resolve()), root / "stale", concurrent=False)
        run(str(Path(sys.argv[1]).resolve()), root / "concurrent", concurrent=True)
