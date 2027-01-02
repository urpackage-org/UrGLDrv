"""Exercise harness result reporting with synthetic captures and game results."""

import contextlib
import io
import json
import os
import re
import shutil
import signal
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import Mock, patch

try:
    import yaml
except ImportError:
    yaml = None

try:
    import numpy  # noqa: F401
    from PIL import Image
except ImportError:
    if os.environ.get("URGL_REQUIRE_SCRIPT_TESTS") == "1":
        raise
    print("Pillow and NumPy are required for harness tests")
    raise SystemExit(77)

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import ab_deterministic as deterministic
import ab_parity_test as ab
import build_linux_ci_stubs as linux_stubs
import package_release
import parity_soak_and_bench as soak
import upload_release_assets as upload_assets


class ScriptResults(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.out = Path(self.temp.name)
        self.good = self.out / "good.ppm"
        self.black = self.out / "black.ppm"
        self.corrupt = self.out / "corrupt.ppm"
        Image.new("RGB", (16, 16), (20, 40, 60)).save(self.good)
        Image.new("RGB", (16, 16)).save(self.black)
        self.corrupt.write_text("not an image")

    def run_result(self, image_key="ppm", **changes):
        return {"rc": 0, "crashes": [], "gl_errors": [], "timing": {},
                image_key: str(self.good), **changes}

    def invoke(self, main, *args):
        stderr = io.StringIO()
        with patch.object(sys, "argv", ["script", "--out-dir", str(self.out), *args]), \
                patch.object(ab, "compile_shim"), contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(stderr):
            status = main()
        return status, stderr.getvalue()

    def assert_result(self, invocation, message):
        status, stderr = invocation
        if message:
            self.assertNotEqual(status, 0, f"Expected failure for {message!r}, got exit 0")
            self.assertIn(message, stderr)
        else:
            self.assertEqual(status, 0, stderr)

    def test_sandbox_private_writes(self):
        src, sb = self.out / "install", self.out / "sandbox"
        files = ("game.dem", "Demos/game.demo4", "System/game.dem", "System/ab_exec.txt", "System/step_cmd.txt")
        for name in files:
            path = src / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"original")
        ab.prepare_game_sandbox(src, sb)
        self.assertFalse((sb / "game/Demos").is_symlink())
        for name in files:
            path = sb / "game" / name
            self.assertFalse(path.is_symlink())
            path.symlink_to(src / name)
            ab.private_file(path).write_bytes(b"new")
            self.assertEqual((src / name).read_bytes(), b"original")

    def test_adapter_errors(self):
        failures = [
            "exception during Lock", "exception during Unlock", "exception during SetRes rollback",
            "Lock skipped (OpenGL context not ready)", "SwapBuffers skipped (null DC)",
            "ResizeViewport returned 0", "could not restore previous viewport", "null window handle",
            "no usable OpenGL pixel format", "existing pixel format 1 incompatible",
            "viewport has no window", "wglCreateContextAttribsARB is not available",
            "compressed format not supported for texture", "combiner tree exceeds 4 stages",
            "invalid INI boolean for Bloom", "BC7 _E sidecar requires non-empty alpha mask; skipping item",
            "_D sidecar aspect (2x1) differs from original (1x1)",
            "TexturesPBR/ has more than 8192 entries; the rest are ignored",
        ]
        lines = ["UrGLDrv: " + msg for msg in failures]
        for logs in (("\n".join(lines), ""), ("", "\n".join(lines))):
            self.assertEqual(ab.collect_run_errors(*logs, "urgl"), (lines, []))
        normal = ("Warning: UrGLDrv: Init (UT99 v469f, OpenGL 4.3+ Core)\n"
                  "Log: UrGLDrv: GL_VERSION  4.6 (Core Profile) Mesa 26.3.3-arch3.1\n"
                  "UrGLDrv: MakeCurrent recovered\nUrGLDrv: SetRes 1280x720 windowed")
        self.assertEqual(ab.collect_run_errors(normal, "", "urgl"), ([], []))

    @contextlib.contextmanager
    def fake_launch(self, launch):
        system = self.out / "install/System"
        system.mkdir(parents=True, exist_ok=True)
        (self.out / "ut99").mkdir(exist_ok=True)
        for name in ("UT2004", "ut-bin-amd64", "User.ini", "Default.ini"):
            (system / name).touch()
        for name in ("UrGLDrv.so", "ut99/UrGLDrv.so", "shim.so"):
            (self.out / name).touch()
        with patch.object(ab, "DEFAULT_UT2004_DIR", system.parent), \
                patch.object(ab, "DEFAULT_UT99_DIR", system.parent), \
                patch.object(tempfile, "tempdir", str(self.out)), \
                patch.object(subprocess, "Popen", side_effect=launch):
            yield

    def test_renderer_proof(self):
        stock = ("Warning: Initializing OpenGLDrv...\n"
                 "Warning: GL_RENDERER   : AMD Radeon RX 9070 XT\n")
        urgl = "Log: UrGLDrv: GL_VERSION  4.6 (Core Profile) Mesa 26.3.3-arch3.1\n"

        def launch(cmd, stdout, **kwargs):
            if log is not None:
                (self.out / f"{renderer}.log").write_text(log)
            stdout.write(b"harness game exit: 0\n")
            return Mock(**{"wait.return_value": 0})

        for renderer, log, valid in [
            ("urgl", None, False), ("urgl", "", False), ("urgl", stock, False),
            ("urgl", urgl, True), ("stock", urgl, False), ("stock", stock, True),
            ("stock", "GL_RENDERER : AMD\nInitializing OpenGLDrv...", False),
            ("stock", stock + "Log: UrGLDrv: Init", False),
        ]:
            with self.subTest(renderer=renderer, log=log), self.fake_launch(launch):
                result = deterministic.run_gamescope_script(
                    "ut99", renderer, "fast", self.out, self.out / "shim.so", "", [], self.out, "scene")
                self.assertEqual(not ab.run_failures(result), valid)
        self.assertFalse(ab.run_failures(self.run_result()))

    def test_recording_must_match(self):
        def launch(cmd, cwd, stdout, **kwargs):
            directory = Path(cwd) if game == "ut99" else Path(cwd).parent / "Demos"
            (directory / ("other" + ext)).write_bytes(b"unrelated")
            if case == "linked":
                (directory / dest.name).symlink_to(self.good)
            elif case != "missing":
                (directory / dest.name).write_bytes(b"" if case == "empty" else b"recorded")
            (self.out / "stock.log").write_text("Log: Initializing OpenGLDrv...\nLog: GL_RENDERER : AMD\n")
            stdout.write(b"harness game exit: 139\n" if case == "crash" else b"harness game exit: 0\n")
            return Mock(**{"wait.return_value": 0})

        for game, ext in (("ut99", ".dem"), ("ut2004", ".demo4")):
            dest = self.out / ("requested" + ext)
            for case in ("missing", "empty", "linked", "crash", "good"):
                with self.subTest(game=game, case=case), self.fake_launch(launch):
                    dest.unlink(missing_ok=True)
                    result = deterministic.run_gamescope_script(
                        game, "stock", "fast", self.out, self.out / "shim.so", "",
                        [{"exec": "demorec requested\n"}], self.out, "rec", demo_out=dest)
                    self.assertEqual(dest.exists(), case == "good")
                    self.assertEqual(not ab.run_failures(result), case == "good")
                    if dest.exists():
                        self.assertEqual(dest.read_bytes(), b"recorded")

    def test_command_demo_name(self):
        for name, data, valid in [("other.demo4", b"other", False), ("cat5_demo.demo4", b"", False),
                                  ("cat5_demo.demo4", b"demo", True)]:
            demo = self.out / name
            demo.write_bytes(data)
            run = self.run_result(shots=[str(self.good)], demos=[str(demo)])
            failures = soak.suite_failures({"commands": {"commands_and_rmodes": run}})
            self.assertEqual(not failures, valid)

    def test_frame_completion(self):
        def launch(cmd, stdout, **kwargs):
            env = dict(arg.split("=", 1) for arg in cmd if arg.startswith("AB_"))
            if complete and "AB_EXIT_MARKER" in env:
                Path(env["AB_EXIT_MARKER"]).write_text("350\n")
            (self.out / "urgl.log").write_text("Log: UrGLDrv: GL_VERSION  4.6\n")
            stdout.write(b"harness game exit: 130\n")
            return Mock(**{"wait.return_value": 0})

        scene = ab.SceneSpec("bench", "ut2004", "", [], 345, 350)
        for complete in (False, True):
            with self.fake_launch(launch):
                run = ab.run_single(scene, "urgl", "fast", self.out, self.out / "shim.so",
                                    ab.DEFAULT_UT2004_DIR, ab.DEFAULT_UT99_DIR, self.out)
                self.assertEqual(not ab.run_failures(run), complete)
        self.assertTrue(ab.run_failures(self.run_result(rc=-2)))
        self.assertNotEqual(ab.game_exit_status(130, "harness game exit: 0\n"), 0)

    def test_shim_exit_marker(self):
        shim = self.out / "capture.so"
        marker = self.out / "done"
        timing = self.out / "timing.csv"
        with patch.dict(os.environ, TMPDIR=str(self.out)):
            ab.compile_shim(shim)
        code = ("import ctypes, signal, sys\n"
                "signal.signal(signal.SIGINT, signal.SIG_IGN)\n"
                "swap = ctypes.CDLL(sys.argv[1]).SDL_GL_SwapWindow\n"
                "for i in range(4): swap(None)\n")
        subprocess.run([sys.executable, "-c", code, str(shim)], check=True,
                       env={"AB_EXIT_FRAME": "4", "AB_EXIT_MARKER": str(marker), "AB_TIMING_CSV": str(timing)})
        self.assertTrue(marker.is_file())
        self.assertEqual(marker.read_text().strip(), "4")
        self.assertEqual(ab.summarize_timing(timing)["frames"], 3)

    def test_benchmark_needs_timing(self):
        csv = self.out / "timing.csv"
        for last in (0, 346, 350):
            if last:
                csv.write_text("frame,dt_us\n" + "".join(f"{i},1000\n" for i in range(2, last + 1)))
            run = self.run_result(exit_frame=350, frame_complete=True, timing=ab.summarize_timing(csv))
            errors = soak.suite_failures({"bench": {"map": {"stock": run}}})
            self.assertEqual(not errors, last == 350)

    def fake_driver(self, initial, replies):
        def launch(cmd, stdout, **kwargs):
            clock = Mock()
            clock.monotonic.side_effect = iter(range(500))
            game = Mock()
            game.poll.return_value = None
            game.wait.return_value = 0

            def start(args, **kwargs):
                self.driver_args = args
                preload = args[1].split("=", 1)[1]
                self.assertTrue((Path(kwargs["cwd"]) / preload).is_file())
                log = Path(next(arg[5:] for arg in args if arg.startswith("-log=")))
                self.assertTrue(log.is_absolute())
                log.write_text(initial)
                self.driver_log = log
                return game

            def key(args, **kwargs):
                if args[1] == "key":
                    with self.driver_log.open("a") as log:
                        log.write(next(replies))
                return Mock(returncode=0)

            driver = Path(cmd[-1])
            stderr = io.StringIO()
            with patch.object(subprocess, "Popen", side_effect=start), \
                    patch.object(subprocess, "run", side_effect=key), \
                    patch.object(subprocess, "check_output", return_value=""), \
                    patch.dict(sys.modules, time=clock), contextlib.redirect_stderr(stderr), \
                    self.assertRaises(SystemExit) as exit:
                exec(compile(driver.read_text(), str(driver), "exec"), {})
            stdout.write(stderr.getvalue().encode())
            stdout.write(f"harness game exit: {exit.exception.code}\n".encode())
            return Mock(**{"wait.return_value": 0})
        return self.fake_launch(launch)

    def test_soak_travel(self):
        initial = ("Log: UrGLDrv: GL_VERSION  4.6\nLog: Startup time: 0.5\n"
                   "Log: Bringing Level DM-Rankin.MyLevel up for play (1000)\n")
        marker = "Log: Bringing Level DM-Sulphur.MyLevel up for play (1000)\n"
        steps = [{"exec": "open DM-Sulphur?spectatoronly=1\nflush\n"}]
        for fresh in ("", marker):
            with self.fake_driver(initial + marker, iter([fresh])):
                result = soak.run_interactive_ut2004("soak", "DM-Rankin", "urgl", "fast", self.out,
                                                     self.out / "shim.so", self.out, steps)
                errors = ab.run_failures(result)
                if fresh:
                    self.assertFalse(errors)
                else:
                    self.assertIn("DM-Sulphur", " ".join(errors))
        with patch.object(soak, "run_interactive_ut2004", return_value=self.run_result(
                shots=[], elapsed_s=0, mem={})) as run, contextlib.redirect_stdout(io.StringIO()):
            soak.run_endurance_soak(self.out, self.out, self.out / "shim.so")
            self.assertTrue(any("open DM-Sulphur?" in step["exec"] for step in run.call_args.args[7]))

    def test_capture_dimensions(self):
        smaller = self.out / "small.ppm"
        Image.new("RGB", (15, 16), "white").save(smaller)
        with self.assertRaisesRegex(ValueError, "size"):
            ab.compare_images(self.good, smaller, self.out, "scene")

    def test_setres_dimensions(self):
        demo = self.out / "cat5_demo.demo4"
        demo.write_bytes(b"demo")
        shot = self.out / "shot.png"
        resized = self.out / "resized.png"
        Image.new("RGB", (1280, 720), "blue").save(shot)
        Image.new("RGB", (1024, 768), "blue").save(resized)
        for last in (shot, resized):
            run = self.run_result(shots=[str(shot)] * 7 + [str(last)], expected_shots=8, demos=[str(demo)])
            errors = soak.suite_failures({"commands": {"commands_and_rmodes": run}})
            if last == shot:
                self.assertIn("1024x768", " ".join(errors))
            else:
                self.assertFalse(errors)

    def test_demo_playback_order(self):
        attempt = "Warning: Attempting to play demo ab_scene.dem\n"
        for game, name, ext, startup, end in [
            ("ut99", "DM-Deck16][", ".dem", "Entering main loop.", ""),
            ("ut2004", "DM-Rankin", ".demo4", "Startup time:", "Log: Spawning new actor for Viewport SDLViewport0\n"),
        ]:
            level = f"Log: Bringing Level {name}.MyLevel up for play (1000)\n"
            initial = (startup + "\nDemo playback failed: earlier attempt\n"
                       + attempt + level + end)
            (self.out / ("ab_scene" + ext)).write_bytes(b"demo")
            failed = "Log: Demo playback failed: loop ended\n"
            for reply, valid in [("", False), (level + attempt + end, False),
                                 (attempt + level + failed, False),
                                 (attempt + level + end + failed, False),
                                 (attempt + level + end + "Failed; returning to Entry\n", False),
                                 (attempt + level + end + "Closing down demo driver.\n", False),
                                 (attempt + "Bringing Level Entry.MyLevel up for play\n" + end, False),
                                 (attempt + level, not end), (attempt + level + end, True)]:
                with self.subTest(game=game, reply=reply), self.fake_driver(initial, iter([reply, ""] * 2)):
                    result = deterministic.run_demo_pair("scene", game, name + "?numbots=0", "", "",
                                                         self.out, self.out / "shim.so", self.out, self.out)
                    self.assertEqual(result["stock"]["rc"] == 0, valid)
                    self.assertEqual(result["urgl"]["rc"] == 0, valid)
                    actions = json.loads((self.out / "scene/urgl_actions.json").read_text())
                    self.assertEqual(actions[0]["exec"], "demoplay ab_scene\n")

    def test_demo_failure_during_shot(self):
        ready = ("Attempting to play demo ab_scene.demo4\n"
                 "Bringing Level DM-Rankin.MyLevel up for play\n"
                 "Spawning new actor for Viewport SDLViewport0\n")
        (self.out / "ab_scene.demo4").write_bytes(b"demo")
        with self.fake_driver("Startup time:\n", iter([ready, "Demo playback failed: stopped\n"] * 2)):
            result = deterministic.run_demo_pair("scene", "ut2004", "DM-Rankin", "", "",
                                                 self.out, self.out / "shim.so", self.out, self.out)
            for driver in ("stock", "urgl"):
                self.assertNotEqual(result[driver]["rc"], 0)

    def test_wait_log_ignores_old_text(self):
        with self.fake_driver("Startup time:\nalready here\n", iter([""])):
            result = deterministic.run_gamescope_script(
                "ut2004", "urgl", "fast", self.out, self.out / "shim.so", "",
                [{"key": "F7", "wait_log": "already here"}], self.out, "scene")
            self.assertNotEqual(result["rc"], 0)

    def test_driver_paths(self):
        out = Path(os.path.relpath(self.out)) / "results: with 'quotes' \"and\" \\slashes"
        out.mkdir()
        shim = out / "copy.so"
        shim.write_bytes(b"shim")
        initial = "Log: UrGLDrv: GL_VERSION  4.6\nStartup time:\n"

        def check_shim(args, cwd):
            preload = next(arg.split("=", 1)[1] for arg in args if arg.startswith("LD_PRELOAD="))
            self.assertNotRegex(preload, r"[:\s]")
            self.assertEqual((Path(cwd) / preload).read_bytes(), b"shim")

        def launch(args, cwd, stdout, **kwargs):
            check_shim(args, cwd)
            self.assertIn(f"-log={out.resolve() / 'urgl.log'}", args)
            return Mock(**{"wait.return_value": 0})

        for kind in ("det", "soak", "fixed"):
            with self.subTest(kind=kind):
                if kind == "fixed":
                    with self.fake_launch(launch):
                        ab.run_single(ab.UT2004_SCENES[0], "urgl", "fast", self.out, shim,
                                      ab.DEFAULT_UT2004_DIR, ab.DEFAULT_UT99_DIR, out)
                    continue
                with self.fake_driver(initial, iter([])):
                    if kind == "det":
                        run = deterministic.run_gamescope_script("ut2004", "urgl", "fast", self.out,
                                                                  shim, "", [], out, "det")
                    else:
                        run = soak.run_interactive_ut2004("soak", "DM-Rankin", "urgl", "fast",
                                                          self.out, shim, out, [])
                    self.assertFalse(ab.run_failures(run))
                    self.assertEqual(self.driver_log.parent, out.resolve())
                    self.assertNotRegex(self.driver_args[1], r"[:\s]")

    def test_group_cleanup(self):
        real_popen = subprocess.Popen
        wrapper = """
import os, signal, sys, time
if os.fork() == 0:
    signal.signal(signal.SIGTERM, signal.SIG_IGN)
    print(os.getpid(), flush=True)
    time.sleep(10)
else:
    time.sleep(10)
"""
        def launch(cmd, cwd, **kwargs):
            self.sandbox = Path(cwd).parents[1]
            self.assertTrue(kwargs.get("start_new_session"))
            self.wrapper = real_popen([sys.executable, "-c", wrapper], start_new_session=True,
                                      cwd=cwd, stdout=subprocess.PIPE, text=True)
            self.descendant = int(self.wrapper.stdout.readline())
            self.wrapper.stdout.close()
            return self.wrapper

        wait = ab.wait_for_game

        def interrupt(proc, timeout, *args, **kwargs):
            if interrupted:
                original_wait = proc.wait

                def first_wait(**kwargs):
                    proc.wait = original_wait
                    os.kill(os.getpid(), signal.SIGTERM)

                proc.wait = first_wait
            return wait(proc, 0.02, 0.05)

        for interrupted in (False, True):
            with self.subTest(interrupted=interrupted), self.fake_launch(launch), \
                    patch.object(ab, "wait_for_game", side_effect=interrupt):
                previous = signal.signal(signal.SIGTERM, signal.SIG_IGN)
                try:
                    args = (ab.UT2004_SCENES[0], "urgl", "fast", self.out, self.out / "shim.so",
                            ab.DEFAULT_UT2004_DIR, ab.DEFAULT_UT99_DIR, self.out)
                    if interrupted:
                        with self.assertRaises(SystemExit):
                            ab.run_single(*args)
                    else:
                        self.assertEqual(ab.run_single(*args)["rc"], 124)
                    self.assertFalse(self.sandbox.exists())
                    self.assertIsNotNone(self.wrapper.returncode)
                    self.assertFalse(Path(f"/proc/{self.descendant}").exists())
                finally:
                    signal.signal(signal.SIGTERM, previous)
                    if hasattr(self, "wrapper"):
                        with contextlib.suppress(ProcessLookupError):
                            os.killpg(self.wrapper.pid, signal.SIGKILL)
                        self.wrapper.wait()

    def test_interrupted_launch(self):
        child = Mock(pid=None, returncode=None)
        child.wait.side_effect = [subprocess.TimeoutExpired("wrapper", 0), 0]

        def launch(*args, **kwargs):
            os.kill(os.getpid(), signal.SIGTERM)
            return child

        with self.fake_launch(launch), self.assertRaises(SystemExit):
            ab.run_single(ab.UT2004_SCENES[0], "urgl", "fast", self.out, self.out / "shim.so",
                          ab.DEFAULT_UT2004_DIR, ab.DEFAULT_UT99_DIR, self.out)
        child.terminate.assert_called_once()
        self.assertEqual(child.wait.call_count, 2)

    def test_command_recording_freshness(self):
        prepare = ab.prepare_game_sandbox

        def stale_demo(src, sb):
            prepare(src, sb)
            (sb / "game/Demos/cat5_demo.demo4").write_bytes(b"old")

        def launch(cmd, cwd, stdout, **kwargs):
            demos = Path(cwd).parent / "Demos"
            (demos / "other.demo4").write_bytes(b"other")
            if fresh:
                (demos / "cat5_demo.demo4").write_bytes(b"new")
            (self.out / "commands.log").write_text("Log: UrGLDrv: GL_VERSION  4.6\n")
            stdout.write(b"harness game exit: 0\n")
            return Mock(**{"wait.return_value": 0})

        with self.fake_launch(launch), patch.object(ab, "prepare_game_sandbox", side_effect=stale_demo):
            for fresh in (True, False):
                run = soak.run_interactive_ut2004("commands", "", "urgl", "fast", self.out,
                                                  self.out / "shim.so", self.out,
                                                  [{"exec": "demorec cat5_demo\n"}], keep_demos=True)
                self.assertEqual(bool(run["demos"]), fresh)

    def test_deterministic_results(self):
        good = self.run_result("img")
        case = {"scene": "ut2004_DM-Rankin", "stock": good, "urgl": good, "diff": None}
        for changes, message in [({"error": "demo recording failed"}, "demo recording failed"),
                                 ({"stock": {**good, "crashes": ["Critical: test"]}}, "stock"),
                                 ({"urgl": {**good, "img": None}}, "missing screenshot"),
                                 ({}, "comparison missing")]:
            with self.subTest(message=message), patch.object(deterministic, "run_demo_pair",
                                                              return_value={**case, **changes}):
                self.assert_result(self.invoke(deterministic.main, "--filter", "ut2004_DM-Rankin"), message)

    def test_unmatched_filter(self):
        for main in (deterministic.main, ab.main):
            with self.subTest(main=main.__module__):
                self.assert_result(self.invoke(main, "--filter", "no-match"), "No scenes matched filter")

    def test_ab_urgl_only_results(self):
        for changes, message in [({"rc": 139}, "exit code 139"),
                                 ({"gl_errors": ["GL error"]}, "GL error"),
                                 ({"crashes": ["Critical: test"]}, "Critical: test"),
                                 ({"ppm": None}, "missing screenshot"),
                                 ({"ppm": str(self.black)}, "black screenshot"),
                                 ({"ppm": str(self.corrupt)}, "unreadable screenshot"),
                                 ({"rc": 130}, "exit code 130")]:
            with self.subTest(message=message), patch.object(ab, "run_single",
                                                              return_value=self.run_result(**changes)):
                self.assert_result(self.invoke(ab.main, "--filter", "ut2004_DM-Rankin", "--urgl-only"), message)

    def test_low_similarity_still_succeeds(self):
        (self.out / "ut2004_DM-Rankin").mkdir()
        different = self.out / "different.ppm"
        Image.new("RGB", (16, 16), (255, 255, 255)).save(different)
        with patch.object(ab, "run_single",
                          side_effect=[self.run_result(), self.run_result(ppm=str(different))]):
            self.assert_result(self.invoke(ab.main, "--filter", "ut2004_DM-Rankin"), "")

    def test_child_failure_survives_wrapper_success(self):
        child = subprocess.run(ab.record_game_exit(["sh", "-c", "exit 139"]),
                               capture_output=True, text=True, check=False)
        self.assertEqual(child.returncode, 139)
        self.assertEqual(ab.game_exit_status(0, child.stdout), 139)
        self.assertEqual(ab.game_exit_status(124, "harness game exit: 0\n"), 124)
        self.assertNotEqual(ab.game_exit_status(0, ""), 0)

    def test_timeout_fails_even_if_shutdown_is_clean(self):
        child = Mock(returncode=None)
        child.wait.side_effect = [subprocess.TimeoutExpired("game", 5), 0]
        self.assertEqual(ab.wait_for_game(child, 5), 124)
        child.kill.assert_not_called()

    def test_failed_recording_cannot_supply_demo_for_replay(self):
        def record(*args, demo_out, **kwargs):
            demo_out.write_bytes(b"partial recording")
            return self.run_result("img", rc=139)

        with patch.object(deterministic, "run_gamescope_script", side_effect=record) as game:
            result = deterministic.run_demo_pair("scene", "ut2004", "map", "", "", self.out,
                                                 self.out / "shim.so", self.out, self.out)
        self.assertIn("demo recording failed", result["error"])
        game.assert_called_once()
        self.assertFalse((self.out / "ab_scene.demo4").exists())

    def test_soak_bench_and_commands_failures(self):
        for mode, function, result, message in [
            ("bench", "run_benchmarks", {"map": {"stock": self.run_result(rc=124)}}, "map/stock"),
            ("soak", "run_endurance_soak", self.run_result(shots=[]), "missing screenshot"),
            ("commands", "run_commands_and_modes",
             {"aspect": self.run_result(ppm=str(self.black))}, "black screenshot"),
        ]:
            with self.subTest(mode=mode), patch.object(soak, function, return_value=result):
                self.assert_result(self.invoke(soak.main, "--mode", mode), message)

    def run_smoke_check(self, function, *args):
        script = ROOT / "scripts/smoke_test_linux.sh"
        return subprocess.run(
            ["bash", "-c", 'source "$1"; shift; "$@"', "smoke", str(script), function, *args],
            capture_output=True, text=True, check=False,
        )

    def run_smoke_game(self, game):
        """Run a stand-in game. The fake wrappers exit with 0 like gamescope does."""
        tools = self.out / "bin"
        tools.mkdir()
        for tool in ("gamescope", "bwrap"):
            path = tools / tool
            path.write_text('#!/bin/sh\nwhile [ "$1" != -- ]; do shift; done\nshift\n"$@"\nexit 0\n')
            path.chmod(0o755)
        (self.out / "game/System").mkdir(parents=True)
        self.frame = self.out / "frame.ppm"
        self.log = self.out / "engine.log"
        with patch.dict(os.environ, PATH=f"{tools}:{os.environ['PATH']}", URGL_SMOKE_TIMEOUT="2"):
            return self.run_smoke_check("run_sandboxed_game", str(self.out), str(self.out), str(self.frame),
                                        str(self.log), str(self.out / "run.log"), "sh", "-c", game,
                                        "game", str(self.frame), str(self.log))

    def test_smoke_rejects_a_preexisting_frame(self):
        previous = b"P6\n1 1\n255\nabc"
        path = self.out / "frame.ppm"
        path.write_bytes(previous)
        result = self.run_smoke_game("exit 0")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("existing screenshot", result.stderr)
        self.assertEqual(path.read_bytes(), previous)

    def test_smoke_accepts_a_log_written_on_exit(self):
        started = time.monotonic()
        result = self.run_smoke_game('trap "echo done > \\"$2\\"; exit 0" INT; '
                                     'printf "P6\\n1 1\\n255\\nabc" > "$1"; while :; do sleep 0.05; done')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertLess(time.monotonic() - started, 2, "Waited for the timeout instead of the frame")
        self.assertEqual(self.log.read_text(), "done\n")

    def test_smoke_rejects_a_missing_or_partial_frame(self):
        result = self.run_smoke_game('printf "P6\\n1 1\\n255\\na" > "$1"; exec sleep 5')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("code 124", result.stderr)

    def test_smoke_log_checks_process_output(self):
        log = self.out / "engine.log"
        log.write_text("UrGLDrv: initialized\n")
        runlog = self.out / "run.log"
        runlog.write_text("UrGLDrv: GL error 1280\n")
        result = self.run_smoke_check("check_log_clean", str(log), str(runlog), "fixture")
        self.assertNotEqual(result.returncode, 0, "Smoke log check ignored a GL error in process output")
        self.assertIn("GL error 1280", result.stderr)

    def test_smoke_rejects_bad_exit_and_capture(self):
        for wrapper, game, expected in [("0", "139", 1), ("0", "", 1),
                                         ("124", "0", 1), ("0", "130", 0)]:
            with self.subTest(wrapper=wrapper, game=game):
                result = self.run_smoke_check("check_smoke_exit", wrapper, game)
                self.assertEqual(result.returncode, expected, result.stderr)
        result = self.run_smoke_check("check_ppm_nonblank", str(self.black))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("screenshot looks blank", result.stderr)


