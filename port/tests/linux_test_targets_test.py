"""The --test entry point builds the targets registered in CMake before running CTest."""
import sys
from pathlib import Path
import json
import os
from types import SimpleNamespace
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import build_linux
from game_opt_in import GAME_BATCH_ENV
import run_tests

class LinuxTestTargets(unittest.TestCase):
    def test_game_configure_uses_supplied_training_mode_source(self):
        # Without an upstream override, an offline Linux configure tried to fetch Training Mode.
        with TemporaryDirectory() as folder:
            upstream = Path(folder).resolve() / "local training source"
            upstream.mkdir()
            with patch.object(sys, "platform", "linux"), \
                 patch.object(sys, "argv", ["build_linux", "--tmce-dir", str(upstream)]), \
                 patch.object(build_linux.shutil, "which", return_value="found"), \
                 patch.object(build_linux, "run") as run:
                build_linux.main()
        configure = run.call_args_list[0].args
        self.assertEqual(configure[:3], ("cmake", "-S", build_linux.ROOT / "sourceport/game"))
        self.assertIn(f"-DTMCE_UPSTREAM_DIR={upstream}", configure)

    def test_the_build_precedes_ctest(self):
        with patch.object(sys, "platform", "linux"), patch.object(sys, "argv", ["build_linux", "--test", "--host-only"]), \
             patch.dict(os.environ, {GAME_BATCH_ENV: "1"}), \
             patch.object(build_linux.shutil, "which", return_value="found"), patch.object(build_linux, "run") as run:
            build_linux.main()
        build, test = [call.args for call in run.call_args_list[-2:]]
        self.assertEqual(build[:2], ("cmake", "--build"))
        self.assertEqual(build[build.index("--target") + 1], "all")
        self.assertEqual(test[:2], ("ctest", "--test-dir"))
        self.assertEqual(build[2], test[2])

    def test_quick_builds_unbuilt_ninja_executables_including_wrapped_ones(self):
        with TemporaryDirectory() as folder:
            build = Path(folder).resolve()
            (build / "build.ninja").touch()
            (build / "CTestTestfile.cmake").write_text(
                f'add_test("direct" "{build.as_posix()}/port/linux_test")\n'
                f'add_test([=[wrapped]=] "python3" "test.py" "{build.as_posix()}/port/melee_source" '
                f'"{build.as_posix()}/port/data")\n', encoding="utf-8")
            listing = json.dumps({"tests": [{"name": "direct"}, {"name": "wrapped"}]})
            targets = ("port/linux_test: CXX_EXECUTABLE_LINKER__linux_test_Release\n"
                       "port/melee_source: CXX_EXECUTABLE_LINKER__melee_source_Release\n"
                       "port/data: CUSTOM_COMMAND\n")
            success = SimpleNamespace(returncode=0)
            with patch.dict(os.environ, {"MELEE_BUILD_JOBS": "3", "MELEE_BUILD_LOCK": str(build / "build.lock")}), \
                 patch.object(run_tests, "tool", side_effect=lambda name: name), \
                 patch.object(run_tests.subprocess, "check_output", return_value=targets), \
                 patch.object(run_tests.subprocess, "run", side_effect=[SimpleNamespace(stdout=listing), success]) as run:
                self.assertEqual(run_tests.build_programs("host", build, "quick", "Release"), 0)
            self.assertEqual(run.call_args.args[0], [
                "cmake", "--build", str(build), "--config", "Release", "--target",
                "port/linux_test", "port/melee_source", "--", "-j3",
            ])

if __name__ == "__main__":
    unittest.main()
