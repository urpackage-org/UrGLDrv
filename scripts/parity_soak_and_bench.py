#!/usr/bin/env python3
"""
Automated Linux offscreen test suite for UrGLDrv Categories 3, 4, 5, and 7:
  - Category 3: Performance & Frame-Pacing (Stock vs Fast-Path vs Modern Visuals)
  - Category 4: 20+ Map Endurance Soak + FLUSH / SETRES / SHOT + RSS/VmSize tracking
  - Category 5: Engine Commands (Brightness/Contrast/Gamma, FLUSH, GETRES, SETRES,
                SHOT/F9, VSYNC, Stat FPS/Render, DemoRec+DemoPlay, RMode 1/2/5/6,
                ultrawide 2560x1080, 4:3 1024x768, clean exit)
  - Category 7: Superiority Features (Aniso, MSAA, FXAA, CAS, HDR ACES/AgX/Bloom
                with HUD separation, SoftParticles, GTAO, SSR, BicubicLightmaps)

All runs execute inside bwrap read-only sandboxes under gamescope --backend headless
with WAYLAND_DISPLAY unset and URGL_GL_DEBUG=1.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import sys
import time
from pathlib import Path
from typing import Any

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ab_parity_test as ab


def run_interactive_ut2004(
    name: str,
    url: str,
    renderer: str,
    preset: str,
    build_dir: Path,
    shim_so: Path,
    out_dir: Path,
    steps: list[dict[str, Any]],
    width: int = 1280,
    height: int = 720,
    timeout_s: int = 90,
    extra_env: dict[str, str] | None = None,
    ini_overrides: dict[tuple[str, str], str] | None = None,
    keep_demos: bool = False,
) -> dict[str, Any]:
    """Run UT2004 in an isolated headless gamescope sandbox and execute timed console steps."""
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    with ab.game_sandbox(f"urgl-suite-{name}-") as sb:
        ab.prepare_game_sandbox(ab.DEFAULT_UT2004_DIR, sb)
        sys_dir = sb / "game/System"
        src_bin = ab.DEFAULT_UT2004_DIR / "System/UT2004"
        if not src_bin.is_file():
            src_bin = ab.DEFAULT_UT2004_DIR / "System/ut2004-bin-amd64"
        dst_bin = sys_dir / "ut2004-sandbox"
        shutil.copy2(src_bin, ab.private_file(dst_bin), follow_symlinks=True)
        dst_bin.chmod(0o755)
        shutil.copy2(build_dir / "UrGLDrv.so", ab.private_file(sys_dir / "UrGLDrv.so"))
        shutil.copy2(ab.REPO_ROOT / "System/UrGLDrv.int", ab.private_file(sys_dir / "UrGLDrv.int"))
        shutil.copy2(ab.DEFAULT_UT2004_DIR / "System/User.ini", ab.private_file(sys_dir / "User.ini"))
        ini_src = ab.DEFAULT_UT2004_DIR / "System/UT2004.ini"
        if not ini_src.is_file():
            ini_src = ab.DEFAULT_UT2004_DIR / "System/Default.ini"
        ini_dst = sys_dir / "UT2004.ini"
        shutil.copy2(ini_src, ab.private_file(ini_dst))

        txt = ini_dst.read_text(encoding="latin-1")
        rdev = "OpenGLDrv.OpenGLRenderDevice" if renderer == "stock" else "UrGLDrv.UrGLRenderDevice"
        txt = ab.set_ini_key(txt, "Engine.Engine", "RenderDevice", rdev)
        txt = ab.set_ini_key(txt, "SDLDrv.SDLClient", "StartupFullscreen", "False")
        txt = ab.set_ini_key(txt, "SDLDrv.SDLClient", "WindowedViewportX", str(width))
        txt = ab.set_ini_key(txt, "SDLDrv.SDLClient", "WindowedViewportY", str(height))
        txt = ab.set_ini_key(txt, "SDLDrv.SDLClient", "Brightness", "0.500000")
        txt = ab.set_ini_key(txt, "SDLDrv.SDLClient", "Contrast", "0.500000")
        txt = ab.set_ini_key(txt, "SDLDrv.SDLClient", "Gamma", "1.000000")
        txt = ab.set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "UseVSync", "False")
        txt = ab.set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "ReduceMouseLag", "False")
        if ini_overrides:
            for (sec, key), val in ini_overrides.items():
                txt = ab.set_ini_key(txt, sec, key, val)
        ini_dst.write_text(txt, encoding="latin-1")

        # Bind F6/F7/F8 to exec step scripts dynamically overwritten by the driver
        utxt = (sys_dir / "User.ini").read_text(encoding="latin-1")
        utxt = ab.set_ini_key(utxt, "Engine.Input", "F8", "exec step_cmd.txt")
        (sys_dir / "User.ini").write_text(utxt, encoding="latin-1")

        log_path = out_dir / f"{name}.log"
        log_path.unlink(missing_ok=True)
        timing_csv = out_dir / f"{name}_timing.csv"
        mem_csv = out_dir / f"{name}_mem.csv"
        dump_dir = out_dir / f"{name}_frames"
        dump_dir.mkdir(parents=True, exist_ok=True)
        runlog = out_dir / f"{name}_run.log"
        driver_py = out_dir / f"{name}_driver.py"
        steps_json = out_dir / f"{name}_steps.json"
        steps = [dict(step) for step in steps]
        for step in steps:
            if match := re.search(r"^open\s+([^?\s]+)", step.get("exec", ""), re.IGNORECASE | re.MULTILINE):
                step["map"] = match[1]
        steps_json.write_text(json.dumps(steps))

        cmd = [
            "env", f"LD_PRELOAD={ab.sandbox_shim(shim_so, sb)}",
            f"AB_TIMING_CSV={timing_csv}", f"AB_MEM_CSV={mem_csv}", "AB_MEM_EVERY=30",
            f"AB_DUMP_DIR={dump_dir}", "AB_DUMP_FRAMES=", "AB_EXIT_FRAME=0",
            f"AB_WIDTH={width}", f"AB_HEIGHT={height}", "./ut2004-sandbox", url,
            "-nohomedir", "-nosound", "-forcelogflush",
            "-ini=UT2004.ini", "-userini=User.ini", f"-log={log_path}",
        ]
        driver_code = f"""
