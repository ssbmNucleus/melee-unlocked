"""Record files and directory enumerations for Python quick registrations."""

import atexit
import hashlib
import json
import os
from pathlib import Path
import shutil
import sys


def command_key(args):
    # CTest's spelling can include forward slashes and '..'; sys.argv[0] need not.
    script = os.path.normcase(os.path.abspath(args[0]))
    return hashlib.sha256(json.dumps([script, *args[1:]]).encode()).hexdigest()


def file_stamp(path, stat=os.stat):
    try:
        info = stat(path)
        return info.st_mode, info.st_size, info.st_mtime_ns, info.st_ctime_ns, info.st_ino
    except (FileNotFoundError, NotADirectoryError):
        return None


def main():
    output = os.environ.get("MU_QUICK_TRACE_DIR")
    if not output or not sys.argv or not sys.argv[0]:
        return
    script = sys.argv[0]
    base = os.environ.get("MU_QUICK_TRACE_TOKEN")
    token = base or command_key(sys.argv)
    os.environ["MU_QUICK_TRACE_TOKEN"] = token
    roots = json.loads(os.environ["MU_QUICK_TRACE_ROOTS"])
    roots = [(label, os.path.normcase(path)) for label, path in roots]
    python_roots = {os.path.normcase(os.path.abspath(p)) + os.sep for p in (sys.prefix, sys.base_prefix)}
    temp = tuple(os.path.normcase(os.path.abspath(p)) + os.sep
                 for name in ("TMP", "TEMP", "TMPDIR") if (p := os.environ.get(name)))
    paths = set()
    stamps = {}
    generated = set()
    unsupported = False

    def record(path, kind):
        if not isinstance(path, (str, bytes, os.PathLike)):
            return
        path = os.fsdecode(path)
        if path in {"-c", "-m", "/dev/null"} or os.path.basename(path).upper() == "NUL" or (path.startswith("<") and path.endswith(">")):
            return
        path = os.path.normcase(os.path.abspath(path))
        if path.startswith(temp) or any(path == p or path.startswith(p + os.sep) for p in generated):
            return
        for label, root in roots:
            if path == root or path.startswith(root + os.sep):
                relative = path[len(root):].lstrip(os.sep).replace(os.sep, "/")
                if label == "source" and relative.split("/")[0].startswith((".git", ".amb-")):
                    return
                if relative.endswith((".pyc", ".pyo")):
                    if "__pycache__/" in relative:
                        parent, name = relative.rsplit("__pycache__/", 1)
                        relative = parent + name.split(".")[0] + ".py"
                    else:
                        relative = relative[:-1]
                paths.add((label, relative, kind))
                if kind == "file":
                    stamps.setdefault((label, relative), file_stamp(os.path.join(root, relative)))
                return
        # CTest may use a different Python installation than the runner. Key
        # its standard library and installed modules by their actual paths.
        if any(path.startswith(root) for root in python_roots):
            paths.add(("tool", path, kind))
            if kind == "file":
                stamps.setdefault(("tool", path), file_stamp(path))
            return
        # Static registrations and recognized launches account for other
        # toolchain files. Unaccounted external reads prevent reuse.
        nonlocal unsupported
        if kind == "file":
            unsupported = True

    def audit(event, args):
        nonlocal unsupported
        if event in {"tempfile.mkdtemp", "tempfile.mkstemp"}:
            generated.add(os.path.normcase(os.path.abspath(args[0])))
        elif event == "open":
            path, _, flags = args
            if not (flags & (os.O_WRONLY | os.O_RDWR)):
                record(path, "file")
        elif event in ("os.listdir", "os.scandir"):
            record(args[0] or os.getcwd(), "dir")
        elif event == "subprocess.Popen":
            exe, arguments, cwd, env = args
            if not isinstance(arguments, (list, tuple)):
                # CPython passes a Windows command line to this event. Parse the
                # same quoting convention used by subprocess.list2cmdline.
                if os.name != "nt" or not isinstance(arguments, str):
                    unsupported = True
                    return
                arguments = split_command(arguments)
            cwd = cwd or os.getcwd()
            if not arguments:
                unsupported = True
                return
            exe = os.fsdecode(exe or arguments[0])
            actual = (os.path.join(cwd, exe) if os.path.dirname(exe)
                      else shutil.which(exe, path=(env or os.environ).get("PATH")))
            if actual:
                absolute = os.path.normcase(os.path.abspath(actual))
                if absolute == python_alias and python_image != python_alias:
                    paths.add(("tool", python_alias, "alias"))
                    absolute = python_image
                if absolute.startswith(temp) or any(absolute.startswith(root + os.sep)
                                                    for _, root in roots):
                    record(absolute, "file")
                else:
                    # Keep the absolute tool identity and hash it as an input.
                    paths.add(("tool", absolute, "file"))
                    stamps.setdefault(("tool", absolute), file_stamp(absolute))
            else:
                unsupported = True
            for argument in arguments[1:]:
                if isinstance(argument, (str, bytes)) and not os.fsdecode(argument).startswith("-"):
                    path = os.path.join(cwd, os.fsdecode(argument))
                    if os.path.isfile(path):
                        absolute = os.path.normcase(os.path.abspath(path))
                        if any(absolute.startswith(root + os.sep) for _, root in roots):
                            record(path, "file")

    python_alias = python_image = os.path.normcase(os.path.abspath(sys.executable))
    if os.name == "nt":
        # Import before attaching the hook so the tracer's own tool imports
        # cannot become inputs.
        import ctypes
        from ctypes import wintypes

        parse = ctypes.windll.shell32.CommandLineToArgvW
        parse.argtypes = [wintypes.LPCWSTR, ctypes.POINTER(ctypes.c_int)]
        parse.restype = ctypes.POINTER(wintypes.LPWSTR)
        release = ctypes.windll.kernel32.LocalFree
        release.argtypes = [ctypes.c_void_p]
        release.restype = ctypes.c_void_p
        image = ctypes.create_unicode_buffer(32768)
        if ctypes.windll.kernel32.GetModuleFileNameW(None, image, len(image)):
            python_image = os.path.normcase(image.value)

        def split_command(command):
            count = ctypes.c_int()
            argv = parse(command, ctypes.byref(count))
            if not argv:
                return []
            try:
                return argv[:count.value]
            finally:
                release(argv)

    def save():
        if not base:
            record(script, "file")
        outputs = [(label, path[len(root):].lstrip(os.sep).replace(os.sep, "/"))
                   for path in generated for label, root in roots if path.startswith(root + os.sep)]
        data = {"inputs": sorted(paths), "outputs": outputs, "complete": not unsupported, "root": not base,
                "stamps": [(label, path, stamp) for (label, path), stamp in stamps.items()]}
        file = Path(output) / f"{token}.{os.getpid()}.json"
        with file.open("w", encoding="utf-8") as stream:
            json.dump(data, stream)

    def observe(event, args):
        nonlocal unsupported
        try:
            audit(event, args)
        except (OSError, TypeError, ValueError):
            unsupported = True

    atexit.register(save)
    sys.addaudithook(observe)

    # Python audit hooks do not see Path.exists()/is_file()/is_dir(). A
    # missing file tested this way must invalidate a pass when it appears.
    def instrument_stat(stat):
        def wrapped(path, *args, **kwargs):
            if kwargs.get("dir_fd") is None:
                record(path, "probe")
            return stat(path, *args, **kwargs)
        return wrapped

    os.stat = instrument_stat(os.stat)
    os.lstat = instrument_stat(os.lstat)


main()
