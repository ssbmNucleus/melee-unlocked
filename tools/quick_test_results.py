"""Content-addressed pass records for the disc-free CTest tier."""

from functools import cache
import hashlib
import json
import os
import re
from pathlib import Path
import platform
import shlex
import shutil
import sqlite3
import subprocess
import tempfile
import sys

from build_jobs import machine_cache
from quick_test_selection import FIXTURE_INPUTS
from quick_trace.sitecustomize import command_key, file_stamp


TRACE = Path(__file__).with_name("quick_trace")
PROPERTIES = {"LABELS", "WORKING_DIRECTORY", "TIMEOUT", "ENVIRONMENT", "SKIP_RETURN_CODE",
              "WILL_FAIL", "SKIP_REGULAR_EXPRESSION", "PASS_REGULAR_EXPRESSION",
              "FAIL_REGULAR_EXPRESSION", "RUN_SERIAL", "PROCESSORS", "RESOURCE_LOCK", "DISABLED"}
# Native fixtures cannot be instrumented by a Python hook. Include their fixture
# data and declare inputs that the program computes at runtime, outside its argv.
NATIVE_INPUTS = {
    "port_new_stages": tuple(("source", f"port/tests/fixtures/nucleus_custom_stages_page{n}.json", "file")
                             for n in (1, 2)),
}
# These registrations depend on the host's ELF loader or git's tracked file list.
ALWAYS_RUN = {"native_elf_game_load", "tools_size_ratchet"}


def digest(value):
    return hashlib.sha256(json.dumps(value, sort_keys=True, separators=(",", ":"),
                                     ensure_ascii=True).encode()).hexdigest()


def normalized(path):
    return os.path.normcase(os.path.abspath(path))