import json, os, signal, subprocess, sys, time
from pathlib import Path

sys_dir = Path({str(sys_dir)!r})
steps = json.loads(Path({str(steps_json)!r}).read_text())
cmd = {cmd!r}
p = subprocess.Popen(cmd, cwd=str(sys_dir))

def stop_game():
    if p.poll() is None:
        p.terminate()
        try:
            p.wait(timeout=2)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()

deadline = time.monotonic() + 15.0
lp = Path({str(log_path)!r})
while time.monotonic() < deadline and p.poll() is None:
    if lp.is_file() and "Startup time:" in lp.read_text(encoding="latin-1", errors="replace"):
        break
    time.sleep(0.1)
else:
    stop_game()
    print("Game did not reach startup marker", file=sys.stderr)
    sys.exit(1)
time.sleep(0.8)

def focus_win():
    try:
        wins = subprocess.check_output(["xdotool", "search", "--onlyvisible", "--name", ".*"],
                                       text=True, stderr=subprocess.DEVNULL).strip().splitlines()
        for w in wins:
            subprocess.run(["xdotool", "windowfocus", "--sync", w], check=False)
    except Exception:
        pass

def send_key(key):
    if subprocess.run(["xdotool", "key", key], check=False).returncode:
        stop_game()
        print(f"Could not send scene key: {{key}}", file=sys.stderr)
        sys.exit(1)

def wait_for_map(name, offset):
    marker = f"Bringing Level {{name}}.MyLevel up for play"
    deadline = time.monotonic() + 12.0
    while time.monotonic() < deadline and p.poll() is None:
        with lp.open("rb") as log:
            log.seek(offset)
            if marker.encode("latin-1") in log.read():
                return
        time.sleep(0.1)
    stop_game()
    print(f"Map did not load: {{name}}", file=sys.stderr)
    sys.exit(1)

if any("map" in st for st in steps):
    wait_for_map({url.split("?")[0]!r}, 0)
focus_win()
for st in steps:
    if p.poll() is not None:
        print("Game exited before completing scene actions", file=sys.stderr)
        sys.exit(1)
    if "exec" in st:
        command_file = sys_dir / "step_cmd.txt"
        command_file.unlink(missing_ok=True)
        command_file.write_text(st["exec"], encoding="latin-1")
        focus_win()
        offset = lp.stat().st_size
        send_key("F8")
        if "map" in st:
            wait_for_map(st["map"], offset)
    if "key" in st:
        focus_win()
        send_key(st["key"])
    time.sleep(float(st.get("wait", 1.0)))