class BuildLinuxCiStubs(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.out = Path(self.temp.name)

    def test_builds_all_six_stubs_with_sonames_and_sdl3_version_node(self):
        if not sys.platform.startswith("linux"):
            self.skipTest("Linux ELF stub test")
        if shutil.which("readelf") is None:
            self.skipTest("readelf not available")
        built = linux_stubs.build_all_stubs(self.out)
        self.assertEqual(len(built), 6)
        expected = {
            ("ut2004", "Core.so"),
            ("ut2004", "Engine.so"),
            ("ut2004", "libSDL3.so.0"),
            ("ut99", "Core.so"),
            ("ut99", "Engine.so"),
            ("ut99", "libSDL3.so.0"),
        }
        self.assertEqual({(p.parent.name, p.name) for p in built}, expected)

        for stub in linux_stubs.STUB_LIBRARIES:
            path = self.out / stub.subdir / stub.soname
            self.assertTrue(path.is_file(), path)
            dyn = subprocess.check_output(["readelf", "-d", str(path)], text=True)
            self.assertIn(f"Library soname: [{stub.soname}]", dyn)
            self.assertNotIn("(NEEDED)", dyn)

            syms = subprocess.check_output(["readelf", "--wide", "--dyn-syms", str(path)], text=True)
            for fn in stub.functions:
                expected_name = f"{fn}@@{stub.version_node}" if stub.version_node else fn
                self.assertRegex(
                    syms,
                    rf"\bFUNC\s+GLOBAL\s+DEFAULT\s+\d+\s+{re.escape(expected_name)}\b",
                )
            for obj in stub.objects:
                self.assertRegex(
                    syms,
                    rf"\b{obj.size}\s+OBJECT\s+GLOBAL\s+DEFAULT\s+\d+\s+{re.escape(obj.name)}\b",
                )
            if stub.soname == "libSDL3.so.0":
                self.assertNotIn("SDL_SavePNG_IO", syms)

    def test_rejects_invalid_stub_definitions(self):
        bad_fn = linux_stubs.StubLibrary("ut2004", "Core.so", functions=("bad;name",))
        with self.assertRaises(ValueError):
            linux_stubs.render_stub_c(bad_fn)
        bad_ver = linux_stubs.StubLibrary(
            "ut2004", "libSDL3.so.0", functions=("SDL_free",), version_node="SDL3 { }"
        )
        with self.assertRaises(ValueError):
            linux_stubs.render_version_script(bad_ver)
        dup = linux_stubs.StubLibrary(
            "ut2004", "Core.so", functions=("GLog",), objects=(linux_stubs.ObjectSymbol("GLog", 8),)
        )
        with self.assertRaises(ValueError):
            linux_stubs.render_stub_c(dup)


class FakeGitHubCLI:
    """In-memory mock of `gh` enforcing GitHub Release asset uniqueness and no `--clobber`."""

    def __init__(
        self,
        *,
        exists: bool = False,
        is_draft: bool = True,
        release_id: int = 4242,
        initial_assets: list[dict] | None = None,
        view_error: tuple[int, str] | None = None,
        view_hook=None,
        list_hook=None,
        get_asset_hook=None,
        fail_upload_on_call: int | None = None,
        leave_starter_on_failed_upload: bool = False,
        fail_patch_predicate=None,
        ambiguous_patch_predicate=None,
        size_override: dict[str, int] | None = None,
        paginate_chunk_size: int | None = None,
    ):
        self.exists = exists
        self.is_draft = is_draft
        self.release_id = release_id
        self.view_error = view_error
        self.view_hook = view_hook
        self.list_hook = list_hook
        self.get_asset_hook = get_asset_hook
        self.fail_upload_on_call = fail_upload_on_call
        self.leave_starter_on_failed_upload = leave_starter_on_failed_upload
        self.fail_patch_predicate = fail_patch_predicate
        self.ambiguous_patch_predicate = ambiguous_patch_predicate
        self.size_override = dict(size_override or {})
        self.paginate_chunk_size = paginate_chunk_size
        self.commands: list[list[str]] = []
        self.view_calls = 0
        self.list_calls = 0
        self.upload_calls = 0
        self.assets: dict[int, dict] = {}
        self.next_id = 100
        for asset in initial_assets or []:
            self.assets[asset["id"]] = dict(asset)
            self.next_id = max(self.next_id, asset["id"] + 1)

    def __call__(self, cmd):
        cmd_list = list(cmd)
        self.commands.append(cmd_list)
        if "--clobber" in cmd_list:
            raise AssertionError(f"Destructive --clobber passed to gh: {cmd_list}")
        if cmd_list[:3] == ["gh", "release", "view"]:
            self.view_calls += 1
            if self.view_hook is not None:
                self.view_hook(self.view_calls, self)
            if self.view_error is not None:
                rc, err = self.view_error
                return upload_assets.CommandResult(rc, "", err)
            if not self.exists:
                return upload_assets.CommandResult(1, "", "release not found\n")
            fields = cmd_list[cmd_list.index("--json") + 1].split(",")
            payload = {}
            if "isDraft" in fields:
                payload["isDraft"] = self.is_draft
            if "databaseId" in fields:
                payload["databaseId"] = self.release_id
            return upload_assets.CommandResult(0, json.dumps(payload), "")

        if cmd_list[:3] == ["gh", "release", "create"]:
            if self.exists:
                return upload_assets.CommandResult(1, "", "release already exists\n")
            repo_idx = cmd_list.index("--repo")
            file_args = cmd_list[4:repo_idx]
            self.exists = True
            self.is_draft = "--draft" in cmd_list
            for file_arg in file_args:
                p = Path(file_arg)
                asset_id = self.next_id
                self.next_id += 1
                self.assets[asset_id] = {
                    "id": asset_id,
                    "name": p.name,
                    "size": p.stat().st_size,
                    "state": "uploaded",
                }
            return upload_assets.CommandResult(0, "https://github.com/example/repo/releases/tag/v1\n", "")

        if cmd_list[:3] == ["gh", "release", "upload"]:
            self.upload_calls += 1
            repo_idx = cmd_list.index("--repo")
            file_args = cmd_list[4:repo_idx]
            if self.fail_upload_on_call is not None and self.upload_calls == self.fail_upload_on_call:
                if self.leave_starter_on_failed_upload and file_args:
                    p = Path(file_args[0])
                    asset_id = self.next_id
                    self.next_id += 1
                    self.assets[asset_id] = {
                        "id": asset_id,
                        "name": p.name,
                        "size": 0,
                        "state": "starter",
                    }
                return upload_assets.CommandResult(1, "", "HTTP 502: Bad Gateway\n")
            for file_arg in file_args:
                p = Path(file_arg)
                if any(a["name"] == p.name for a in self.assets.values()):
                    return upload_assets.CommandResult(1, "", f"HTTP 422: already_exists ({p.name})\n")
                asset_id = self.next_id
                self.next_id += 1
                self.assets[asset_id] = {
                    "id": asset_id,
                    "name": p.name,
                    "size": p.stat().st_size,
                    "state": "uploaded",
                }
            return upload_assets.CommandResult(0, "", "")

        if cmd_list[:2] == ["gh", "api"]:
            if "--paginate" in cmd_list and cmd_list[2].endswith(f"/releases/{self.release_id}/assets"):
                self.list_calls += 1
                if self.list_hook is not None:
                    hook_res = self.list_hook(self.list_calls, self)
                    if hook_res is not None:
                        return hook_res
                rows = []
                for asset in sorted(self.assets.values(), key=lambda a: a["id"]):
                    row = dict(asset)
                    if row["name"] in self.size_override:
                        row["size"] = self.size_override[row["name"]]
                    rows.append(row)
                if self.paginate_chunk_size and rows:
                    chunks = [
                        json.dumps(rows[i:i + self.paginate_chunk_size])
                        for i in range(0, len(rows), self.paginate_chunk_size)
                    ]
                    return upload_assets.CommandResult(0, "".join(chunks), "")
                return upload_assets.CommandResult(0, json.dumps(rows), "")

            if cmd_list[2:4] == ["-X", "PATCH"]:
                asset_id = int(cmd_list[4].rsplit("/", 1)[-1])
                name_field = cmd_list[cmd_list.index("-f") + 1]
                assert name_field.startswith("name=")
                new_name = name_field[len("name="):]
                if self.fail_patch_predicate and self.fail_patch_predicate(asset_id, new_name):
                    return upload_assets.CommandResult(1, "", f"HTTP 500: simulated PATCH failure for {new_name}\n")
                if asset_id not in self.assets:
                    return upload_assets.CommandResult(1, "", f"HTTP 404: asset {asset_id} not found\n")
                for other_id, other in self.assets.items():
                    if other_id != asset_id and other["name"] == new_name:
                        return upload_assets.CommandResult(1, "", f"HTTP 422: already_exists ({new_name})\n")
                self.assets[asset_id]["name"] = new_name
                if self.ambiguous_patch_predicate and self.ambiguous_patch_predicate(asset_id, new_name):
                    return upload_assets.CommandResult(
                        1, "", f"HTTP 502: connection reset after server applied PATCH to {new_name}\n"
                    )
                return upload_assets.CommandResult(0, json.dumps(self.assets[asset_id]), "")

            if cmd_list[2:4] == ["-X", "DELETE"]:
                asset_id = int(cmd_list[4].rsplit("/", 1)[-1])
                if asset_id not in self.assets:
                    return upload_assets.CommandResult(1, "", f"HTTP 404: asset {asset_id} not found\n")
                del self.assets[asset_id]
                return upload_assets.CommandResult(0, "", "")

            if len(cmd_list) == 3 and "/releases/assets/" in cmd_list[2]:
                asset_id = int(cmd_list[2].rsplit("/", 1)[-1])
                if self.get_asset_hook is not None:
                    hook_res = self.get_asset_hook(asset_id, self)
                    if hook_res is not None:
                        return hook_res
                if asset_id not in self.assets:
                    return upload_assets.CommandResult(1, "", f"HTTP 404: asset {asset_id} not found\n")
                return upload_assets.CommandResult(0, json.dumps(self.assets[asset_id]), "")

        raise AssertionError(f"Unexpected gh command in test: {cmd_list}")


class UploadReleaseAssetsTests(unittest.TestCase):
    REPO = "urpackage-org/UrGLDrv"
    TAG = "v0.3.9"
    SHA = "a" * 40

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.dist = Path(self.temp.name) / "dist"
        self.dist.mkdir()

    def write_dist_files(self, mapping: dict[str, bytes]) -> None:
        for name, data in mapping.items():
            (self.dist / name).write_bytes(data)

    def run_cli(self, argv: list[str], runner: FakeGitHubCLI) -> tuple[int, str, str]:
        stdout = io.StringIO()
        stderr = io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            rc = upload_assets.main(argv, runner=runner)
        return rc, stdout.getvalue(), stderr.getvalue()

    def upload_argv(self, *, tag: str = TAG, prerelease: bool = False, run_id: str = "9001", attempt: str = "2"):
        argv = [
            "upload",
            "--repo", self.REPO,
            "--tag", tag,
            "--sha", self.SHA,
            "--title", f"UrGLDrv {tag}",
            "--dist-dir", str(self.dist),
            "--run-id", run_id,
            "--run-attempt", attempt,
        ]
        if prerelease:
            argv.append("--prerelease")
        return argv

    def test_check_draft_states(self):
        # Missing release -> pass
        gh = FakeGitHubCLI(exists=False)
        rc, out, _ = self.run_cli(["check-draft", "--repo", self.REPO, "--tag", self.TAG], gh)
        self.assertEqual(rc, 0, out)
        self.assertIn("does not exist yet", out)

        # Existing draft -> pass
        gh = FakeGitHubCLI(exists=True, is_draft=True)
        rc, out, _ = self.run_cli(["check-draft", "--repo", self.REPO, "--tag", self.TAG], gh)
        self.assertEqual(rc, 0, out)
        self.assertIn("is a draft", out)

        # Published release -> fail with ::error::
        gh = FakeGitHubCLI(exists=True, is_draft=False)
        rc, out, _ = self.run_cli(["check-draft", "--repo", self.REPO, "--tag", self.TAG], gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("::error::", out)
        self.assertIn("already published", out)

        # API/auth error -> fail (must NOT be misclassified as missing release)
        gh = FakeGitHubCLI(view_error=(1, "HTTP 401: Bad credentials\n"))
        rc, out, _ = self.run_cli(["check-draft", "--repo", self.REPO, "--tag", self.TAG], gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("::error::", out)
        self.assertIn("Bad credentials", out)

    def test_upload_fresh_create_and_prerelease_flag(self):
        self.write_dist_files({
            "SHA256SUMS.txt": b"checksums\n",
            "UrGLDrv-v0.3.9-ut99-win64-v469f.zip": b"ut99",
            "UrGLDrv-v0.3.9-ut2004-win64-v3374.zip": b"ut2004",
        })
        for tag, prerelease in (("v0.3.9", False), ("v0.3.9-rc.1", True)):
            with self.subTest(tag=tag, prerelease=prerelease):
                gh = FakeGitHubCLI(exists=False)
                rc, out, _ = self.run_cli(self.upload_argv(tag=tag, prerelease=prerelease), gh)
                self.assertEqual(rc, 0, out)
                create_cmd = [c for c in gh.commands if c[:3] == ["gh", "release", "create"]]
                self.assertEqual(len(create_cmd), 1)
                cmd = create_cmd[0]
                self.assertNotIn("--clobber", cmd)
                self.assertIn("--draft", cmd)
                self.assertIn("--generate-notes", cmd)
                self.assertEqual("--prerelease" in cmd, prerelease)
                repo_idx = cmd.index("--repo")
                uploaded_names = [Path(p).name for p in cmd[4:repo_idx]]
                self.assertEqual(
                    uploaded_names,
                    [
                        "UrGLDrv-v0.3.9-ut2004-win64-v3374.zip",
                        "UrGLDrv-v0.3.9-ut99-win64-v469f.zip",
                        "SHA256SUMS.txt",
                    ],
                )

    def test_upload_draft_update_lifecycle_and_promotion_order(self):
        self.write_dist_files({
            "SHA256SUMS.txt": b"new-checksums-data\n",
            "UrGLDrv-v0.3.9-ut2004-linux-x64-v3374.tar.gz": b"new-linux-bytes",
            "UrGLDrv-v0.3.9-ut2004-win64-v3374.zip": b"new-win64-bytes-longer",
            "UrGLDrv-v0.3.9-ut99-linux-x64-v469f.tar.gz": b"brand-new-asset",
        })
        initial_assets = [
            {"id": 10, "name": "UrGLDrv-v0.3.9-ut2004-linux-x64-v3374.tar.gz", "size": 5, "state": "uploaded"},
            {"id": 11, "name": "UrGLDrv-v0.3.9-ut2004-win64-v3374.zip", "size": 6, "state": "uploaded"},
            {"id": 12, "name": "SHA256SUMS.txt", "size": 7, "state": "uploaded"},
        ]
        gh = FakeGitHubCLI(
            exists=True,
            is_draft=True,
            initial_assets=initial_assets,
            paginate_chunk_size=2,
        )
        rc, out, _ = self.run_cli(self.upload_argv(run_id="777", attempt="3"), gh)
        self.assertEqual(rc, 0, out)

        # Zero --clobber anywhere and every upload used staging-<run_id>-<attempt>-<8hex>-<name>.
        upload_cmds = [c for c in gh.commands if c[:3] == ["gh", "release", "upload"]]
        self.assertEqual(len(upload_cmds), 4)
        nonces = set()
        for cmd in upload_cmds:
            self.assertNotIn("--clobber", cmd)
            staged_name = Path(cmd[4]).name
            m = re.match(r"^staging-777-3-([0-9a-f]{8})-", staged_name)
            self.assertIsNotNone(m, staged_name)
            nonces.add(m.group(1))
            self.assertFalse(staged_name.startswith("."))
        self.assertEqual(len(nonces), 1)
        nonce = next(iter(nonces))

        # Verify phase order and that EVERY mutating PATCH and DELETE is immediately preceded by a draft view.
        view_indices = [i for i, c in enumerate(gh.commands) if c[:3] == ["gh", "release", "view"]]
        upload_indices = [i for i, c in enumerate(gh.commands) if c[:3] == ["gh", "release", "upload"]]
        list_indices = [i for i, c in enumerate(gh.commands) if "--paginate" in c]
        patch_indices = [i for i, c in enumerate(gh.commands) if c[2:4] == ["-X", "PATCH"]]
        delete_indices = [i for i, c in enumerate(gh.commands) if c[2:4] == ["-X", "DELETE"]]

        self.assertEqual(len(list_indices), 3)
        self.assertLess(list_indices[0], view_indices[1])
        self.assertLess(view_indices[1], min(upload_indices))
        self.assertLess(max(upload_indices), list_indices[1])
        self.assertLess(list_indices[1], min(patch_indices))
        self.assertLess(max(patch_indices), list_indices[2])
        self.assertLess(list_indices[2], min(delete_indices))
        for mut_idx in upload_indices + patch_indices + delete_indices:
            self.assertEqual(
                gh.commands[mut_idx - 1][:3],
                ["gh", "release", "view"],
                f"Expected draft check immediately before mutation {gh.commands[mut_idx]}",
            )
        # Every Phase 4 DELETE must also verify live asset name via GET /releases/assets/<id> right beforehand.
        for del_idx in delete_indices:
            self.assertEqual(gh.commands[del_idx - 2][:2], ["gh", "api"])
            self.assertIn("/releases/assets/", gh.commands[del_idx - 2][2])
            self.assertEqual(len(gh.commands[del_idx - 2]), 3)

        # Verify exact PATCH sequence: backup old -> promote new per binary, SHA256SUMS.txt strictly last.
        patch_targets = [
            (int(gh.commands[i][4].rsplit("/", 1)[-1]), gh.commands[i][gh.commands[i].index("-f") + 1][5:])
            for i in patch_indices
        ]
        self.assertEqual(
            [name for _aid, name in patch_targets],
            [
                f"backup-777-3-{nonce}-UrGLDrv-v0.3.9-ut2004-linux-x64-v3374.tar.gz",
                "UrGLDrv-v0.3.9-ut2004-linux-x64-v3374.tar.gz",
                f"backup-777-3-{nonce}-UrGLDrv-v0.3.9-ut2004-win64-v3374.zip",
                "UrGLDrv-v0.3.9-ut2004-win64-v3374.zip",
                "UrGLDrv-v0.3.9-ut99-linux-x64-v469f.tar.gz",
                f"backup-777-3-{nonce}-SHA256SUMS.txt",
                "SHA256SUMS.txt",
            ],
        )
        # Only the 3 backed-up original IDs were deleted.
        deleted_ids = [int(gh.commands[i][4].rsplit("/", 1)[-1]) for i in delete_indices]
        self.assertEqual(deleted_ids, [10, 11, 12])

        # Live assets now match exact new sizes with zero staging/backup leftovers.
        final_by_name = {a["name"]: a for a in gh.assets.values()}
        self.assertEqual(
            {name: a["size"] for name, a in final_by_name.items()},
            {
                "UrGLDrv-v0.3.9-ut2004-linux-x64-v3374.tar.gz": len(b"new-linux-bytes"),
                "UrGLDrv-v0.3.9-ut2004-win64-v3374.zip": len(b"new-win64-bytes-longer"),
                "UrGLDrv-v0.3.9-ut99-linux-x64-v469f.tar.gz": len(b"brand-new-asset"),
                "SHA256SUMS.txt": len(b"new-checksums-data\n"),
            },
        )

    def test_upload_empty_draft_from_release_please(self):
        self.write_dist_files({
            "UrGLDrv-v0.3.9-ut2004-win64-v3374.zip": b"win64-bytes",
            "SHA256SUMS.txt": b"sums\n",
        })
        gh = FakeGitHubCLI(exists=True, is_draft=True, initial_assets=[])
        rc, out, _ = self.run_cli(self.upload_argv(run_id="101", attempt="1"), gh)
        self.assertEqual(rc, 0, out)
        # Zero backup deletions on an initially empty draft; SHA256SUMS.txt promoted last.
        self.assertFalse(any(c[2:4] == ["-X", "DELETE"] for c in gh.commands))
        patch_names = [
            c[c.index("-f") + 1][5:] for c in gh.commands if c[2:4] == ["-X", "PATCH"]
        ]
        self.assertEqual(patch_names, ["UrGLDrv-v0.3.9-ut2004-win64-v3374.zip", "SHA256SUMS.txt"])
        self.assertEqual(
            {a["name"]: a["size"] for a in gh.assets.values()},
            {"UrGLDrv-v0.3.9-ut2004-win64-v3374.zip": len(b"win64-bytes"), "SHA256SUMS.txt": len(b"sums\n")},
        )

    def test_upload_draft_upload_failure_leaves_originals_intact_and_cleans_staging(self):
        self.write_dist_files({
            "UrGLDrv-v0.3.9-a.zip": b"new-a",
            "UrGLDrv-v0.3.9-b.zip": b"new-b",
            "SHA256SUMS.txt": b"new-sums",
        })
        originals = [
            {"id": 1, "name": "UrGLDrv-v0.3.9-a.zip", "size": 100, "state": "uploaded"},
            {"id": 2, "name": "UrGLDrv-v0.3.9-b.zip", "size": 200, "state": "uploaded"},
            {"id": 3, "name": "SHA256SUMS.txt", "size": 300, "state": "uploaded"},
        ]
        gh = FakeGitHubCLI(
            exists=True,
            is_draft=True,
            initial_assets=originals,
            fail_upload_on_call=2,
            leave_starter_on_failed_upload=True,
        )
        rc, out, _ = self.run_cli(self.upload_argv(run_id="555", attempt="1"), gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("::error::", out)
        # No PATCHes attempted; originals 100% untouched; all staging assets (including starter) deleted.
        self.assertFalse(any(c[2:4] == ["-X", "PATCH"] for c in gh.commands))
        self.assertEqual(sorted(gh.assets.values(), key=lambda a: a["id"]), originals)

    def test_upload_draft_size_mismatch_cleans_staging_and_leaves_originals_intact(self):
        self.write_dist_files({
            "UrGLDrv-v0.3.9-a.zip": b"new-a-bytes",
            "SHA256SUMS.txt": b"new-sums",
        })
        originals = [
            {"id": 1, "name": "UrGLDrv-v0.3.9-a.zip", "size": 99, "state": "uploaded"},
            {"id": 2, "name": "SHA256SUMS.txt", "size": 88, "state": "uploaded"},
        ]
        gh = FakeGitHubCLI(
            exists=True,
            is_draft=True,
            initial_assets=originals,
            size_override={"staging-444-1-cafebabe-UrGLDrv-v0.3.9-a.zip": 3},
        )
        with patch.object(upload_assets.uuid, "uuid4", return_value=Mock(hex="cafebabe" + "0" * 24)):
            rc, out, _ = self.run_cli(self.upload_argv(run_id="444", attempt="1"), gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("Size mismatch", out)
        self.assertFalse(any(c[2:4] == ["-X", "PATCH"] for c in gh.commands))
        self.assertEqual(sorted(gh.assets.values(), key=lambda a: a["id"]), originals)

    def test_upload_draft_mid_promotion_failure_rolls_back_cleanly(self):
        self.write_dist_files({
            "UrGLDrv-v0.3.9-a.zip": b"new-a",
            "UrGLDrv-v0.3.9-b.zip": b"new-b",
            "SHA256SUMS.txt": b"new-sums",
        })
        originals = [
            {"id": 1, "name": "UrGLDrv-v0.3.9-a.zip", "size": 100, "state": "uploaded"},
            {"id": 2, "name": "UrGLDrv-v0.3.9-b.zip", "size": 200, "state": "uploaded"},
            {"id": 3, "name": "SHA256SUMS.txt", "size": 300, "state": "uploaded"},
        ]
        cases = [
            (
                "fail_promoting_second_binary",
                lambda aid, name: aid >= 100 and name == "UrGLDrv-v0.3.9-b.zip",
            ),
            (
                "fail_promoting_checksums",
                lambda aid, name: aid >= 100 and name == "SHA256SUMS.txt",
            ),
            (
                "fail_promoting_second_and_rollback_rename_uses_vacated_fallback",
                lambda aid, name: (
                    (aid >= 100 and name == "UrGLDrv-v0.3.9-b.zip")
                    or name.startswith("staging-888-1-")
                ),
            ),
        ]
        for label, predicate in cases:
            with self.subTest(case=label):
                gh = FakeGitHubCLI(
                    exists=True,
                    is_draft=True,
                    initial_assets=originals,
                    fail_patch_predicate=predicate,
                )
                rc, out, _ = self.run_cli(self.upload_argv(run_id="888", attempt="1"), gh)
                self.assertNotEqual(rc, 0)
                self.assertIn("::error::", out)
                # Every original asset ID is restored to its exact original name; zero staging/backup left.
                self.assertEqual(sorted(gh.assets.values(), key=lambda a: a["id"]), originals)
                # Every staging DELETE happens strictly AFTER rollback verification list!
                list_indices = [i for i, c in enumerate(gh.commands) if "--paginate" in c]
                delete_indices = [i for i, c in enumerate(gh.commands) if c[2:4] == ["-X", "DELETE"]]
                self.assertTrue(delete_indices)
                self.assertGreater(min(delete_indices), max(list_indices))
                if label.endswith("vacated_fallback"):
                    patch_names = [
                        c[c.index("-f") + 1][5:] for c in gh.commands if c[2:4] == ["-X", "PATCH"]
                    ]
                    self.assertTrue(
                        any(re.fullmatch(r"vacated-[0-9a-f]{8}-UrGLDrv-v0\.3\.9-a\.zip", n) for n in patch_names),
                        patch_names,
                    )

        # If BOTH staging_name and vacated-{nonce}-{final_name} renames fail, NEVER delete staging asset!
        with self.subTest(case="rollback_vacate_both_renames_fail_no_delete"):
            gh = FakeGitHubCLI(
                exists=True,
                is_draft=True,
                initial_assets=originals,
                fail_patch_predicate=lambda aid, name: (
                    (aid >= 100 and name == "UrGLDrv-v0.3.9-b.zip")
                    or name.startswith(("staging-888-2-", "vacated-"))
                ),
            )
            rc, out, _ = self.run_cli(self.upload_argv(run_id="888", attempt="2"), gh)
            self.assertNotEqual(rc, 0)
            self.assertIn("CRITICAL: ROLLBACK INCOMPLETE", out)
            self.assertFalse(any(c[2:4] == ["-X", "DELETE"] for c in gh.commands))

    def test_upload_rejects_published_release(self):
        self.write_dist_files({"UrGLDrv-v0.3.9-a.zip": b"payload"})
        originals = [{"id": 1, "name": "UrGLDrv-v0.3.9-a.zip", "size": 50, "state": "uploaded"}]
        gh = FakeGitHubCLI(exists=True, is_draft=False, initial_assets=originals)
        rc, out, _ = self.run_cli(self.upload_argv(), gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("::error::", out)
        self.assertIn("already published", out)
        self.assertEqual(len(gh.commands), 1)
        self.assertEqual(gh.commands[0][:3], ["gh", "release", "view"])
        self.assertEqual(sorted(gh.assets.values(), key=lambda a: a["id"]), originals)

    def test_upload_rejects_invalid_inputs_and_empty_dist(self):
        gh = FakeGitHubCLI(exists=False)
        # Empty dist directory
        rc, out, _ = self.run_cli(self.upload_argv(), gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("empty", out)
        self.assertEqual(gh.commands, [])

        # Hidden file rejected
        (self.dist / ".hidden").write_bytes(b"nope")
        rc, out, _ = self.run_cli(self.upload_argv(), gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("Hidden", out)
        (self.dist / ".hidden").unlink()

        self.write_dist_files({"UrGLDrv-v0.3.9-a.zip": b"ok"})
        for bad_tag in ("0.3.9", "v0.3.9..1", "v0.3.9;id"):
            rc, out, _ = self.run_cli(self.upload_argv(tag=bad_tag), gh)
            self.assertNotEqual(rc, 0)
            self.assertIn("Invalid release tag", out)

        bad_sha_argv = self.upload_argv()
        bad_sha_argv[bad_sha_argv.index("--sha") + 1] = "not-a-sha"
        rc, out, _ = self.run_cli(bad_sha_argv, gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("Invalid commit SHA", out)
        self.assertEqual(gh.commands, [])

    def test_upload_rechecks_draft_and_release_id_before_destructive_phases(self):
        """H1: Concurrent publish or databaseId swap aborts uploads, promotion, and backup deletion."""
        self.write_dist_files({
            "UrGLDrv-v0.3.9-a.zip": b"new-a",
            "SHA256SUMS.txt": b"new-sums",
        })
        originals = [
            {"id": 1, "name": "UrGLDrv-v0.3.9-a.zip", "size": 100, "state": "uploaded"},
            {"id": 2, "name": "SHA256SUMS.txt", "size": 200, "state": "uploaded"},
        ]

        # 1) Published right before staging uploads begin (view #2).
        def publish_before_upload(call_num, cli):
            if call_num == 2:
                cli.is_draft = False

        gh = FakeGitHubCLI(exists=True, is_draft=True, initial_assets=originals, view_hook=publish_before_upload)
        rc, out, _ = self.run_cli(self.upload_argv(run_id="601", attempt="1"), gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("no longer a draft", out)
        self.assertFalse(any(c[:3] == ["gh", "release", "upload"] for c in gh.commands))
        self.assertFalse(any(c[2:4] == ["-X", "PATCH"] for c in gh.commands))
        self.assertFalse(any(c[2:4] == ["-X", "DELETE"] for c in gh.commands))

        # 2) Published BETWEEN staging upload #1 and upload #2 (view #3): aborts immediately WITHOUT running staging cleanup!
        def publish_mid_staging(call_num, cli):
            if call_num == 3:
                cli.is_draft = False

        gh = FakeGitHubCLI(exists=True, is_draft=True, initial_assets=originals, view_hook=publish_mid_staging)
        rc, out, _ = self.run_cli(self.upload_argv(run_id="602", attempt="1"), gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("no longer a draft", out)
        self.assertEqual(len([c for c in gh.commands if c[:3] == ["gh", "release", "upload"]]), 1)
        self.assertFalse(any(c[2:4] == ["-X", "PATCH"] for c in gh.commands))
        self.assertFalse(any(c[2:4] == ["-X", "DELETE"] for c in gh.commands))

        # 3) Published after staging uploads, immediately before promotion (view #4): aborts promotion & deletes.
        def publish_before_promotion(call_num, cli):
            if call_num == 4:
                cli.is_draft = False

        gh = FakeGitHubCLI(exists=True, is_draft=True, initial_assets=originals, view_hook=publish_before_promotion)
        rc, out, _ = self.run_cli(self.upload_argv(run_id="602", attempt="2"), gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("no longer a draft", out)
        self.assertFalse(any(c[2:4] == ["-X", "PATCH"] for c in gh.commands))
        self.assertFalse(any(c[2:4] == ["-X", "DELETE"] for c in gh.commands))
        self.assertEqual(gh.assets[1]["name"], "UrGLDrv-v0.3.9-a.zip")
        self.assertEqual(gh.assets[2]["name"], "SHA256SUMS.txt")

        # 4) Published mid-promotion (after 1st backup rename, view #5): aborts immediately with ZERO rollback mutations.
        def publish_mid_promotion(call_num, cli):
            if call_num == 5:
                cli.is_draft = False

        gh = FakeGitHubCLI(exists=True, is_draft=True, initial_assets=originals, view_hook=publish_mid_promotion)
        rc, out, _ = self.run_cli(self.upload_argv(run_id="603", attempt="1"), gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("no longer a draft", out)
        patch_cmds = [c for c in gh.commands if c[2:4] == ["-X", "PATCH"]]
        # Only the 1st PATCH ran before publication; zero subsequent PATCH or DELETE calls!
        self.assertEqual(len(patch_cmds), 1)
        self.assertFalse(any(c[2:4] == ["-X", "DELETE"] for c in gh.commands))

        # 5) Published after all 4 promotion PATCHes, right before backup deletion (view #8): aborts DELETE.
        def publish_before_delete(call_num, cli):
            if call_num == 8:
                cli.is_draft = False

        gh = FakeGitHubCLI(exists=True, is_draft=True, initial_assets=originals, view_hook=publish_before_delete)
        rc, out, _ = self.run_cli(self.upload_argv(run_id="604", attempt="1"), gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("no longer a draft", out)
        self.assertEqual(len([c for c in gh.commands if c[2:4] == ["-X", "PATCH"]]), 4)
        self.assertFalse(any(c[2:4] == ["-X", "DELETE"] for c in gh.commands))

        # 6) Release databaseId changes mid-run (view #4): aborts promotion.
        def swap_id_before_promotion(call_num, cli):
            if call_num == 4:
                cli.release_id = 9999

        gh = FakeGitHubCLI(exists=True, is_draft=True, initial_assets=originals, view_hook=swap_id_before_promotion)
        rc, out, _ = self.run_cli(self.upload_argv(run_id="605", attempt="1"), gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("databaseId changed", out)
        self.assertFalse(any(c[2:4] == ["-X", "PATCH"] for c in gh.commands))
        self.assertFalse(any(c[2:4] == ["-X", "DELETE"] for c in gh.commands))

        # 7) Publication during rollback (right after promotion error, before rollback's first PATCH):
        #    aborts immediately without issuing ANY rollback PATCH or DELETE.
        def publish_during_rollback(call_num, cli):
            # Views: #1 initial, #2 upload 1, #3 upload 2, #4 backup a.zip, #5 promote a.zip,
            # #6 backup sums (PATCH fails), #7 first rollback draft check -> published!
            if call_num == 7:
                cli.is_draft = False

        gh = FakeGitHubCLI(
            exists=True,
            is_draft=True,
            initial_assets=originals,
            fail_patch_predicate=lambda aid, name: aid == 2 and name.startswith("backup-606-1-"),
            view_hook=publish_during_rollback,
        )
        rc, out, _ = self.run_cli(self.upload_argv(run_id="606", attempt="1"), gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("Aborting rollback without further mutations", out)
        self.assertIn("no longer a draft", out)
        # Only the 3 forward PATCHes ran (backup a, promote a, failed backup sums); zero rollback PATCH/DELETE!
        self.assertEqual(len([c for c in gh.commands if c[2:4] == ["-X", "PATCH"]]), 3)
        self.assertFalse(any(c[2:4] == ["-X", "DELETE"] for c in gh.commands))

    def test_upload_rollback_reconciles_ambiguous_backup_and_promotion_patches(self):
        """M1 + M2: Server-applied PATCHes that return network errors still roll back cleanly."""
        self.write_dist_files({
            "UrGLDrv-v0.3.9-a.zip": b"new-a",
            "UrGLDrv-v0.3.9-b.zip": b"new-b",
            "SHA256SUMS.txt": b"new-sums",
        })
        originals = [
            {"id": 1, "name": "UrGLDrv-v0.3.9-a.zip", "size": 100, "state": "uploaded"},
            {"id": 2, "name": "UrGLDrv-v0.3.9-b.zip", "size": 200, "state": "uploaded"},
            {"id": 3, "name": "SHA256SUMS.txt", "size": 300, "state": "uploaded"},
        ]

        # M1: Backup PATCH for file 2 succeeds server-side, then raises network error.
        with self.subTest(case="M1_ambiguous_backup_patch"):
            gh = FakeGitHubCLI(
                exists=True,
                is_draft=True,
                initial_assets=originals,
                ambiguous_patch_predicate=lambda aid, name: aid == 2 and name.startswith("backup-701-1-"),
            )
            rc, out, _ = self.run_cli(self.upload_argv(run_id="701", attempt="1"), gh)
            self.assertNotEqual(rc, 0)
            self.assertIn("::error::", out)
            self.assertIn("verified all original assets restored", out)
            self.assertEqual(sorted(gh.assets.values(), key=lambda a: a["id"]), originals)

        # M2: Promotion PATCH for file 2 succeeds server-side, then raises network error.
        with self.subTest(case="M2_ambiguous_promotion_patch"):
            gh = FakeGitHubCLI(
                exists=True,
                is_draft=True,
                initial_assets=originals,
                ambiguous_patch_predicate=lambda aid, name: aid >= 100 and name == "UrGLDrv-v0.3.9-b.zip",
            )
            rc, out, _ = self.run_cli(self.upload_argv(run_id="702", attempt="1"), gh)
            self.assertNotEqual(rc, 0)
            self.assertIn("::error::", out)
            self.assertIn("verified all original assets restored", out)
            self.assertEqual(sorted(gh.assets.values(), key=lambda a: a["id"]), originals)

        # Verification failure during rollback emits loud CRITICAL error, never claims success,
        # and does NOT delete staging assets while originals remain unrestored.
        with self.subTest(case="M1_M2_incomplete_rollback_emits_critical_error"):
            gh = FakeGitHubCLI(
                exists=True,
                is_draft=True,
                initial_assets=originals,
                ambiguous_patch_predicate=lambda aid, name: aid >= 100 and name == "UrGLDrv-v0.3.9-b.zip",
                fail_patch_predicate=lambda aid, name: aid == 2 and name == "UrGLDrv-v0.3.9-b.zip",
            )
            rc, out, _ = self.run_cli(self.upload_argv(run_id="703", attempt="1"), gh)
            self.assertNotEqual(rc, 0)
            self.assertIn("CRITICAL: ROLLBACK INCOMPLETE", out)
            self.assertNotIn("verified all original assets restored", out)
            self.assertFalse(any(c[2:4] == ["-X", "DELETE"] for c in gh.commands))

        # Failed live-state reconciliation fetch during rollback (both attempts fail) does NOT delete
        # staging assets and emits CRITICAL: ROLLBACK INCOMPLETE.
        with self.subTest(case="rollback_failed_live_fetch_preserves_staging"):
            def fail_rollback_list(call_num, _cli):
                # #1 snapshot, #2 verify staging, #3 & #4 rollback live fetch retries -> fail both!
                if call_num >= 3:
                    return upload_assets.CommandResult(1, "", "HTTP 503: Service Unavailable\n")
                return None

            gh = FakeGitHubCLI(
                exists=True,
                is_draft=True,
                initial_assets=originals,
                fail_patch_predicate=lambda aid, name: aid >= 100 and name == "UrGLDrv-v0.3.9-b.zip",
                list_hook=fail_rollback_list,
            )
            rc, out, _ = self.run_cli(self.upload_argv(run_id="704", attempt="1"), gh)
            self.assertNotEqual(rc, 0)
            self.assertIn("CRITICAL: ROLLBACK INCOMPLETE", out)
            self.assertNotIn("verified all original assets restored", out)
            self.assertEqual(gh.list_calls, 4)
            self.assertFalse(any(c[2:4] == ["-X", "DELETE"] for c in gh.commands))

        # Transient single failure on rollback live-state fetch recovers on the 1 retry.
        with self.subTest(case="rollback_live_fetch_retry_recovers"):
            def fail_first_rollback_list(call_num, _cli):
                if call_num == 3:
                    return upload_assets.CommandResult(1, "", "HTTP 503: transient\n")
                return None

            gh = FakeGitHubCLI(
                exists=True,
                is_draft=True,
                initial_assets=originals,
                fail_patch_predicate=lambda aid, name: aid >= 100 and name == "UrGLDrv-v0.3.9-b.zip",
                list_hook=fail_first_rollback_list,
            )
            rc, out, _ = self.run_cli(self.upload_argv(run_id="705", attempt="1"), gh)
            self.assertNotEqual(rc, 0)
            self.assertIn("verified all original assets restored", out)
            self.assertEqual(sorted(gh.assets.values(), key=lambda a: a["id"]), originals)

    def test_upload_preserves_preexisting_colliding_staging_asset(self):
        """M3: Owned staging tracking by ID never deletes pre-existing colliding staging assets."""
        self.write_dist_files({
            "UrGLDrv-v0.3.9-a.zip": b"new-a",
            "UrGLDrv-v0.3.9-b.zip": b"new-b",
            "SHA256SUMS.txt": b"new-sums",
        })
        preexisting = [
            {"id": 1, "name": "UrGLDrv-v0.3.9-a.zip", "size": 100, "state": "uploaded"},
            {"id": 2, "name": "UrGLDrv-v0.3.9-b.zip", "size": 200, "state": "uploaded"},
            {"id": 3, "name": "SHA256SUMS.txt", "size": 300, "state": "uploaded"},
            {"id": 50, "name": "staging-909-1-deadbeef-UrGLDrv-v0.3.9-b.zip", "size": 42, "state": "uploaded"},
            {"id": 51, "name": "staging-909-1-deadbeef-unrelated.zip", "size": 43, "state": "uploaded"},
        ]
        gh = FakeGitHubCLI(exists=True, is_draft=True, initial_assets=preexisting)
        with patch.object(upload_assets.uuid, "uuid4", return_value=Mock(hex="deadbeef" + "0" * 24)):
            rc, out, _ = self.run_cli(self.upload_argv(run_id="909", attempt="1"), gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("::error::", out)
        # File 1 uploaded a new owned asset (id=100) which was deleted; pre-existing id=50 and id=51 remain untouched.
        deleted_ids = [
            int(c[4].rsplit("/", 1)[-1]) for c in gh.commands if c[2:4] == ["-X", "DELETE"]
        ]
        self.assertEqual(deleted_ids, [100])
        self.assertEqual(sorted(gh.assets.values(), key=lambda a: a["id"]), preexisting)

    def test_upload_phase4_aborts_without_deleting_backups_if_promoted_asset_missing_or_mismatched(self):
        """Phase 4 verifies every promoted asset live before queueing or executing ANY backup DELETE."""
        self.write_dist_files({
            "UrGLDrv-v0.3.9-a.zip": b"new-a-bytes",
            "SHA256SUMS.txt": b"new-sums",
        })
        originals = [
            {"id": 1, "name": "UrGLDrv-v0.3.9-a.zip", "size": 100, "state": "uploaded"},
            {"id": 2, "name": "SHA256SUMS.txt", "size": 200, "state": "uploaded"},
        ]

        # Subtest 1: Promoted asset vanishes before Phase 4 verification.
        with self.subTest(case="missing_promoted_asset"):
            def drop_promoted_on_phase4(call_num, cli):
                if call_num == 3:
                    # Drop the newly promoted a.zip asset (id 100) from the live response.
                    cli.assets.pop(100, None)
                return None

            gh = FakeGitHubCLI(
                exists=True,
                is_draft=True,
                initial_assets=originals,
                list_hook=drop_promoted_on_phase4,
            )
            rc, out, _ = self.run_cli(self.upload_argv(run_id="951", attempt="1"), gh)
            self.assertNotEqual(rc, 0)
            self.assertIn("refusing to delete backups", out)
            self.assertFalse(any(c[2:4] == ["-X", "DELETE"] for c in gh.commands))
            # Both backup assets (id 1 and id 2) are still intact on the release!
            self.assertIn(1, gh.assets)
            self.assertIn(2, gh.assets)

        # Subtest 2: Promoted asset size mismatches expected size in Phase 4.
        with self.subTest(case="size_mismatched_promoted_asset"):
            def corrupt_size_on_phase4(call_num, cli):
                if call_num == 3:
                    cli.assets[100]["size"] = 1
                return None

            gh = FakeGitHubCLI(
                exists=True,
                is_draft=True,
                initial_assets=originals,
                list_hook=corrupt_size_on_phase4,
            )
            rc, out, _ = self.run_cli(self.upload_argv(run_id="952", attempt="1"), gh)
            self.assertNotEqual(rc, 0)
            self.assertIn("size mismatch", out)
            self.assertIn("refusing to delete backups", out)
            self.assertFalse(any(c[2:4] == ["-X", "DELETE"] for c in gh.commands))
            self.assertIn(1, gh.assets)
            self.assertIn(2, gh.assets)

        # Subtest 3: Missing `state` field rejected unconditionally in Phase 2 AND Phase 4.
        with self.subTest(case="missing_state_rejected_phase2"):
            def strip_state_phase2(call_num, cli):
                if call_num == 2:
                    cli.assets[100].pop("state", None)
                return None

            gh = FakeGitHubCLI(
                exists=True,
                is_draft=True,
                initial_assets=originals,
                list_hook=strip_state_phase2,
            )
            rc, out, _ = self.run_cli(self.upload_argv(run_id="953", attempt="1"), gh)
            self.assertNotEqual(rc, 0)
            self.assertIn("is not uploaded", out)
            self.assertFalse(any(c[2:4] == ["-X", "PATCH"] for c in gh.commands))
            self.assertEqual(sorted(gh.assets.values(), key=lambda a: a["id"]), originals)

        with self.subTest(case="missing_state_rejected_phase4"):
            def strip_state_phase4(call_num, cli):
                if call_num == 3:
                    cli.assets[100].pop("state", None)
                return None

            gh = FakeGitHubCLI(
                exists=True,
                is_draft=True,
                initial_assets=originals,
                list_hook=strip_state_phase4,
            )
            rc, out, _ = self.run_cli(self.upload_argv(run_id="954", attempt="1"), gh)
            self.assertNotEqual(rc, 0)
            self.assertIn("is not uploaded", out)
            self.assertIn("refusing to delete backups", out)
            self.assertFalse(any(c[2:4] == ["-X", "DELETE"] for c in gh.commands))
            self.assertIn(1, gh.assets)
            self.assertIn(2, gh.assets)

        # Subtest 4: Phase 4 stale sweep strictly skips non-pre_existing IDs AND verifies live asset name before DELETE.
        with self.subTest(case="phase4_skips_new_concurrent_stale_and_refuses_renamed_delete"):
            def inject_concurrent_staging_on_phase4(call_num, cli):
                if call_num == 3:
                    # Asset id=500 was NOT in pre_existing_ids -> must NEVER be queued for stale deletion!
                    cli.assets[500] = {
                        "id": 500,
                        "name": "staging-999-1-aabbccdd-UrGLDrv-v0.3.9-a.zip",
                        "size": 11,
                        "state": "uploaded",
                    }
                return None

            def rename_backup_before_get_asset(asset_id, cli):
                if asset_id == 1:
                    # Simulate asset id=1 concurrently renamed away from backup-* right before DELETE.
                    cli.assets[1]["name"] = "UrGLDrv-v0.3.9-a.zip"
                return None

            gh = FakeGitHubCLI(
                exists=True,
                is_draft=True,
                initial_assets=originals,
                list_hook=inject_concurrent_staging_on_phase4,
                get_asset_hook=rename_backup_before_get_asset,
            )
            rc, out, _ = self.run_cli(self.upload_argv(run_id="955", attempt="1"), gh)
            self.assertNotEqual(rc, 0)
            self.assertIn("name changed", out)
            self.assertIn("refusing to delete", out)
            deleted_ids = {
                int(c[4].rsplit("/", 1)[-1]) for c in gh.commands if c[2:4] == ["-X", "DELETE"]
            }
            # Asset 1 (renamed before DELETE) and Asset 500 (not in pre_existing_ids) were NOT deleted!
            self.assertNotIn(1, deleted_ids)
            self.assertNotIn(500, deleted_ids)
            self.assertIn(1, gh.assets)
            self.assertIn(500, gh.assets)

    def test_upload_local_staging_oserror_cleans_owned_uploads_and_sweeps_stale_assets(self):
        """M4: Local copy OSError cleans owned uploads; next successful run sweeps ONLY known-file stale assets."""
        self.write_dist_files({
            "UrGLDrv-v0.3.9-a.zip": b"new-a",
            "UrGLDrv-v0.3.9-b.zip": b"new-b",
            "SHA256SUMS.txt": b"new-sums",
        })
        originals = [
            {"id": 1, "name": "UrGLDrv-v0.3.9-a.zip", "size": 100, "state": "uploaded"},
            {"id": 2, "name": "UrGLDrv-v0.3.9-b.zip", "size": 200, "state": "uploaded"},
            {"id": 3, "name": "SHA256SUMS.txt", "size": 300, "state": "uploaded"},
        ]

        # Part A: Local staging OSError on 2nd file cleans up already-uploaded 1st staging asset.
        real_stage = upload_assets._stage_local_file
        stage_calls = 0

        def flaky_stage(src, dst):
            nonlocal stage_calls
            stage_calls += 1
            if stage_calls == 2:
                raise OSError("No space left on device")
            return real_stage(src, dst)

        gh = FakeGitHubCLI(exists=True, is_draft=True, initial_assets=originals)
        with patch.object(upload_assets, "_stage_local_file", side_effect=flaky_stage):
            rc, out, _ = self.run_cli(self.upload_argv(run_id="801", attempt="1"), gh)
        self.assertNotEqual(rc, 0)
        self.assertIn("No space left on device", out)
        self.assertFalse(any(c[2:4] == ["-X", "PATCH"] for c in gh.commands))
        self.assertEqual(sorted(gh.assets.values(), key=lambda a: a["id"]), originals)

        # Part B: Next successful run sweeps stale staging/backup ONLY for verified packaged filenames,
        # preserving unrelated staging-* and orphan backup-*.
        with_stale = [
            *originals,
            {"id": 60, "name": "staging-100-1-UrGLDrv-v0.3.9-a.zip", "size": 50, "state": "uploaded"},
            {"id": 61, "name": "staging-101-2-a1b2c3d4-UrGLDrv-v0.3.9-b.zip", "size": 0, "state": "starter"},
            {"id": 62, "name": "backup-100-1-a1b2c3d4-UrGLDrv-v0.3.9-a.zip", "size": 99, "state": "uploaded"},
            {"id": 63, "name": "backup-100-1-a1b2c3d4-orphan-missing.zip", "size": 77, "state": "uploaded"},
            {"id": 64, "name": "staging-1-1-unrelated.zip", "size": 12, "state": "uploaded"},
            {"id": 65, "name": "staging-1-1-deadbeef-unrelated.zip", "size": 13, "state": "uploaded"},
        ]
        gh2 = FakeGitHubCLI(exists=True, is_draft=True, initial_assets=with_stale)
        rc, out, _ = self.run_cli(self.upload_argv(run_id="802", attempt="1"), gh2)
        self.assertEqual(rc, 0, out)
        self.assertIn("Preserving orphan backup asset backup-100-1-a1b2c3d4-orphan-missing.zip", out)
        deleted_ids = {
            int(c[4].rsplit("/", 1)[-1]) for c in gh2.commands if c[2:4] == ["-X", "DELETE"]
        }
        # Deleted: our backups (1, 2, 3), known-file stale staging (60, 61), known-file stale backup (62).
        # Preserved: orphan backup (63) and unrelated staging (64, 65).
        self.assertEqual(deleted_ids, {1, 2, 3, 60, 61, 62})
        for kept_id in (63, 64, 65):
            self.assertIn(kept_id, gh2.assets)
        self.assertEqual(
            {a["name"] for a in gh2.assets.values()},
            {
                "UrGLDrv-v0.3.9-a.zip",
                "UrGLDrv-v0.3.9-b.zip",
                "SHA256SUMS.txt",
                "backup-100-1-a1b2c3d4-orphan-missing.zip",
                "staging-1-1-unrelated.zip",
                "staging-1-1-deadbeef-unrelated.zip",
            },
        )


class ReleaseWorkflowValidationTests(unittest.TestCase):
    SHA_PIN_RE = re.compile(r"^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+(?:/[A-Za-z0-9_.-]+)*@[0-9a-f]{40}$")

    def _load_yaml(self, rel_path: str) -> dict:
        if yaml is None:
            if os.environ.get("URGL_REQUIRE_SCRIPT_TESTS") == "1":
                self.fail("PyYAML is required when URGL_REQUIRE_SCRIPT_TESTS=1")
            self.skipTest("PyYAML not available")
        return yaml.safe_load((ROOT / rel_path).read_text(encoding="utf-8"))

    def test_require_script_tests_fails_without_pyyaml(self):
        with patch.dict(os.environ, {"URGL_REQUIRE_SCRIPT_TESTS": "1"}), \
                patch.object(sys.modules[__name__], "yaml", None):
            with self.assertRaises(AssertionError):
                self._load_yaml(".github/workflows/release.yml")

    def test_release_fanout_asset_suffix_matches_package_release_targets(self):
        path = ROOT / ".github/workflows/release-fanout.yml"
        if yaml is not None or os.environ.get("URGL_REQUIRE_SCRIPT_TESTS") == "1":
            data = self._load_yaml(".github/workflows/release-fanout.yml")
            asset_suffix = data["jobs"]["fanout"]["with"]["asset_suffix"]
        else:
            match = re.search(r'^\s*asset_suffix:\s*["\']?([^"\'\n]+)["\']?\s*$',
                              path.read_text(encoding="utf-8"), re.MULTILINE)
            self.assertIsNotNone(match, "asset_suffix not found in release-fanout.yml")
            asset_suffix = match.group(1).strip()
        expected = {f"-{target.archive}" for target in package_release.TARGETS}
        self.assertIn(asset_suffix, expected)

    def test_release_workflow_yaml_hardening(self):
        data = self._load_yaml(".github/workflows/release.yml")
        self.assertEqual(
            data["concurrency"]["group"],
            "release-${{ inputs.tag || (github.event_name == 'push' && startsWith(github.ref, 'refs/tags/') && github.ref_name) || format('dryrun-{0}-{1}', github.ref_name, github.run_id) }}",
        )
        triggers = data.get("on", data.get(True))
        dispatch_desc = triggers["workflow_dispatch"]["inputs"]["tag"]["description"]
        self.assertIn("refs/tags/<tag>", dispatch_desc)

        # Every action reference in release.yml must be pinned to a 40-hex commit SHA.
        for job_name, job in data["jobs"].items():
            for step in job.get("steps", []):
                uses = step.get("uses")
                if uses:
                    self.assertRegex(
                        uses,
                        self.SHA_PIN_RE,
                        f"Unpinned action in release.yml job {job_name}: {uses}",
                    )

        steps = data["jobs"]["package-and-release"]["steps"]
        checkout_idx = next(
            i for i, s in enumerate(steps) if s.get("uses", "").startswith("actions/checkout@")
        )
        checkout_with = steps[checkout_idx]["with"]
        self.assertEqual(checkout_with["ref"], "${{ needs.prepare.outputs.checkout_sha }}")
        self.assertIs(checkout_with["persist-credentials"], False)
        self.assertEqual(checkout_with["sparse-checkout"], "scripts/upload_release_assets.py")
        self.assertIs(checkout_with["sparse-checkout-cone-mode"], False)

        check_draft_idx = next(
            i for i, s in enumerate(steps)
            if "upload_release_assets.py check-draft" in s.get("run", "")
        )
        attest_idx = next(
            i for i, s in enumerate(steps)
            if s.get("uses", "").startswith("actions/attest-build-provenance@")
        )
        upload_idx = next(
            i for i, s in enumerate(steps)
            if "upload_release_assets.py" in s.get("run", "") and i != check_draft_idx
        )
        self.assertLess(checkout_idx, check_draft_idx)
        self.assertLess(check_draft_idx, attest_idx)
        self.assertLess(attest_idx, upload_idx)
        for step in steps:
            self.assertNotIn("--clobber", step.get("run", ""))

    def test_release_please_workflow_yaml_hardening(self):
        data = self._load_yaml(".github/workflows/release-please.yml")
        rp_job = data["jobs"]["release-please"]
        for step in rp_job.get("steps", []):
            uses = step.get("uses")
            if uses and not uses.startswith("./"):
                self.assertRegex(uses, self.SHA_PIN_RE)

        self.assertEqual(
            rp_job["outputs"]["uses_custom_token"],
            "${{ steps.token_mode.outputs.uses_custom_token }}",
        )
        token_step = next(s for s in rp_job["steps"] if s.get("id") == "token_mode")
        self.assertEqual(token_step["env"]["CUSTOM_TOKEN"], "${{ secrets.RELEASE_PLEASE_TOKEN }}")
        self.assertIn("uses_custom_token=true", token_step["run"])
        self.assertIn("uses_custom_token=false", token_step["run"])

        rp_step = next(s for s in rp_job["steps"] if s.get("id") == "release")
        self.assertEqual(
            rp_step["with"]["token"],
            "${{ secrets.RELEASE_PLEASE_TOKEN || github.token }}",
        )

        release_if = data["jobs"]["release"]["if"]
        self.assertEqual(
            release_if.strip(),
            "${{ needs.release-please.outputs.release_created == 'true' "
            "&& needs.release-please.outputs.uses_custom_token != 'true' }}",
        )


if __name__ == "__main__":
    unittest.main()
