#!/usr/bin/env python3
"""
Deterministic offscreen head-to-head Visual A/B harness for UrGLDrv vs stock OpenGLDrv
across UT2004 (v3374) and UT99 (v469f).

Records a short deterministic demo (.demo4 / .dem) once per map, then replays the EXACT
same demo (or identical scripted UI/weapon view) on both stock OpenGLDrv and UrGLDrv in
neutral parity mode inside bwrap read-only sandboxes under gamescope --backend headless
with WAYLAND_DISPLAY unset and URGL_GL_DEBUG=1.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import sys
import tempfile
import time
from pathlib import Path
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parent))
import ab_parity_test as ab


def wait_log_marker(log_path: Path, markers: tuple[str, ...], timeout_s: float = 15.0) -> bool:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if log_path.is_file():
            txt = log_path.read_text(encoding="latin-1", errors="replace")
            if any(m in txt for m in markers):
                return True
        time.sleep(0.1)
    return False


def run_gamescope_script(
    game: str,
    renderer: str,
    preset: str,
    build_dir: Path,
    shim_so: Path,
    url: str,
    actions: list[dict[str, Any]],
    out_dir: Path,
    tag: str,
    width: int = 1280,
    height: int = 720,
    demo_in: Path | None = None,
    demo_out: Path | None = None,
    dump_frame: int = 0,
    timeout_s: int = 35,
) -> dict[str, Any]:
    src_dir = ab.DEFAULT_UT2004_DIR if game == "ut2004" else ab.DEFAULT_UT99_DIR
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    with ab.game_sandbox(f"urgl-det-{tag}-{renderer}-") as sb:
        ab.prepare_game_sandbox(src_dir, sb)
        sys_dir = sb / "game/System"
        if game == "ut2004":
            if demo_in and demo_in.is_file():
                shutil.copy2(demo_in, ab.private_file(sb / "game/Demos" / demo_in.name))
            src_bin = src_dir / "System/UT2004"
            if not src_bin.is_file():
                src_bin = src_dir / "System/ut2004-bin-amd64"
            dst_bin = sys_dir / "ut2004-sandbox"
            shutil.copy2(src_bin, ab.private_file(dst_bin), follow_symlinks=True)
            dst_bin.chmod(0o755)
            shutil.copy2(build_dir / "UrGLDrv.so", ab.private_file(sys_dir / "UrGLDrv.so"))
            shutil.copy2(ab.REPO_ROOT / "System/UrGLDrv.int", ab.private_file(sys_dir / "UrGLDrv.int"))
            shutil.copy2(src_dir / "System/User.ini", ab.private_file(sys_dir / "User.ini"))
            ini_src = src_dir / "System/UT2004.ini"
            if not ini_src.is_file():
                ini_src = src_dir / "System/Default.ini"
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
            txt = ab.set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "MaxAnisotropy", "1" if preset == "parity" else "16")
            txt = ab.set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "DetailTextures", "True")
            txt = ab.set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "UseTrilinear", "True")
            txt = ab.set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "ReduceMouseLag", "False")
            if renderer == "urgl" and preset == "parity":
                for k, v in [("UseVSync", "False"), ("SidecarPBR", "False"), ("SidecarDiffuse", "False"),
                             ("MSAA", "0"), ("Bloom", "False"), ("ToneMap", "0"), ("Anisotropy", "1"),
                             ("BicubicLightmaps", "False")]:
                    txt = ab.set_ini_key(txt, "UrGLDrv.UrGLRenderDevice", k, v)
            ini_dst.write_text(txt, encoding="latin-1")
            utxt = (sys_dir / "User.ini").read_text(encoding="latin-1")
            utxt = ab.set_ini_key(utxt, "Engine.Input", "F8", "exec step_cmd.txt")
            utxt = ab.set_ini_key(utxt, "Engine.Input", "F7", "shot")
            (sys_dir / "User.ini").write_text(utxt, encoding="latin-1")
            log_path = out_dir / f"{renderer}.log"
            ready_markers = ["Startup time:"]
            game_cmd = ["./ut2004-sandbox"]
            if url:
                game_cmd.append(url)
            game_cmd += ["-nohomedir", "-nosound", "-forcelogflush",
                         "-ini=UT2004.ini", "-userini=User.ini", f"-log={log_path}"]
        else:
            if demo_in and demo_in.is_file():
                shutil.copy2(demo_in, ab.private_file(sys_dir / demo_in.name))
            dst_bin = sys_dir / "ut-bin-sandbox"
            shutil.copy2(src_dir / "System/ut-bin-amd64", ab.private_file(dst_bin), follow_symlinks=True)
            dst_bin.chmod(0o755)
            shutil.copy2(build_dir / "ut99/UrGLDrv.so", ab.private_file(sys_dir / "UrGLDrv.so"))
            shutil.copy2(ab.REPO_ROOT / "System/ut99/UrGLDrv.int", ab.private_file(sys_dir / "UrGLDrv.int"))
            user_src = src_dir / "System/User.ini"
            if not user_src.is_file():
                user_src = src_dir / "System/DefUser.ini"
            shutil.copy2(user_src, ab.private_file(sys_dir / "User.ini"))
            ini_src = src_dir / "System/Default.ini"
            if not ini_src.is_file():
                ini_src = src_dir / "System/UnrealTournament.ini"
            ini_dst = sys_dir / "UnrealTournament.ini"
            shutil.copy2(ini_src, ab.private_file(ini_dst))
            txt = ini_dst.read_text(encoding="latin-1")
            rdev = "OpenGLDrv.OpenGLRenderDevice" if renderer == "stock" else "UrGLDrv.UrGLRenderDevice"
            txt = ab.set_ini_key(txt, "FirstRun", "FirstRun", "469")
            txt = ab.set_ini_key(txt, "Engine.Engine", "GameRenderDevice", rdev)
            txt = ab.set_ini_key(txt, "Engine.Engine", "WindowedRenderDevice", rdev)
            txt = ab.set_ini_key(txt, "Engine.Engine", "RenderDevice", rdev)
            txt = ab.set_ini_key(txt, "Engine.Engine", "ViewportManager", "SDLDrv.SDLClient")
            txt = ab.set_ini_key(txt, "Engine.Engine", "AudioDevice", "ALAudio.ALAudioSubsystem")
            txt = ab.set_ini_key(txt, "SDLDrv.SDLClient", "StartupFullscreen", "False")
            txt = ab.set_ini_key(txt, "SDLDrv.SDLClient", "WindowedViewportX", str(width))
            txt = ab.set_ini_key(txt, "SDLDrv.SDLClient", "WindowedViewportY", str(height))
            txt = ab.set_ini_key(txt, "SDLDrv.SDLClient", "Brightness", "0.500000")
            txt = ab.set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "SwapInterval", "0")
            txt = ab.set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "MaxAnisotropy", "1" if preset == "parity" else "16")
            txt = ab.set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "DetailTextures", "True")
            txt = ab.set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "UseTrilinear", "True")
            txt = ab.set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "UseAA", "False")
            txt = ab.set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "NumAASamples", "1")
            txt = ab.set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "UseS3TC", "True")
            txt = ab.set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "FrameRateLimit", "0")
            txt = ab.set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "GammaCorrectScreenshots", "True")
            ini_dst.write_text(txt, encoding="latin-1")
            utxt = (sys_dir / "User.ini").read_text(encoding="latin-1")
            utxt = ab.set_ini_key(utxt, "Engine.Input", "F8", "exec step_cmd.txt")
            utxt = ab.set_ini_key(utxt, "Engine.Input", "F7", "shot")
            (sys_dir / "User.ini").write_text(utxt, encoding="latin-1")
            log_path = out_dir / f"{renderer}.log"
            ready_markers = ["Entering main loop."]
            game_cmd = ["./ut-bin-sandbox"]
            if url:
                game_cmd.append(url)
            game_cmd += ["-nohomedir", "-nosound", "-forcelogflush",
                         "-ini=UnrealTournament.ini", "-userini=User.ini", f"-log={log_path}"]

        dump_dir = out_dir / f"{renderer}_frames"
        dump_dir.mkdir(parents=True, exist_ok=True)
        ppm = dump_dir / f"frame_{dump_frame:04d}.ppm"
        ppm.unlink(missing_ok=True)
        log_path.unlink(missing_ok=True)
        for old_shot in out_dir.glob(f"{renderer}_shot*"):
            old_shot.unlink(missing_ok=True)
        runlog = out_dir / f"{renderer}_run.log"
        actions_json = out_dir / f"{renderer}_actions.json"
        actions_json.write_text(json.dumps(actions))
        drv = out_dir / f"{renderer}_drv.py"
        cmd = [
            "env", f"LD_PRELOAD={ab.sandbox_shim(shim_so, sb)}",
            f"AB_DUMP_DIR={dump_dir}", f"AB_DUMP_FRAMES={dump_frame if dump_frame > 0 else ''}",
            "AB_EXIT_FRAME=0", f"AB_WIDTH={width}", f"AB_HEIGHT={height}",
        ] + game_cmd
        drv.write_text(f"""