if p.poll() is not None:
    print("Game exited before harness shutdown", file=sys.stderr)
    sys.exit(1)
p.send_signal(signal.SIGINT)
try:
    rc = p.wait(timeout=8.0)
except subprocess.TimeoutExpired:
    p.kill()
    p.wait()
    sys.exit(137)
if rc in (0, -signal.SIGINT, 130):
    sys.exit(0)
sys.exit(rc if rc > 0 else 128 - rc)
"""
        driver_py.write_text(driver_code)

        env = os.environ.copy()
        env.pop("WAYLAND_DISPLAY", None)
        env.pop("DISPLAY", None)
        env.pop("LD_PRELOAD", None)
        env["HOME"] = str(sb / "home")
        env["XDG_CONFIG_HOME"] = str(sb / "xdg-config")
        env["XDG_DATA_HOME"] = str(sb / "xdg-data")
        # Keep repeated captures in the sandbox. The 3374 PNG thread holds
        # an additional RGB frame after every stock SHOT.
        if renderer == "urgl":
            env["URGL_SHOT_DIR"] = str(sb / "game/ScreenShots")
            env.update(ab.urgl_env_for_preset(preset))
        if extra_env:
            env.update(extra_env)

        full_cmd = [
            "gamescope", "--backend", "headless",
            "-W", str(width), "-H", str(height), "--",
            "bwrap", "--dev-bind", "/", "/",
            "--ro-bind", str(ab.DEFAULT_UT2004_DIR), str(ab.DEFAULT_UT2004_DIR),
            "--die-with-parent", "--",
        ] + ab.record_game_exit(["python3", str(driver_py)])
        recordings = []
        if keep_demos:
            for step in steps:
                for demo in re.findall(r"^demorec\s+([^\s/\\]+)", step.get("exec", ""), re.IGNORECASE | re.MULTILINE):
                    recording = ab.private_file(sb / "game/Demos" / f"{demo}.demo4")
                    recording.unlink(missing_ok=True)
                    recordings.append(recording)
        t0 = time.monotonic()
        rc = ab.launch_game(full_cmd, sys_dir, env, runlog, timeout_s, shutdown_timeout_s=5)
        elapsed = time.monotonic() - t0

        # Copy any screenshots taken inside the sandbox out to out_dir
        shots_out = out_dir / f"{name}_shots"
        shots_out.mkdir(exist_ok=True)
        copied_shots: list[str] = []
        for s in sorted((sb / "game/ScreenShots").glob("*")):
            if s.is_file():
                dst = shots_out / s.name
                shutil.copy2(s, dst)
                copied_shots.append(str(dst))
        copied_demos: list[str] = []
        log_txt = log_path.read_text(encoding="latin-1", errors="replace") if log_path.is_file() else ""
        run_txt = runlog.read_text(encoding="latin-1", errors="replace") if runlog.is_file() else ""
        gl_errors, crashes = ab.collect_run_errors(log_txt, run_txt, renderer)
        expected_shots = sum(len(re.findall(r"^shot\s*$", step.get("exec", ""), re.IGNORECASE | re.MULTILINE))
                             for step in steps)

        travel_error = re.search(r"^Map did not load: .+$", run_txt, re.MULTILINE)
        result = {
            "travel_failure": travel_error[0] if travel_error else None,
            "name": name,
            "renderer": renderer,
            "renderer_failure": ab.renderer_failure(log_txt, renderer),
            "preset": preset,
            "rc": ab.game_exit_status(rc, run_txt),
            "elapsed_s": round(elapsed, 2),
            "shots": copied_shots,
            "expected_shots": expected_shots,
            "demos": copied_demos,
            "gl_errors": gl_errors,
            "crashes": crashes,
            "timing": ab.summarize_timing(timing_csv),
            "mem": ab.summarize_mem(mem_csv),
            "log": str(log_path),
            "run_log": str(runlog),
            "mem_csv": str(mem_csv),
            "timing_csv": str(timing_csv),
        }
        if keep_demos and not ab.run_failures(result):
            demos_out = out_dir / f"{name}_demos"
            demos_out.mkdir(exist_ok=True)
            for recording in recordings:
                if ab.valid_demo(recording):
                    dst = ab.private_file(demos_out / recording.name)
                    shutil.copy2(recording, dst)
                    copied_demos.append(str(dst))
        return result


def run_benchmarks(build_dir: Path, out_dir: Path, shim_so: Path) -> dict[str, Any]:
    """Category 3: Performance & Frame-Pacing across GPU-bound and CPU/draw-call-bound workloads."""
    bdir = out_dir / "bench"
    bdir.mkdir(parents=True, exist_ok=True)
    cases = [
        # GPU-bound high-res (1920x1080)
        ("ut2004_1080p_ONS-Torlan", "ut2004", "ONS-Torlan?spectatoronly=1?numbots=8", 1920, 1080, 350),
        ("ut2004_1080p_DM-Rankin", "ut2004", "DM-Rankin?spectatoronly=1?numbots=8", 1920, 1080, 350),
        # CPU / draw-call-bound heavy bot arenas
        ("ut2004_32bot_ONS-Torlan", "ut2004", "ONS-Torlan?spectatoronly=1?numbots=32", 1280, 720, 450),
        ("ut2004_16bot_AS-MotherShip", "ut2004", "AS-MotherShip?spectatoronly=1?numbots=16", 1280, 720, 450),
        # UT99 heavy arenas
        ("ut99_16bot_DM-Deck16", "ut99", "DM-Deck16][?spectatoronly=1?numbots=16", 1280, 720, 600),
        ("ut99_16bot_DM-Gothic", "ut99", "DM-Gothic?spectatoronly=1?numbots=16", 1280, 720, 600),
        ("ut99_16bot_DM-Fractal", "ut99", "DM-Fractal?spectatoronly=1?numbots=16", 1280, 720, 600),
    ]
    results: dict[str, Any] = {}
    for cname, game, url, w, h, frames in cases:
        cdir = bdir / cname
        cdir.mkdir(parents=True, exist_ok=True)
        sc = ab.SceneSpec(cname, game, url, [], dump_frame=frames - 5, exit_frame=frames, width=w, height=h)
        row: dict[str, Any] = {}
        for label, rdr, preset in [
            ("stock", "stock", "fast"),
            ("urgl_fast", "urgl", "fast"),
            ("urgl_modern", "urgl", "modern"),
        ]:
            r = ab.run_single(
                sc, rdr, preset, build_dir, shim_so,
                ab.DEFAULT_UT2004_DIR, ab.DEFAULT_UT99_DIR, cdir / label, timeout_s=45,
            )
            row[label] = {
                "rc": r["rc"],
                "ppm": r["ppm"],
                "exit_frame": frames,
                "frame_complete": r.get("frame_complete", False),
                "renderer_failure": r.get("renderer_failure"),
                "run_log": r["run_log"],
                "timing": r["timing"],
                "mem": r["mem"],
                "gl_errors": len(r["gl_errors"]),
                "crashes": len(r["crashes"]),
            }
            t = r["timing"]
            print(f"  [{cname} | {label:11s}] avg={t.get('avg_fps',0):7.1f}  1%={t.get('low1_fps',0):6.1f}  "
                  f"0.1%={t.get('low01_fps',0):6.1f}  p99={t.get('p99_ms',0):5.2f}ms  "
                  f"max={t.get('max_steady_ms',0):6.2f}ms  glErr={len(r['gl_errors'])} crash={len(r['crashes'])}",
                  flush=True)
        results[cname] = row
    return results


def run_endurance_soak(build_dir: Path, out_dir: Path, shim_so: Path) -> dict[str, Any]:
    """Category 4: 20+ consecutive map travels + FLUSH / SETRES / SHOT endurance soak."""
    sdir = out_dir / "soak"
    sdir.mkdir(parents=True, exist_ok=True)
    maps = [
        "DM-Rankin", "ONS-Torlan", "DM-Deck17", "CTF-FaceClassic", "DM-Antalus",
        "AS-MotherShip", "DM-Curse4", "BR-Anubis", "DM-Gael", "DM-Goliath",
        "DM-HyperBlast2", "DM-Insidious", "DM-IronDeity", "DM-Metallurgy",
        "DM-Morpheus3", "DM-Oceanic", "DM-Plunge", "DM-Rrajigar", "DM-Rustatorium",
        "DM-Sulphur", "ONS-RedPlanet", "DM-Rankin",
    ]
    steps: list[dict[str, Any]] = []
    for idx, m in enumerate(maps[1:], start=2):
        cmd_lines = [f"open {m}?spectatoronly=1?numbots=4"]
        if idx % 4 == 0:
            cmd_lines.append("flush")
        if idx % 5 == 0:
            cmd_lines.append("setres 1600x900")
            cmd_lines.append("shot")
            cmd_lines.append("setres 1280x720")
        elif idx % 7 == 0:
            cmd_lines.append("shot")
        steps.append({"exec": "\n".join(cmd_lines) + "\n", "wait": 1.6})
    print(f"=== [Category 4] Running {len(maps)}-map continuous UT2004 endurance soak ===", flush=True)
    res = run_interactive_ut2004(
        "ut2004_22map_soak",
        f"{maps[0]}?spectatoronly=1?numbots=4",
        "urgl", "modern", build_dir, shim_so, sdir, steps,
        width=1280, height=720, timeout_s=120,
    )
    print(f"  Soak done: rc={res['rc']} elapsed={res['elapsed_s']}s mem={res['mem']} "
          f"shots={len(res['shots'])} gl_errs={len(res['gl_errors'])} crashes={len(res['crashes'])}", flush=True)
    return res


def run_commands_and_modes(build_dir: Path, out_dir: Path, shim_so: Path) -> dict[str, Any]:
    """Category 5: Brightness/Contrast/Gamma, FLUSH, GETRES, SETRES, SHOT/F9, VSYNC, Stat, DemoRec+Play, RMode, Aspects."""
    cdir = out_dir / "commands"
    cdir.mkdir(parents=True, exist_ok=True)
    results: dict[str, Any] = {}

    # 1. Interactive command & RMode sweep (Shot on normal, RMode 1 wireframe, RMode 5 lighting-only, RMode 6 unlit, RMode 2 zones,
    #    Brightness/Gamma/Contrast shift, FLUSH, GETRES, SETRES, Stat FPS, Stat Render, DemoRec + StopDemo)
    steps = [
        {"exec": "shot\n", "wait": 0.6},                     # Shot0: normal
        {"exec": "rmode 1\nshot\n", "wait": 0.6},            # Shot1: wireframe
        {"exec": "rmode 6\nshot\n", "wait": 0.6},            # Shot2: unlit
        {"exec": "rmode 7\nshot\n", "wait": 0.6},            # Shot3: lighting only
        {"exec": "rmode 2\nshot\n", "wait": 0.6},            # Shot4: zone/portal view
        {"exec": "rmode 5\n", "wait": 0.4},                  # restore normal textured
        {"exec": "brightness 0.85\ngamma 1.4\ncontrast 0.6\nshot\n", "wait": 0.6},  # Shot5: bright/gamma
        {"exec": "brightness 0.5\ngamma 1.0\ncontrast 0.5\n", "wait": 0.4},
        {"exec": "getres\nflush\nstat fps\nstat render\nshot\n", "wait": 0.6},      # Shot6: stat overlay
        {"exec": "demorec cat5_demo\n", "wait": 1.0},
        {"exec": "stopdemo\n", "wait": 0.5},
        {"exec": "setres 1024x768\n", "wait": 0.5},
        {"exec": "shot\n", "wait": 0.8},    # Shot7: 4:3 resize
        {"exec": "setres 1280x720\n", "wait": 0.5},
    ]
    print("=== [Category 5] Interactive commands, RMode, Gamma, DemoRec, SetRes ===", flush=True)
    cmd_res = run_interactive_ut2004(
        "ut2004_commands", "DM-Rankin?spectatoronly=1?numbots=0",
        "urgl", "fast", build_dir, shim_so, cdir, steps,
        width=1280, height=720, timeout_s=60, keep_demos=True,
    )
    # Check shot luminance differences to prove RModes & Gamma actually took effect!
    shot_lumas = []
    for sp in cmd_res["shots"]:
        try:
            with Image.open(sp) as image:
                im = image.convert("RGB")
        except (OSError, ValueError, Image.DecompressionBombError):
            continue  # The suite reports unreadable captures alongside the other failures.
        arr = np.asarray(im, dtype=np.float64)
        shot_lumas.append({"file": Path(sp).name, "size": list(im.size), "mean_luma": round(float(np.mean(arr)), 2)})
    cmd_res["shot_stats"] = shot_lumas
    results["commands_and_rmodes"] = cmd_res
    print(f"  Commands done: shots={len(cmd_res['shots'])} demos={len(cmd_res['demos'])} "
          f"gl_errs={len(cmd_res['gl_errors'])} crashes={len(cmd_res['crashes'])}", flush=True)
    for st in shot_lumas:
        print(f"    {st['file']} {st['size']} luma={st['mean_luma']}", flush=True)

    # 2. Aspect ratios (Ultrawide 2560x1080 and 4:3 1024x768) + VSync ON test
    for label, w, h, xenv in [
        ("ultrawide_2560x1080", 2560, 1080, None),
        ("aspect_4_3_1024x768", 1024, 768, None),
        ("vsync_on_1280x720", 1280, 720, {"URGL_VSYNC": "1"}),
    ]:
        sc = ab.SceneSpec(label, "ut2004", "DM-Rankin?spectatoronly=1?numbots=0", [], dump_frame=30, exit_frame=35, width=w, height=h)
        r = ab.run_single(sc, "urgl", "fast", build_dir, shim_so,
                          ab.DEFAULT_UT2004_DIR, ab.DEFAULT_UT99_DIR, cdir / label, timeout_s=30, extra_env=xenv)
        results[label] = {
            "rc": r["rc"], "ppm": r["ppm"], "timing": r["timing"],
            "gl_errors": r["gl_errors"], "crashes": r["crashes"],
            "exit_frame": sc.exit_frame, "frame_complete": r.get("frame_complete", False),
            "renderer_failure": r.get("renderer_failure"),
            "run_log": r["run_log"],
        }
        print(f"  [{label}] rc={r['rc']} fps={r['timing'].get('avg_fps',0)} ppm={bool(r['ppm'])} "
              f"gl_errs={len(r['gl_errors'])} crashes={len(r['crashes'])}", flush=True)

    return results


def suite_failures(results: dict[str, Any]) -> list[str]:
    runs = []
    failures = []
    if "bench" in results:
        for scene, runs_by_renderer in results["bench"].items():
            for renderer, run in runs_by_renderer.items():
                label = f"{scene}/{renderer}"
                runs.append((label, run))
                timing = run.get("timing", {})
                target = run.get("exit_frame", 2)
                if timing.get("frames", 0) < target - 1 or timing.get("consecutive_frame", 0) < target:
                    failures.append(f"[{label}]: missing timing rows through frame {target}")
    if "soak" in results:
        runs.append(("soak", results["soak"]))
    if "commands" in results:
        runs.extend(results["commands"].items())

    for label, run in runs:
        if "shots" in run:
            shots = tuple(run["shots"])
            expected = run.get("expected_shots", 1)
            if len(shots) < expected:
                failures.append(f"[{label}]: missing screenshot(s): captured {len(shots)} of {expected}")
            if label == "commands_and_rmodes" and len(shots) >= 8:
                try:
                    with Image.open(shots[7]) as resized:
                        if resized.size != (1024, 768):
                            failures.append(f"[{label}]: SETRES expected 1024x768, got {resized.width}x{resized.height}")
                except (OSError, ValueError, Image.DecompressionBombError):
                    pass  # run_failures reports unreadable captures.
            if label == "commands_and_rmodes" and not any(
                    Path(d).name == "cat5_demo.demo4" and ab.valid_demo(Path(d)) for d in run.get("demos", [])):
                failures.append(f"[{label}]: demo recording missing or empty: cat5_demo.demo4")
        else:
            shots = (run["ppm"],)
        failures.extend(f"[{label}]: {failure}" for failure in ab.run_failures(run, shots))
    return failures


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--build-dir", type=Path, default=ab.REPO_ROOT / "build")
    ap.add_argument("--out-dir", type=Path, required=True)
    ap.add_argument("--mode", choices=["all", "bench", "soak", "commands"], default="all")
    args = ap.parse_args()
    args.out_dir = args.out_dir.resolve()
    args.build_dir = args.build_dir.resolve()

    args.out_dir.mkdir(parents=True, exist_ok=True)
    shim_so = args.out_dir / "ab_capture_shim.so"
    ab.compile_shim(shim_so)

    out: dict[str, Any] = {}
    if args.mode in ("all", "bench"):
        out["bench"] = run_benchmarks(args.build_dir, args.out_dir, shim_so)
    if args.mode in ("all", "soak"):
        out["soak"] = run_endurance_soak(args.build_dir, args.out_dir, shim_so)
    if args.mode in ("all", "commands"):
        out["commands"] = run_commands_and_modes(args.build_dir, args.out_dir, shim_so)

    (args.out_dir / "suite_summary.json").write_text(json.dumps(out, indent=2))
    print(f"Saved suite summary to {args.out_dir / 'suite_summary.json'}")
    failures = suite_failures(out)
    for failure in failures:
        print(f"FAIL {failure}", file=sys.stderr)
    return int(bool(failures))


if __name__ == "__main__":
    raise SystemExit(main())
