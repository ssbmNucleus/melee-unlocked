"""Disc-free checks of the agent launcher. The client executable is a fixture file."""

import io
import os
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
import agent_launch


class AgentLaunchTest(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory(prefix="agent launch ", dir=Path.cwd()))).resolve()
        self.run = self.root / "run folder"
        self.exe = self.root / "test client.exe"
        self.disc = self.root / "test disc.iso"
        self.sys_dir = self.root / "test Sys"
        self.exe.touch()
        self.disc.touch()
        self.sys_dir.mkdir()
        # A private machine game lock (tools/game_lock.py), and no wait for other runs' clients.
        self.enterContext(patch.dict(os.environ, {"LOCALAPPDATA": str(self.run / "appdata"),
                                                  "MELEE_GAME_LOCK_DIR": str(self.root / "game locks"),
                                                  "MELEE_GAME_FOREIGN_WAIT": "0"}))
        os.environ.pop(agent_launch.game_lock.HOLDER, None)
        self.player = self.run / "appdata/Nucleus Client"
        self.options = ["--exe", str(self.exe), "--iso", str(self.disc), "--run-dir", str(self.run),
                        "--sys-dir", str(self.sys_dir), "--timeout", "5"]

    def assert_refused(self, message, options=None, extra=()):
        stderr = io.StringIO()
        with patch.object(agent_launch.subprocess, "Popen") as spawn, redirect_stderr(stderr):
            with self.assertRaises(SystemExit) as error:
                agent_launch.main([*(self.options if options is None else options), *extra])
            spawn.assert_not_called()
        self.assertNotEqual(error.exception.code, 0)
        self.assertIn(message, stderr.getvalue())
        self.assertFalse((self.run / "log.txt").exists())

    def test_player_paths(self):
        for flag in ("--user-dir", "--settings-path"):
            for path in (self.player, self.player / "child"):
                with self.subTest(flag=flag, path=path):
                    self.assert_refused("player data folder is forbidden", extra=[flag, str(path)])

    def test_paths_outside_run(self):
        for flag in ("--user-dir", "--settings-path"):
            for path in (str(self.root / "other"), "../other", "."):
                with self.subTest(flag=flag, path=path):
                    self.assert_refused("inside the run folder", extra=[flag, path])

    def test_link_outside_run(self):
        self.run.mkdir()
        alias = self.run / "alias"
        try:
            alias.symlink_to(self.sys_dir, target_is_directory=True)
        except OSError as error:
            self.skipTest(f"directory links are unavailable: {error}")
        self.assert_refused("inside the run folder", extra=["--user-dir", "alias"])
        self.assert_refused("inside the run folder", extra=["--settings-path", "alias/settings.ini"])

    def test_fullscreen_settings(self):
        self.run.mkdir()
        settings = self.run / "custom.ini"
        for setting in ("  fullscreen\t1  \n", "exclusivefullscreen 1\n"):
            with self.subTest(setting=setting):
                settings.write_text(setting + "fullscreen 0\n", encoding="utf-8")
                self.assert_refused("fullscreen 1 is forbidden",
                                    extra=["--settings-path", settings.name, "--", "--load-settings"])

    def test_window_arguments(self):
        for flag in ("--fullscreen", "--settings-window", "--FULLSCREEN=1"):
            with self.subTest(flag=flag):
                self.assert_refused("would show a window", extra=["--", flag])

    def test_missing_disc_or_sys(self):
        for flag, message in (("--iso", "missing disc"), ("--sys-dir", "missing Sys folder")):
            with self.subTest(flag=flag):
                options = self.options.copy()
                options[options.index(flag) + 1] = str(self.root / "missing")
                self.assert_refused(message, options)

    def test_extra_cannot_override_fixed_options(self):
        for flag in ("--iso", "-e", "--log-file", "--volume", "--music", "--music-volume"):
            with self.subTest(flag=flag):
                self.assert_refused("managed by the agent launcher", extra=["--", flag, "1"])
        self.assert_refused("--sys-dir can be supplied only once", extra=["--", "--sys-dir", "other"])
        self.assert_refused("player data folder is forbidden", extra=["--", "--user-dir", str(self.player)])

    def test_command_and_environment(self):
        relative_sys = self.sys_dir.relative_to(Path.cwd())
        with patch.object(agent_launch.subprocess, "Popen") as spawn:
            process = spawn.return_value
            process.poll.return_value = 0
            with agent_launch.launch_agent(self.exe, self.disc, self.run, timeout=5,
                                           extra=["--sys-dir", str(relative_sys), "--settings-path", "prefs/test.ini",
                                                  "--frames", "180", "--script", "script with spaces.txt"],
                                           user_dir="custom user", env={"melee_agent_copy": "0", "TEST_SLOT": "P1"}) as run:
                self.assertIs(run.process, process)
                self.assertEqual(run.log_path, self.run / "port.log")
                self.assertEqual(run.run_dir, self.run)
                self.assertEqual(spawn.call_args.args[0], [
                    str(self.exe), "--iso", str(self.disc), "--sys-dir", str(self.sys_dir),
                    "--user-dir", str(self.run / "custom user"), "--settings-path", str(self.run / "prefs/test.ini"),
                    "--log-file", str(run.log_path), "--hidden", "--no-dialogs", "--volume", "0", "--no-music",
                    "--frames", "180", "--script", "script with spaces.txt",
                ])
                self.assertEqual(spawn.call_args.kwargs["cwd"], self.run)
                self.assertEqual(spawn.call_args.kwargs["env"], {"MELEE_AGENT_COPY": "1", "TEST_SLOT": "P1"})
                if os.name == "nt":
                    self.assertEqual(spawn.call_args.kwargs["creationflags"],
                                     subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS)

    def test_shared_cache_env_injection(self):
        sysgen = self.root / "shared-sysgen"
        shaders = self.root / "shared-shaders"
        with patch.dict(os.environ, {"MELEE_TEST_SYSGEN_CACHE": str(sysgen),
                                     "MELEE_TEST_SHADER_CACHE": str(shaders)}), \
                patch.object(agent_launch.subprocess, "Popen") as spawn:
            spawn.return_value.poll.return_value = 0
            with agent_launch.launch_agent(self.exe, self.disc, self.run, timeout=5,
                                           sys_dir=self.sys_dir, extra=["--frames", "10"]):
                argv = spawn.call_args.args[0]
                self.assertIn("--sysgen-data-dir", argv)
                self.assertEqual(argv[argv.index("--sysgen-data-dir") + 1], str(sysgen))
                self.assertIn("--shader-cache", argv)
                self.assertEqual(argv[argv.index("--shader-cache") + 1], str(shaders))
            with agent_launch.launch_agent(self.exe, self.disc, self.run, timeout=5,
                                           sys_dir=self.sys_dir, extra=["--headless", "--frames", "10"]):
                argv = spawn.call_args.args[0]
                self.assertIn("--sysgen-data-dir", argv)
                self.assertNotIn("--shader-cache", argv)
            with agent_launch.launch_agent(self.exe, self.disc, self.run, timeout=5,
                                           sys_dir=self.sys_dir, extra=["--sysgen-data-dir", "own"],
                                           use_shared_caches=False):
                argv = spawn.call_args.args[0]
                self.assertEqual(argv.count("--sysgen-data-dir"), 1)
                self.assertNotIn("--shader-cache", argv)

    def test_coverage_log_wait_scales_once(self):
        log = self.root / "fixture.log"
        with patch.object(agent_launch, "COVERAGE_TIMEOUT_FACTOR", 3), patch.object(agent_launch, "time") as clock:
            clock.sleep.side_effect = lambda _: log.write_text("ready")
            for elapsed in (2, 3):
                log.unlink(missing_ok=True)
                clock.monotonic.side_effect = [0, elapsed]
                self.assertEqual(agent_launch.wait_for_log_line(log, "ready", 1), elapsed < 3)

    def test_timeout_without_waiting_and_log_helper(self):
        popen = subprocess.Popen

        def spawn_fixture(_command, **kwargs):
            return popen([sys.executable, "-c", "import time; time.sleep(30)"], **kwargs)

        with patch.object(agent_launch.subprocess, "Popen", side_effect=spawn_fixture):
            with agent_launch.launch_agent(self.exe, self.disc, self.run, timeout=0.25, sys_dir=self.sys_dir) as run:
                self.assertFalse(agent_launch.wait_for_log_line(run.log_path, "ready", 0.05))
                run.log_path.write_text("game is ready\n", encoding="utf-8")
                self.assertTrue(agent_launch.wait_for_log_line(run.log_path, "ready", 0.1))
                # Wait on Popen itself to check the deadline works independently of AgentRun.wait().
                self.assertNotEqual(run.process.wait(timeout=5), 0)
                self.assertTrue(run.timed_out)

    def test_clients_hold_the_machine_game_lock(self):
        # One worktree's clients hold the lock until the last of them ends; a second client of the
        # same process nests into it instead of waiting for itself.
        popen = subprocess.Popen
        lock = agent_launch.game_lock

        def spawn_fixture(_command, **kwargs):
            return popen([sys.executable, "-c", "pass"], **kwargs)

        with patch.object(agent_launch.subprocess, "Popen", side_effect=spawn_fixture):
            with agent_launch.launch_agent(self.exe, self.disc, self.run, timeout=5, sys_dir=self.sys_dir) as first:
                self.assertEqual([slot for slot, _ in lock.holders()], [0])
                self.assertEqual(os.environ.get(lock.HOLDER), f"{os.getpid()}:0")
                with agent_launch.launch_agent(self.exe, self.disc, self.root / "second run", timeout=5,
                                               sys_dir=self.sys_dir) as second:
                    second.wait()
                self.assertEqual([slot for slot, _ in lock.holders()], [0])
                first.wait()
                first.wait()   # releases once
            self.assertEqual(lock.holders(), [])
            self.assertNotIn(lock.HOLDER, os.environ)


if __name__ == "__main__":
    unittest.main()
