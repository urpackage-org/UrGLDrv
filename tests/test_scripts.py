"""Exercise harness result reporting with synthetic captures and game results."""

import contextlib
import io
import json
import os
import re
import signal
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import Mock, patch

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
import parity_soak_and_bench as soak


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


if __name__ == "__main__":
    unittest.main()
