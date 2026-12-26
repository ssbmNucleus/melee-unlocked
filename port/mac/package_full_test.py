"""Window-free regressions for the full-host packaging provenance gate."""
from pathlib import Path
import hashlib
import json
import os
from types import SimpleNamespace
import tempfile
import unittest
from unittest.mock import patch

import build_full
import package_full


class HostProvenanceTest(unittest.TestCase):
    def test_rejects_missing_or_spike_provenance_before_copying(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / 'VERSION').write_text('test-version\n')
            (root / 'MeleeUnlocked').write_bytes(b'dev-spike-fixture')
            manifest = dict(version='test-version',
                            host_sha256=hashlib.sha256(b'dev-spike-fixture').hexdigest())
            for provenance in [{}, {'build_script': 'port/mac/build.sh',
                                    'host_entry': 'port/mac/main.cpp'},
                               {'build_script': 'port/mac/build_full.py',
                                'host_entry': 'port/mac/main.cpp'}]:
                with self.subTest(provenance=provenance):
                    (root / 'build-manifest.json').write_text(json.dumps(manifest | provenance))
                    with patch.object(package_full, 'ROOT', root), \
                         patch.object(package_full, 'BUILD', root), \
                         patch.object(package_full, 'copy') as copy, \
                         patch('sys.argv', ['package_full.py']):
                        with self.assertRaisesRegex(SystemExit, 'dev spike hosts cannot ship'):
                            package_full.main()
                        copy.assert_not_called()

    def test_full_provenance_still_requires_matching_binary(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / 'VERSION').write_text('test-version\n')
            (root / 'MeleeUnlocked').write_bytes(b'changed-host')
            (root / 'build-manifest.json').write_text(json.dumps(dict(
                version='test-version', build_script='port/mac/build_full.py',
                host_entry='port/app/main.cpp', host_sha256='stale-hash')))
            with patch.object(package_full, 'ROOT', root), \
                 patch.object(package_full, 'BUILD', root), \
                 patch.object(package_full, 'copy') as copy, \
                 patch('sys.argv', ['package_full.py']):
                with self.assertRaisesRegex(SystemExit, 'does not match'):
                    package_full.main()
                copy.assert_not_called()


class BundleInputsTest(unittest.TestCase):
    def package(self, folder, training, sdl3):
        root = folder / "repo"
        output = folder / "build"
        game = folder / "game"
        deps = folder / "deps"
        host = output / "MeleeUnlocked"
        library = game / "melee_game.so"
        inputs = {
            root / "VERSION": b"0.0-fixture\n",
            host: b"fixture host",
            output / "libusb-1.0.dylib": b"fixture usb",
            library: b"fixture game",
            library.with_suffix(".snapexcl"): b"fixture exclusions",
            deps / "sdl2/lib/libSDL2-2.0.0.dylib": b"fixture sdl2",
            deps / "tools/bin/glslangValidator": b"fixture glslang",
            deps / "tools/bin/spirv-cross": b"fixture spirv",
            root / "port/third_party/libusb/COPYING": b"fixture notice",
            root / "tools/package_linux_release.py": b"",
            root / "docs/training-mods.md": b"fixture training documentation",
        }
        if training:
            inputs[game / "TM/drill.dat"] = b"fixture training data"
        if sdl3:
            inputs[deps / "sdl2/lib/libSDL3.dylib"] = b"fixture sdl3"
        for item in ("port/runtime/gx/ui_sources/gd_melee/assets", "port/runtime/gx/ui_sources/vendor/assets",
                     "port/runtime/gx/ui_sources/mockups/assets", "port/runtime/gx/ui_sources/menu_previews/assets"):
            (root / item).mkdir(parents=True)
        for path, contents in inputs.items():
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(contents)
        (output / "build-manifest.json").write_text(json.dumps(dict(
            version="0.0-fixture", host_sha256=hashlib.sha256(host.read_bytes()).hexdigest(),
            build_script="port/mac/build_full.py", host_entry="port/app/main.cpp")))
        with patch.multiple(package_full, ROOT=root, BUILD=output, GAME_LIBRARY=library, GAME_ASSETS=game), \
             patch.object(package_full, "APP", output / "MeleeUnlocked.app"), \
             patch.object(package_full, "build_shader_seed"), \
             patch.object(package_full, "stage_release_sys", return_value=set()), \
             patch.object(package_full.subprocess, "run"), \
             patch("sys.argv", ["package_full.py"]):
            package_full.main()
        return output / "MeleeUnlocked.app/Contents"

    def test_bundle_contains_training_mode_data(self):
        # Without the TM directory the installed game silently falls back to retail Event Match.
        with tempfile.TemporaryDirectory() as temp:
            contents = self.package(Path(temp), training=True, sdl3=False)
            self.assertEqual((contents / "Resources/TM/drill.dat").read_bytes(), b"fixture training data")

    def test_bundle_includes_sdl3_only_when_supplied(self):
        # Homebrew's sdl2-compat cannot load if its sibling SDL3 library is missing.
        for supplied in (False, True):
            with self.subTest(supplied=supplied), tempfile.TemporaryDirectory() as temp:
                frameworks = self.package(Path(temp), training=False, sdl3=supplied) / "Frameworks"
                self.assertEqual((frameworks / "libSDL2-2.0.0.dylib").read_bytes(), b"fixture sdl2")
                sdl3 = frameworks / "libSDL3.dylib"
                if supplied:
                    self.assertEqual(sdl3.read_bytes(), b"fixture sdl3")
                else:
                    self.assertFalse(sdl3.exists())

    def test_shader_seed_uses_native_architecture_if_x86_cannot_execute(self):
        # A Mac without Rosetta still needs seed shaders at every packaged render scale.
        builder = package_full.BUILD / "seed-build"

        def record(args, **_options):
            if args == [builder]:
                raise OSError("Bad CPU type in executable")

        with patch.object(package_full, "platform", SimpleNamespace(machine=lambda: "arm64"), create=True), \
             patch.object(package_full.subprocess, "run", side_effect=record) as run:
            destination = Path("seeds")
            tools = Path("tools")
            package_full.build_shader_seed(destination, tools)
        commands = [call.args[0] for call in run.call_args_list]
        self.assertEqual([cmd[2] for cmd in commands if cmd[0] == "/usr/bin/clang++"], ["x86_64", "arm64"])
        self.assertEqual(commands[1], [builder])
        self.assertEqual({cmd[3] for cmd in commands[3:]}, set("123456"))
        self.assertTrue(all(cmd[0] == builder and cmd[2] == destination and cmd[-1] == tools
                            for cmd in commands[3:]))


