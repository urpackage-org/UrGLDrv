"""Exercise harness result reporting with synthetic captures and game results."""

import contextlib
import io
import os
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
    print("Pillow and NumPy are required for harness tests")
    raise SystemExit(77)

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import ab_deterministic as deterministic
import ab_parity_test as ab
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
                                 ({"rc": 130}, "")]:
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
        child = Mock()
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


if __name__ == "__main__":
    unittest.main()