import json, os, signal, subprocess, sys, time
from pathlib import Path

sys_dir = Path({str(sys_dir)!r})
log_path = Path({str(log_path)!r})
actions = json.loads(Path({str(actions_json)!r}).read_text())
markers = {ready_markers!r}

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

deadline = time.monotonic() + 12.0
while time.monotonic() < deadline and p.poll() is None:
    if log_path.is_file():
        t = log_path.read_text(encoding="latin-1", errors="replace")
        if any(m in t for m in markers):
            break
    time.sleep(0.1)
else:
    stop_game()
    print("Game did not reach startup marker", file=sys.stderr)
    sys.exit(1)
time.sleep(0.8)

def focus():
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

focus()
offset = log_path.stat().st_size
playback_start = None
for act in actions:
    if p.poll() is not None:
        print("Game exited before completing scene actions", file=sys.stderr)
        sys.exit(1)
    if "exec" in act:
        command_file = sys_dir / "step_cmd.txt"
        command_file.unlink(missing_ok=True)
        command_file.write_text(act["exec"], encoding="latin-1")
        focus()
        offset = log_path.stat().st_size
        if act["exec"].lower().startswith("demoplay "):
            playback_start = offset
        send_key("F8")
    if "key" in act:
        focus()
        offset = log_path.stat().st_size
        send_key(act["key"])
    if "wait_log" in act:
        expected = act["wait_log"]
        if isinstance(expected, str):
            expected = [expected]
        d2 = time.monotonic() + float(act.get("timeout", 8.0))
        while time.monotonic() < d2 and p.poll() is None:
            with log_path.open("rb") as log:
                log.seek(offset)
                text = log.read().decode("latin-1")
            for wmark in expected:
                _, found, text = text.partition(wmark)
                if not found:
                    break
            else:
                break
            time.sleep(0.1)
        else:
            stop_game()
            print(f"Scene markers were not reached: {{expected}}", file=sys.stderr)
            sys.exit(1)
    if "wait" in act:
        time.sleep(float(act["wait"]))