class HostBuildInputsTest(unittest.TestCase):
    def test_the_adapter_uses_the_supplied_libusb(self):
        # The vendored libusb sources no longer contain a Mac backend to compile.
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp) / "repo"
            build = root / "build"
            sdl = root.parent / "deps/sdl2"
            usb = root.parent / "deps/libusb"
            for path in (sdl / "include/SDL2/SDL.h", sdl / "lib/libSDL2-2.0.0.dylib",
                         usb / "include/libusb-1.0/libusb.h", usb / "lib/libusb-1.0.0.dylib",
                         root / "port/runtime/host/gc_adapter.cpp", root / "VERSION"):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"fixture")

            def compile_or_link(command, **_options):
                if "-c" in command:
                    Path(command[command.index("-o") + 1]).parent.mkdir(parents=True, exist_ok=True)
                elif command[0] == "/usr/bin/clang++":
                    (build / "MeleeUnlocked").write_bytes(b"linked fixture")

            # The source enumeration and argv assembly are real. Tool execution and the
            # unrelated membership check are replaced so this works on every host.
            cwd = Path.cwd()
            try:
                with patch.multiple(build_full, ROOT=root, SDL=sdl, create=True, LIBUSB=usb), \
                     patch.dict(os.environ), \
                     patch("sys.argv", ["build_full.py", "--host-only"]), \
                     patch.object(build_full, "build_dir", return_value=build), \
                     patch.object(build_full, "BUILD", build), \
                     patch.object(build_full, "read_manifest", return_value={"owners": {}}, create=True), \
                     patch.object(build_full, "check_sources", return_value=[], create=True), \
                     patch.object(build_full, "membership_errors", return_value=[], create=True), \
                     patch.object(build_full, "memory_gate"), \
                     patch.object(build_full, "generate"), \
                     patch.object(build_full.subprocess, "run", side_effect=compile_or_link) as run:
                    build_full.main()
            finally:
                os.chdir(cwd)
            commands = [call.args[0] for call in run.call_args_list]
            adapter = next(cmd for cmd in commands if "-c" in cmd and
                           Path(cmd[cmd.index("-c") + 1]).as_posix() == "port/runtime/host/gc_adapter.cpp")
            self.assertIn("-I" + str(usb / "include/libusb-1.0"), adapter)
            library = build / "libusb-1.0.dylib"
            self.assertEqual(library.read_bytes(), b"fixture")
            self.assertIn(["/usr/bin/install_name_tool", "-id", "@rpath/libusb-1.0.dylib", str(library)], commands)


if __name__ == '__main__':
    unittest.main()
