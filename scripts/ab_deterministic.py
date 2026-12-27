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
import re
import shutil
import signal
import subprocess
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
    out_dir.mkdir(parents=True, exist_ok=True)
    sb = Path(tempfile.mkdtemp(prefix=f"urgl-det-{tag}-{renderer}-"))
    try:
        ab.prepare_game_sandbox(src_dir, sb)
        sys_dir = sb / "game/System"
        if game == "ut2004":
            (sb / "game/Demos").mkdir(exist_ok=True)
            if demo_in and demo_in.is_file():
                shutil.copy2(demo_in, sb / "game/Demos" / demo_in.name)
            src_bin = src_dir / "System/UT2004"
            if not src_bin.is_file():
                src_bin = src_dir / "System/ut2004-bin-amd64"
            dst_bin = sys_dir / "ut2004-sandbox"
            shutil.copy2(src_bin, dst_bin, follow_symlinks=True)
            dst_bin.chmod(0o755)
            shutil.copy2(build_dir / "UrGLDrv.so", sys_dir / "UrGLDrv.so")
            shutil.copy2(ab.REPO_ROOT / "System/UrGLDrv.int", sys_dir / "UrGLDrv.int")
            shutil.copy2(src_dir / "System/User.ini", sys_dir / "User.ini")
            ini_src = src_dir / "System/UT2004.ini"
            if not ini_src.is_file():
                ini_src = src_dir / "System/Default.ini"
            ini_dst = sys_dir / "UT2004.ini"
            shutil.copy2(ini_src, ini_dst)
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
                shutil.copy2(demo_in, sys_dir / demo_in.name)
            dst_bin = sys_dir / "ut-bin-sandbox"
            shutil.copy2(src_dir / "System/ut-bin-amd64", dst_bin, follow_symlinks=True)
            dst_bin.chmod(0o755)
            shutil.copy2(build_dir / "ut99/UrGLDrv.so", sys_dir / "UrGLDrv.so")
            shutil.copy2(ab.REPO_ROOT / "System/ut99/UrGLDrv.int", sys_dir / "UrGLDrv.int")
            user_src = src_dir / "System/User.ini"
            if not user_src.is_file():
                user_src = src_dir / "System/DefUser.ini"
            shutil.copy2(user_src, sys_dir / "User.ini")
            ini_src = src_dir / "System/Default.ini"
            if not ini_src.is_file():
                ini_src = src_dir / "System/UnrealTournament.ini"
            ini_dst = sys_dir / "UnrealTournament.ini"
            shutil.copy2(ini_src, ini_dst)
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
        log_path.unlink(missing_ok=True)
        for old_shot in out_dir.glob(f"{renderer}_shot*"):
            old_shot.unlink(missing_ok=True)
        runlog = out_dir / f"{renderer}_run.log"
        actions_json = out_dir / f"{renderer}_actions.json"
        actions_json.write_text(json.dumps(actions))
        drv = out_dir / f"{renderer}_drv.py"
        drv.write_text(f"""
import json, os, signal, subprocess, time
from pathlib import Path

sys_dir = Path({str(sys_dir)!r})
log_path = Path({str(log_path)!r})
actions = json.loads(Path({str(actions_json)!r}).read_text())
markers = {ready_markers!r}

cmd = [
    "env",
    "LD_PRELOAD={shim_so}",
    "AB_DUMP_DIR={dump_dir}",
    "AB_DUMP_FRAMES={dump_frame if dump_frame > 0 else ''}",
    "AB_EXIT_FRAME=0",
    "AB_WIDTH={width}",
    "AB_HEIGHT={height}",
] + {game_cmd!r}

p = subprocess.Popen(cmd, cwd=str(sys_dir))
deadline = time.monotonic() + 12.0
while time.monotonic() < deadline and p.poll() is None:
    if log_path.is_file():
        t = log_path.read_text(encoding="latin-1", errors="replace")
        if any(m in t for m in markers):
            break
    time.sleep(0.1)
time.sleep(0.8)

def focus():
    try:
        wins = subprocess.check_output(["xdotool", "search", "--onlyvisible", "--name", ".*"],
                                       text=True, stderr=subprocess.DEVNULL).strip().splitlines()
        for w in wins:
            subprocess.run(["xdotool", "windowfocus", "--sync", w], check=False)
    except Exception:
        pass

focus()
for act in actions:
    if p.poll() is not None:
        break
    if "exec" in act:
        (sys_dir / "step_cmd.txt").write_text(act["exec"], encoding="latin-1")
        focus()
        subprocess.run(["xdotool", "key", "F8"], check=False)
    if "key" in act:
        focus()
        subprocess.run(["xdotool", "key", act["key"]], check=False)
    if "wait_log" in act:
        wmark = act["wait_log"]
        d2 = time.monotonic() + float(act.get("timeout", 8.0))
        while time.monotonic() < d2 and p.poll() is None:
            if log_path.is_file() and wmark in log_path.read_text(encoding="latin-1", errors="replace"):
                break
            time.sleep(0.1)
    if "wait" in act:
        time.sleep(float(act["wait"]))

if p.poll() is None:
    p.send_signal(signal.SIGINT)
    try:
        p.wait(timeout=6.0)
    except subprocess.TimeoutExpired:
        p.kill()
        p.wait()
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
            "python3", str(drv),
        ]
        with open(runlog, "wb") as rl:
            proc = subprocess.Popen(full_cmd, cwd=str(sys_dir), env=env, stdout=rl, stderr=subprocess.STDOUT)
            try:
                rc = proc.wait(timeout=timeout_s)
            except subprocess.TimeoutExpired:
                proc.send_signal(signal.SIGTERM)
                try:
                    rc = proc.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    rc = proc.wait()

        if demo_out is not None:
            demo_out.parent.mkdir(parents=True, exist_ok=True)
            candidates = list((sb / "game/Demos").glob("*.demo4")) + list(sys_dir.glob("*.dem"))
            if candidates:
                shutil.copy2(candidates[0], demo_out)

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
        elif dump_frame > 0 and (dump_dir / f"frame_{dump_frame:04d}.ppm").is_file():
            shot_img = dump_dir / f"frame_{dump_frame:04d}.ppm"

        log_txt = log_path.read_text(encoding="latin-1", errors="replace") if log_path.is_file() else ""
        run_txt = runlog.read_text(encoding="latin-1", errors="replace") if runlog.is_file() else ""
        gl_errors: list[str] = []
        if renderer == "urgl":
            err_re = re.compile(
                r"UrGLDrv:.*(GL debug|GL error|failed|shader compile|shader link|error|incomplete|unavailable|unsupported|cannot|missing|required)",
                re.I,
            )
            gl_errors = [l.strip() for l in log_txt.splitlines() if err_re.search(l)]
        crash_re = re.compile(r"(Segmentation fault|Assertion failed|Signal: SIGSEGV|Critical:|Developer Backtrace:)", re.I)
        crashes = [l.strip() for l in (log_txt + "\n" + run_txt).splitlines() if crash_re.search(l)]
        return {
            "renderer": renderer,
            "rc": rc,
            "img": str(shot_img) if shot_img else None,
            "gl_errors": gl_errors,
            "crashes": crashes,
            "log": str(log_path),
        }
    finally:
        shutil.rmtree(sb, ignore_errors=True)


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

    if not demo_path.is_file():
        rec_cmds = f"{rec_extra_cmds}\ndemorec {demo_name}\n" if rec_extra_cmds else f"demorec {demo_name}\n"
        rec_acts = [
            {"exec": rec_cmds, "wait": 2.5},
            {"exec": "stopdemo\n", "wait": 0.4},
        ]
        run_gamescope_script(game, "stock", "parity", build_dir, shim_so, rec_url,
                             rec_acts, sdir / "rec", f"rec_{name}", demo_out=demo_path, timeout_s=30)

    if not demo_path.is_file():
        return {"scene": name, "error": "demo recording failed"}

    play_cmd = f"demoplay {demo_name}?loop\n" if game == "ut2004" else f"demoplay {demo_name}\n"
    wait_marker = "Demo playback" if game == "ut2004" else "Shut down moving brush tracker for Level CityIntro"
    play_acts: list[dict[str, Any]] = [
        {"exec": play_cmd, "wait_log": wait_marker, "timeout": 10.0, "wait": 1.2 if game == "ut99" else 0.8},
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

    cmp_res = None
    if res_s["img"] and res_u["img"]:
        cmp_res = ab.compare_images(Path(res_s["img"]), Path(res_u["img"]), sdir, name)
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
    cmp_res = None
    if res_s["img"] and res_u["img"]:
        cmp_res = ab.compare_images(Path(res_s["img"]), Path(res_u["img"]), sdir, name)
    return {"scene": name, "game": game, "stock": res_s, "urgl": res_u, "diff": cmp_res}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--build-dir", type=Path, default=ab.REPO_ROOT / "build")
    ap.add_argument("--out-dir", type=Path, required=True)
    ap.add_argument("--game", choices=["all", "ut2004", "ut99"], default="all")
    ap.add_argument("--filter", type=str, default="")
    args = ap.parse_args()

    args.out_dir.mkdir(parents=True, exist_ok=True)
    demos_dir = args.out_dir / "demos"
    demos_dir.mkdir(exist_ok=True)
    shim_so = args.out_dir / "ab_capture_shim.so"
    ab.compile_shim(shim_so)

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

    results: list[dict[str, Any]] = []
    if args.game in ("all", "ut2004"):
        for name, url, rec_c, play_c in ut2004_demos:
            if args.filter and args.filter.lower() not in name.lower():
                continue
            r = run_demo_pair(name, "ut2004", url, rec_c, play_c, args.build_dir, shim_so, args.out_dir, demos_dir)
            d = r.get("diff")
            u = r.get("urgl", {})
            if d:
                print(f"[{name:24s}] SSIM={d['ssim']:.4f}  PSNR={d['psnr_db']:5.2f}dB  mean={d['mean_delta']:5.2f}  "
                      f"max={d['max_delta']:5.1f}  >24={d['pct_gt24']:5.2f}%  luma={d['mean_luma_stock']:.1f}/{d['mean_luma_urgl']:.1f}  "
                      f"glErr={len(u.get('gl_errors',[]))} crash={len(u.get('crashes',[]))}", flush=True)
            else:
                print(f"[{name:24s}] ERROR/MISSING: {r.get('error')} stock={bool(r.get('stock',{}).get('img'))} urgl={bool(u.get('img'))}", flush=True)
            results.append(r)
        for name, url, acts in ut2004_scripted:
            if args.filter and args.filter.lower() not in name.lower():
                continue
            r = run_scripted_pair(name, "ut2004", url, acts, args.build_dir, shim_so, args.out_dir)
            d = r.get("diff")
            u = r.get("urgl", {})
            if d:
                print(f"[{name:24s}] SSIM={d['ssim']:.4f}  PSNR={d['psnr_db']:5.2f}dB  mean={d['mean_delta']:5.2f}  "
                      f"max={d['max_delta']:5.1f}  >24={d['pct_gt24']:5.2f}%  luma={d['mean_luma_stock']:.1f}/{d['mean_luma_urgl']:.1f}  "
                      f"glErr={len(u.get('gl_errors',[]))} crash={len(u.get('crashes',[]))}", flush=True)
            else:
                print(f"[{name:24s}] ERROR/MISSING stock={bool(r.get('stock',{}).get('img'))} urgl={bool(u.get('img'))}", flush=True)
            results.append(r)

    if args.game in ("all", "ut99"):
        for name, url, rec_c, play_c in ut99_demos:
            if args.filter and args.filter.lower() not in name.lower():
                continue
            r = run_demo_pair(name, "ut99", url, rec_c, play_c, args.build_dir, shim_so, args.out_dir, demos_dir)
            d = r.get("diff")
            u = r.get("urgl", {})
            if d:
                print(f"[{name:24s}] SSIM={d['ssim']:.4f}  PSNR={d['psnr_db']:5.2f}dB  mean={d['mean_delta']:5.2f}  "
                      f"max={d['max_delta']:5.1f}  >24={d['pct_gt24']:5.2f}%  luma={d['mean_luma_stock']:.1f}/{d['mean_luma_urgl']:.1f}  "
                      f"glErr={len(u.get('gl_errors',[]))} crash={len(u.get('crashes',[]))}", flush=True)
            else:
                print(f"[{name:24s}] ERROR/MISSING: {r.get('error')} stock={bool(r.get('stock',{}).get('img'))} urgl={bool(u.get('img'))}", flush=True)
            results.append(r)
        for name, url, acts in ut99_scripted:
            if args.filter and args.filter.lower() not in name.lower():
                continue
            r = run_scripted_pair(name, "ut99", url, acts, args.build_dir, shim_so, args.out_dir)
            d = r.get("diff")
            u = r.get("urgl", {})
            if d:
                print(f"[{name:24s}] SSIM={d['ssim']:.4f}  PSNR={d['psnr_db']:5.2f}dB  mean={d['mean_delta']:5.2f}  "
                      f"max={d['max_delta']:5.1f}  >24={d['pct_gt24']:5.2f}%  luma={d['mean_luma_stock']:.1f}/{d['mean_luma_urgl']:.1f}  "
                      f"glErr={len(u.get('gl_errors',[]))} crash={len(u.get('crashes',[]))}", flush=True)
            else:
                print(f"[{name:24s}] ERROR/MISSING stock={bool(r.get('stock',{}).get('img'))} urgl={bool(u.get('img'))}", flush=True)
            results.append(r)

    summary_path = args.out_dir / "ab_deterministic_summary.json"
    summary_path.write_text(json.dumps(results, indent=2))
    print(f"\nSaved deterministic A/B summary to {summary_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