# A map load can succeed even when demo playback fails before the shot.
# Check until the last action, before normal shutdown closes the demo driver.
if playback_start is not None:
    with log_path.open("rb") as log:
        log.seek(playback_start)
        playback = log.read().lower()
    if any(marker in playback for marker in
           (b"demo playback failed", b"closing down demo driver", b"failed; returning to entry")):
        stop_game()
        print("Demo playback failed or ended during capture", file=sys.stderr)
        sys.exit(1)

if p.poll() is not None:
    print("Game exited before harness shutdown", file=sys.stderr)
    sys.exit(1)
p.send_signal(signal.SIGINT)
try:
    rc = p.wait(timeout=6.0)
except subprocess.TimeoutExpired:
    p.kill()
    p.wait()
    sys.exit(137)
if rc in (0, -signal.SIGINT, 130):
    sys.exit(0)
sys.exit(rc if rc > 0 else 128 - rc)
""")
        env = os.environ.copy()
        env.pop("WAYLAND_DISPLAY", None)
        env.pop("DISPLAY", None)
        env.pop("LD_PRELOAD", None)
        env["HOME"] = str(sb / "home")
        env["XDG_CONFIG_HOME"] = str(sb / "xdg-config")
        env["XDG_DATA_HOME"] = str(sb / "xdg-data")
        if renderer == "urgl":
            env.update(ab.urgl_env_for_preset(preset))

        full_cmd = [
            "gamescope", "--backend", "headless",
            "-W", str(width), "-H", str(height), "--",
            "bwrap", "--dev-bind", "/", "/",
            "--ro-bind", str(src_dir), str(src_dir),
            "--die-with-parent", "--",
        ] + ab.record_game_exit(["python3", str(drv)])
        if demo_out is not None:
            demo_dir = sb / "game/Demos" if game == "ut2004" else sys_dir
            recording = ab.private_file(demo_dir / demo_out.name)
            recording.unlink(missing_ok=True)
        rc = ab.launch_game(full_cmd, sys_dir, env, runlog, timeout_s)

        # Grab either engine shot (Shot*.png / Shot*.bmp) or shim PPM
        shot_img: Path | None = None
        shots = sorted(
            p for p in (sb / "game").rglob("*")
            if p.is_file() and not p.is_symlink()
            and p.suffix.lower() in (".bmp", ".png", ".jpg", ".tga")
            and "shot" in p.name.lower()
        )
        if shots:
            dst = out_dir / f"{renderer}_shot{shots[-1].suffix}"
            shutil.copy2(shots[-1], dst)
            shot_img = dst
        elif dump_frame > 0 and ppm.is_file():
            shot_img = ppm

        log_txt = log_path.read_text(encoding="latin-1", errors="replace") if log_path.is_file() else ""
        run_txt = runlog.read_text(encoding="latin-1", errors="replace") if runlog.is_file() else ""
        gl_errors, crashes = ab.collect_run_errors(log_txt, run_txt, renderer)
        result = {
            "renderer": renderer,
            "renderer_failure": ab.renderer_failure(log_txt, renderer),
            "rc": ab.game_exit_status(rc, run_txt),
            "img": str(shot_img) if shot_img else None,
            "gl_errors": gl_errors,
            "crashes": crashes,
            "log": str(log_path),
            "run_log": str(runlog),
        }
        if demo_out is not None:
            if not ab.valid_demo(recording):
                result["recording_failure"] = f"missing or empty recording: {recording.name}"
            elif not ab.run_failures(result):
                demo_out.parent.mkdir(parents=True, exist_ok=True)
                with tempfile.TemporaryDirectory(dir=demo_out.parent) as staging:
                    staged = Path(staging) / demo_out.name
                    shutil.copy2(recording, staged)
                    staged.replace(demo_out)
        return result


def run_demo_pair(
    name: str,
    game: str,
    rec_url: str,
    rec_extra_cmds: str,
    play_extra_cmds: str,
    build_dir: Path,
    shim_so: Path,
    out_dir: Path,
    demos_dir: Path,
    preset: str = "parity",
) -> dict[str, Any]:
    sdir = out_dir / name
    sdir.mkdir(parents=True, exist_ok=True)
    ext = ".demo4" if game == "ut2004" else ".dem"
    demo_name = f"ab_{name}"
    demo_path = demos_dir / f"{demo_name}{ext}"

    if not ab.valid_demo(demo_path):
        rec_cmds = f"{rec_extra_cmds}\ndemorec {demo_name}\n" if rec_extra_cmds else f"demorec {demo_name}\n"
        rec_acts = [
            {"exec": rec_cmds, "wait": 2.5},
            {"exec": "stopdemo\n", "wait": 0.4},
        ]
        recording = run_gamescope_script(game, "stock", "parity", build_dir, shim_so, rec_url,
                                         rec_acts, sdir / "rec", f"rec_{name}", demo_out=demo_path, timeout_s=30)
        if failures := ab.run_failures(recording):
            demo_path.unlink(missing_ok=True)
            return {"scene": name, "error": "demo recording failed: " + "; ".join(failures)}

    if not ab.valid_demo(demo_path):
        return {"scene": name, "error": "demo recording failed"}

    play_cmd = f"demoplay {demo_name}\n"
    map_name = rec_url.split("?", 1)[0]
    wait_markers = ["Attempting to play demo", f"Bringing Level {map_name}.MyLevel up for play"]
    if game == "ut2004":
        # v0.3.7 Modern can skip precaching entirely. Both drivers spawn a
        # viewport actor after the requested level has loaded.
        wait_markers.append("Spawning new actor for Viewport")
    play_acts: list[dict[str, Any]] = [
        {"exec": play_cmd, "wait_log": wait_markers, "timeout": 10.0, "wait": 1.2 if game == "ut99" else 0.8},
    ]
    if play_extra_cmds:
        play_acts.append({"exec": play_extra_cmds + "\n", "wait": 0.5})
    if game == "ut99":
        play_acts.append({"exec": "shot\n", "wait": 0.8})
    else:
        play_acts.append({"key": "F7", "wait": 0.5})

    entry_url = "Entry" if game == "ut2004" else "CityIntro"
    res_s = run_gamescope_script(game, "stock", preset, build_dir, shim_so, entry_url,
                                 play_acts, sdir, name, demo_in=demo_path, timeout_s=35)
    res_u = run_gamescope_script(game, "urgl", preset, build_dir, shim_so, entry_url,
                                 play_acts, sdir, name, demo_in=demo_path, timeout_s=35)

    cmp_res = ab.compare_captures(res_s["img"], res_u["img"], sdir, name)
    return {"scene": name, "game": game, "stock": res_s, "urgl": res_u, "diff": cmp_res}


def run_scripted_pair(
    name: str,
    game: str,
    url: str,
    actions: list[dict[str, Any]],
    build_dir: Path,
    shim_so: Path,
    out_dir: Path,
    preset: str = "parity",
) -> dict[str, Any]:
    sdir = out_dir / name
    sdir.mkdir(parents=True, exist_ok=True)
    res_s = run_gamescope_script(game, "stock", preset, build_dir, shim_so, url, actions, sdir, name, timeout_s=35)
    res_u = run_gamescope_script(game, "urgl", preset, build_dir, shim_so, url, actions, sdir, name, timeout_s=35)
    cmp_res = ab.compare_captures(res_s["img"], res_u["img"], sdir, name)
    return {"scene": name, "game": game, "stock": res_s, "urgl": res_u, "diff": cmp_res}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--build-dir", type=Path, default=ab.REPO_ROOT / "build")
    ap.add_argument("--out-dir", type=Path, required=True)
    ap.add_argument("--game", choices=["all", "ut2004", "ut99"], default="all")
    ap.add_argument("--filter", type=str, default="")
    args = ap.parse_args()
    args.out_dir = args.out_dir.resolve()
    args.build_dir = args.build_dir.resolve()

    ut2004_demos = [
        ("ut2004_DM-Rankin", "DM-Rankin?spectatoronly=1?numbots=0", "", ""),
        ("ut2004_ONS-Torlan", "ONS-Torlan?spectatoronly=1?numbots=0", "", ""),
        ("ut2004_DM-Deck17", "DM-Deck17?spectatoronly=1?numbots=0", "", ""),
        ("ut2004_CTF-FaceClassic", "CTF-FaceClassic?spectatoronly=1?numbots=0", "", ""),
        ("ut2004_DM-Antalus", "DM-Antalus?spectatoronly=1?numbots=0", "", ""),
        ("ut2004_AS-MotherShip", "AS-MotherShip?spectatoronly=1?numbots=0", "", ""),
        ("ut2004_DM-Curse4", "DM-Curse4?spectatoronly=1?numbots=0", "", ""),
        ("ut2004_BR-Anubis", "BR-Anubis?spectatoronly=1?numbots=0", "", ""),
        ("ut2004_1stPerson_Weapon", "DM-Rankin?numbots=0", "fire\n", ""),
        ("ut2004_Scoreboard", "DM-Rankin?spectatoronly=1?numbots=4", "", "showscores"),
        ("ut2004_SniperScope", "DM-Rankin?numbots=0", "fire\nallweapons\ngetweapon XWeapons.SniperRifle\naltfire", ""),
    ]
    ut2004_scripted = [
        ("ut2004_MainMenu", "", [
            {"wait": 1.5},
            {"key": "Escape", "wait": 1.2},
            {"key": "F7", "wait": 0.6},
        ]),
    ]
    ut99_demos = [
        ("ut99_DM-Deck16", "DM-Deck16][?spectatoronly=1?numbots=0", "", ""),
        ("ut99_CTF-Face", "CTF-Face?spectatoronly=1?numbots=0", "", ""),
        ("ut99_DM-Fractal", "DM-Fractal?spectatoronly=1?numbots=0", "", ""),
        ("ut99_CTF-Coret", "CTF-Coret?spectatoronly=1?numbots=0", "", ""),
        ("ut99_DM-Gothic", "DM-Gothic?spectatoronly=1?numbots=0", "", ""),
        ("ut99_DM-Morpheus", "DM-Morpheus?spectatoronly=1?numbots=0", "", ""),
        ("ut99_1stPerson_Weapon", "DM-Deck16][?numbots=0", "", ""),
    ]
    ut99_scripted = [
        ("ut99_CityIntro", "CityIntro", [
            {"wait": 1.5},
            {"exec": "shot\n", "wait": 0.8},
        ]),
        ("ut99_UWindowMenu", "CityIntro", [
            {"wait": 1.0},
            {"key": "Escape", "wait": 0.8},
            {"key": "F9", "wait": 0.8},
        ]),
    ]

    scenes = [
        (game, name, run, (url, *extra))
        for game, demos, scripted in [("ut2004", ut2004_demos, ut2004_scripted),
                                      ("ut99", ut99_demos, ut99_scripted)]
        if args.game in ("all", game)
        for entries, run in [(demos, run_demo_pair), (scripted, run_scripted_pair)]
        for name, url, *extra in entries
        if args.filter.lower() in name.lower()
    ]
    if not scenes:
        return ab.report_scene_failures([], "img")

    args.out_dir.mkdir(parents=True, exist_ok=True)
    demos_dir = args.out_dir / "demos"
    demos_dir.mkdir(exist_ok=True)
    shim_so = args.out_dir / "ab_capture_shim.so"
    ab.compile_shim(shim_so)

    results: list[dict[str, Any]] = []
    for game, name, run, scene_args in scenes:
        paths = (args.build_dir, shim_so, args.out_dir)
        if run is run_demo_pair:
            paths += (demos_dir,)
        r = run(name, game, *scene_args, *paths)
        d = r.get("diff")
        u = r.get("urgl", {})
        if d:
            print(f"[{name:24s}] SSIM={d['ssim']:.4f}  PSNR={d['psnr_db']:5.2f}dB  mean={d['mean_delta']:5.2f}  "
                  f"max={d['max_delta']:5.1f}  >24={d['pct_gt24']:5.2f}%  luma={d['mean_luma_stock']:.1f}/{d['mean_luma_urgl']:.1f}  "
                  f"glErr={len(u.get('gl_errors', []))} crash={len(u.get('crashes', []))}", flush=True)
        results.append(r)

    summary_path = args.out_dir / "ab_deterministic_summary.json"
    summary_path.write_text(json.dumps(results, indent=2))
    print(f"\nSaved deterministic A/B summary to {summary_path}")
    return ab.report_scene_failures(results, "img")


if __name__ == "__main__":
    raise SystemExit(main())