class Results:
    def __init__(self, root, ctest, env, temp=None):
        self.root, self.ctest, self.env = root, ctest, env
        self.temp = temp
        git = shutil.which("git")
        if not git:
            raise OSError("Git is unavailable")
        common = subprocess.check_output([git, "rev-parse", "--git-common-dir"],
                                         cwd=root, text=True).strip()
        configured = env.get("MELEE_QUICK_CACHE_DIR")
        base = Path(configured) if configured else machine_cache() / "quick-results-v2"
        directory = base / digest(normalized(root / common))[:24]
        directory.mkdir(parents=True, exist_ok=True)
        self.directory = directory
        db = sqlite3.connect(directory / "results.sqlite3", timeout=15)
        try:
            db.execute("CREATE TABLE IF NOT EXISTS traces (id TEXT PRIMARY KEY, inputs TEXT NOT NULL)")
            db.execute("CREATE TABLE IF NOT EXISTS passed (key TEXT PRIMARY KEY)")
        finally:
            db.close()
        # Python normalizes line endings when loading these two modules. Git
        # may check them out as either LF or CRLF in otherwise identical trees.
        runner = Path(__file__).read_text(encoding="utf-8")
        tracer = (TRACE / "sitecustomize.py").read_text(encoding="utf-8")
        self.version = digest([platform.platform(), platform.machine(), self.file(ctest), runner, tracer,
                               FIXTURE_INPUTS])
        self.local_inputs = self.untracked(git)

    def untracked(self, git):
        # Include ignored files in the source search roots too: a local file
        # can shadow a compiler include or change a test's existence checks.
        scopes = ((self.root, ("port", "sourceport/game", "tools")),
                  (self.root / "sourceport/extern/melee", ("src", "include")))
        paths = []
        for root, sources in scopes:
            if root != self.root and not (root / ".git").exists():
                continue
            for args in ((), ("--ignored", "--", *sources)):
                data = subprocess.check_output(
                    [git, "ls-files", "-z", "--others", "--exclude-standard", *args], cwd=root)
                paths.extend(root / os.fsdecode(p) for p in data.split(b"\0")
                             if p and b"__pycache__/" not in p)
        if not paths:
            return None
        return digest([normalized(self.root), [(str(path), self.file(path))
                                               for path in sorted(set(paths))]])

    @cache
    def file(self, path):
        try:
            with open(path, "rb") as stream:
                return hashlib.file_digest(stream, "sha256").hexdigest()
        except (FileNotFoundError, IsADirectoryError, NotADirectoryError):
            return "missing"

    @cache
    def directory_entries(self, directory):
        try:
            with os.scandir(directory) as entries:
                return tuple(sorted((entry.name, entry.is_dir(follow_symlinks=False)) for entry in entries
                                    if entry.name not in {".git", "__pycache__"}))
        except (FileNotFoundError, NotADirectoryError):
            return None

    @cache
    def fingerprint(self, path, kind):
        if kind == "file":
            return self.file(path)
        if kind == "stamp":
            try:
                return Path(path).stat().st_mtime_ns
            except FileNotFoundError:
                return None
        if kind == "alias":
            try:
                info = os.lstat(path)
                return info.st_dev, info.st_ino, info.st_mtime_ns, info.st_ctime_ns, info.st_reparse_tag
            except FileNotFoundError:
                return None
        if kind == "dir":
            return digest(self.directory_entries(path))
        if kind == "probe":
            try:
                return Path(path).stat().st_mode
            except (FileNotFoundError, NotADirectoryError):
                return None
        directory = Path(path)
        return digest(sorted((file.relative_to(directory).as_posix(), self.file(normalized(file)))
                       for parent, dirs, files in os.walk(directory)
                       for file in (Path(parent) / name for name in sorted(files))
                       if "__pycache__" not in file.parts
                       and (kind == "tree" or file.suffix.lower() in {".h", ".hh", ".hpp", ".inl", ".inc"})))

    def listing(self, build, config):
        args = [self.ctest, "--test-dir", str(build), "--show-only=json-v1", "-L", "^quick$"]
        if config:
            args += ["-C", config]
        result = subprocess.check_output(args, cwd=build, env=self.env)
        return json.loads(result)["tests"]

    def registration(self, folder, build, test):
        command = test.get("command", [])
        props = {p["name"]: p["value"] for p in test.get("properties", ())}
        if not command or props.keys() - PROPERTIES:
            return None
        cwd = props.get("WORKING_DIRECTORY", str(build))
        source_key, build_key = normalized(self.root), normalized(build)

        def simplify(value):
            result = value.replace("\\", "/")
            # Only normalize strings that contain the worktree or build path.
            # Preserve literal escapes and shell arguments elsewhere.
            for prefix, label in ((build_key, "$build"), (source_key, "$source")):
                result = re.sub(re.escape(prefix.replace("\\", "/")) + r"(?=$|[/\s;\"])", lambda _: label,
                                result, flags=re.IGNORECASE if os.name == "nt" else 0)
            return result if "$build" in result or "$source" in result else value

        def reference(path, kind):
            path = normalized(path)
            for label, base in (("build", build_key), ("source", source_key)):
                if path == base or path.startswith(base + os.sep):
                    return label, path[len(base):].lstrip(os.sep).replace(os.sep, "/"), kind
            return "tool", path, kind

        inputs = {reference(Path(cwd) / command[0], "file")}
        exe_index = 0
        if test["name"] == "tmce_upstream_pin":
            # The pin test reads Git objects, not the checked-out source. Only
            # reuse a result when the build owns the complete object store.
            if (Path(command[0]).stem.lower() != "cmake" or command[1:3] != ["-E", "env"]
                    or len(command) < 7 or not command[3].startswith("TMCE_GIT=")
                    or "--upstream" not in command or "--verify" not in command
                    or any(k.startswith(("GIT_CONFIG", "GIT_OBJECT", "GIT_ALTERNATE")) or
                           k in {"GIT_DIR", "GIT_COMMON_DIR", "GIT_NAMESPACE", "GIT_REPLACE_REF_BASE"}
                           for k in self.env)):
                return None
            upstream = Path(cwd) / command[command.index("--upstream") + 1]
            store = upstream / ".git"
            if (not upstream.resolve().is_relative_to(build.resolve()) or not store.is_dir()
                    or (store / "commondir").exists() or (store / "objects/info/alternates").exists()
                    or (store / "objects/info/http-alternates").exists()
                    or any(p.is_symlink() or getattr(p.lstat(), "st_reparse_tag", 0)
                           for p in (store, *store.rglob("*")))):
                return None
            inputs.add(reference(store, "tree"))
            inputs.add(reference(Path(cwd) / command[3].partition("=")[2], "file"))
            exe_index = 4
        exe = Path(command[exe_index])
        script_index = next((i for i, arg in enumerate(command[exe_index+1:], exe_index+1)
                             if not arg.startswith("-")), None)
        python = exe.stem.lower().startswith("python") and script_index is not None and (
            Path(command[script_index]).suffix == ".py")
        if exe.stem.lower().startswith("python") and not python:
            return None
        script = (self.root / reference(Path(cwd) / command[script_index], "file")[1]) if python else None
        inputs.add(reference(Path(cwd) / exe, "file"))
        for i, arg in enumerate(command[1:], 1):
            if arg.startswith("-"):
                continue
            path = Path(cwd) / arg
            # Only interpret actual paths. Options like 'files' and build
            # directories supplied to audits have their own manifest below.
            if path.is_file():
                inputs.add(reference(path, "file"))
            elif (Path(arg).is_absolute() and path.is_dir() and normalized(path) != build_key
                  and command[i - 1] not in {"--decomp", "--upstream"}):
                label, rel, _ = reference(path, "tree")
                if label == "source" and not (test["name"] == "port_new_stages" and rel == "port/tests/fixtures"):
                    inputs.add((label, rel, "tree"))
        native = [Path(path) for label, path, _ in inputs
                  if label == "build" and Path(path).suffix.lower() in {".exe", ".dll", ".so", ""}]
        if not python or native:
            inputs.update(NATIVE_INPUTS.get(test["name"], ()))
            # Native data passed on the command line was included above.
            for directory in {path.parent for path in native}:
                for name, is_dir in self.directory_entries(build / directory) or ():
                    # Game-side fixture executables link their own game code.
                    # Registrations that load or inspect the product pass it in argv.
                    product = folder == "game" and name.lower() in {"melee_game.dll", "melee_game.so", "libmelee_game.so"}
                    if not product and not is_dir and name.lower().endswith((".dll", ".so", ".dylib")):
                        inputs.add(("build", (directory / name).as_posix(), "file"))
        environment = dict(setting.split("=", 1) for setting in props.get("ENVIRONMENT", ()))
        if archive := environment.get("MU_QUICK_FIXTURE_ARCHIVE"):
            inputs.add(reference(archive, "file"))
        elif script is not None and {"CC", "CXX"} & environment.keys():
            # Legacy generators compile their source fixtures while testing.
            for name in {"CC", "CXX"} & environment.keys():
                inputs.add(reference(shlex.split(environment[name])[0], "file"))
            inputs.add(("source", "port/tests/posix_fixture_compat.h", "file"))
            for declaration in FIXTURE_INPUTS.get(script.relative_to(self.root).as_posix(), ()):
                if declaration.endswith(":headers"):
                    inputs.add(("source", declaration.removesuffix(":headers"), "headers"))
        if test["name"] in {"native_mod_boundary", "port_mod_boundary_build"}:
            inputs.update(("build", name, "file") for name in
                          ("CMakeCache.txt", "build.ninja", ".ninja_deps", "compile_commands.json"))
        if test["name"] == "native_disc_offsets" and "--result" not in command:
            inputs.update(("build", name, "file") for name in ("CMakeCache.txt", "build.ninja"))
            for declaration in FIXTURE_INPUTS["tools/disc_offset_audit.py"]:
                inputs.add(("source", declaration.removesuffix(":headers"), "headers"))
        props = {k: [simplify(x) for x in v] if k == "ENVIRONMENT" else
                 simplify(v) if k == "WORKING_DIRECTORY" else v for k, v in props.items()}
        env = {key: simplify(value) for key, value in self.env.items()
               if key not in {"SSH_CLIENT", "SSH_CONNECTION", "SSH_TTY", "MELEE_BUILD_LOCK", "MELEE_BUILD_JOBS",
                              "MELEE_QUICK_CACHE_DIR"}
               and not (key in {"TMP", "TEMP", "TMPDIR", "PYTHONPYCACHEPREFIX"} and value == self.temp)}
        identity = digest([self.version, self.local_inputs, folder, test["name"],
                           [simplify(arg) for arg in command], props, env])
        token = command_key([str(Path(cwd) / command[script_index]), *command[script_index+1:]]) if python else None
        return identity, inputs, token

    def run(self, folder, build, config, run_ctest, audit=False):
        tests = self.listing(build, config)
        if any(any(p["name"] == "DEPENDS" or p["name"].startswith("FIXTURES_")
                   for p in t.get("properties", ())) for t in tests):
            if audit:
                raise ValueError("CTest fixture ordering requires a full run without input reuse")
            return run_ctest(self.env, None)
        connection = sqlite3.connect(self.directory / "results.sqlite3", timeout=15)
        try:
            return self._run(connection, folder, build, tests, run_ctest, audit)
        finally:
            connection.close()

    def with_freshness(self, test, inputs):
        if test in {"native_mod_boundary", "port_mod_boundary_build"}:
            # Ninja uses object timestamps to validate dependency records; the
            # audit also compares the map timestamp to the executable's.
            return inputs | {(scope, path, "stamp") for scope, path, _ in inputs
                             if scope == "build" and path.endswith((".obj", ".o", ".map", ".exe", ".dll", ".so"))}
        return inputs

    def _run(self, db, folder, build, tests, run_ctest, audit):
        roots = {"build": build, "source": self.root, "python": Path(sys.base_prefix)}

        def resolve(label, path):
            return normalized(roots[label] / path) if label in roots else path

        def key(identity, inputs):
            try:
                return digest([identity, [(label, path, kind, self.fingerprint(resolve(label, path), kind))
                                          for label, path, kind in sorted(inputs)]])
            except OSError:
                # An unavailable input makes this registration live. Other
                # registrations can still use their complete input records.
                return None

        selected = set()
        records = {}
        before = {}
        for test in tests:
            name = test["name"]
            reg = self.registration(folder, build, test)
            if reg is None:
                selected.add(name)
                continue
            identity, declared, token = reg
            row = db.execute("SELECT inputs FROM traces WHERE id = ?", (identity,)).fetchone() if token else None
            observed = {tuple(item) for item in json.loads(row[0])} if row else set()
            if not audit and name not in ALWAYS_RUN and (not token or row):
                fingerprint = key(identity, self.with_freshness(name, declared | observed))
                if fingerprint and db.execute("SELECT 1 FROM passed WHERE key = ?", (fingerprint,)).fetchone():
                    continue
            selected.add(name)
            records[name] = identity, declared, token, observed, bool(row)
            for label, path, kind in declared | observed:
                if kind == "file" and (label, path) not in before:
                    before[label, path] = file_stamp(resolve(label, path))

        with tempfile.TemporaryDirectory(prefix="trace-", dir=self.directory) as directory:
            env = self.env.copy()
            if any(item[2] for item in records.values()):
                env["PYTHONPATH"] = str(TRACE) + (os.pathsep + env["PYTHONPATH"] if env.get("PYTHONPATH") else "")
                env.update(MU_QUICK_TRACE_DIR=directory,
                           MU_QUICK_TRACE_ROOTS=json.dumps([(label, str(path)) for label, path in roots.items()]))
            result = run_ctest(env, None if audit else selected)
            if result is None:
                return None
            unsuccessful = set(result["skipped_names"]) | {name for name, _ in result["failed_names"]}
            audit_failures = []
            expected = len(tests) if audit else len(selected)
            if result["count"] != expected or result["failed"] + result["skipped"] != len(unsuccessful):
                if audit:
                    raise ValueError("CTest did not report a verdict for every registration")
                return run_ctest(self.env, None)
            unchanged = {}

            def stable(label, path, stamp):
                if (label, path) not in unchanged:
                    current = file_stamp(resolve(label, path))
                    unchanged[label, path] = list(current) if current is not None else None
                return unchanged[label, path] == (list(stamp) if stamp is not None else None)

            with db:
                db.execute("BEGIN IMMEDIATE")
                for name, (identity, declared, token, observed, recorded) in records.items():
                    if name in unsuccessful:
                        continue
                    if token:
                        files = list(Path(directory).glob(f"{token}.*.json"))
                        traces = [json.loads(file.read_text(encoding="utf-8")) for file in files]
                        if not any(item["root"] for item in traces):
                            if audit:
                                audit_failures.append((name, "no Python input trace"))
                            continue
                        outputs = {(label, path) for item in traces for label, path in item["outputs"]}
                        inputs = {(label, path, kind) for item in traces for label, path, kind in item["inputs"]
                                  if not any(label == scope and (path == output or path.startswith(output + "/"))
                                             for scope, output in outputs)}
                        if audit:
                            if not recorded:
                                audit_failures.append((name, "no recorded inputs for this registration"))
                            else:
                                for label, path, _ in sorted(inputs - observed - declared):
                                    audit_failures.append((name, f"unrecorded input {label}/{path}"))
                            continue
                        if not all(stable(label, path, stamp) for item in traces
                                   for label, path, stamp in item["stamps"]
                                   if (label, path, "file") in inputs):
                            continue
                        latest = db.execute("SELECT inputs FROM traces WHERE id = ?", (identity,)).fetchone()
                        if latest:
                            observed.update(map(tuple, json.loads(latest[0])))
                        observed |= inputs
                        db.execute("INSERT OR REPLACE INTO traces VALUES (?, ?)",
                                   (identity, json.dumps(sorted(observed))))
                        if not all(item["complete"] for item in traces):
                            continue
                    if (not audit and name not in ALWAYS_RUN
                            and all(stable(label, path, before[label, path])
                                    for label, path, kind in declared | observed
                                    if kind == "file" and (label, path) in before)):
                        fingerprint = key(identity, self.with_freshness(name, declared | observed))
                        if fingerprint:
                            db.execute("INSERT OR IGNORE INTO passed VALUES (?)", (fingerprint,))
        result["cached"] = len(tests) - len(selected)
        result["audit_failures"] = audit_failures
        return result
