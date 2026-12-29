#!/usr/bin/env python3
"""
Automated offscreen head-to-head visual A/B and frame-pacing harness for
UrGLDrv vs Epic's stock OpenGLDrv across UT2004 (v3374) and UT99 (v469f).

All runs execute inside bwrap read-only sandboxes under gamescope --backend headless
with WAYLAND_DISPLAY unset, -nohomedir, and URGL_GL_DEBUG=1. Live game installs
are never modified.
"""

from __future__ import annotations

import argparse
import csv
import ctypes
import json
import math
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
from contextlib import contextmanager, suppress
from dataclasses import dataclass
from pathlib import Path
from typing import Any

import numpy as np
from PIL import Image, ImageDraw

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_UT2004_DIR = Path(os.environ.get("UT2004_SYSTEM_DIR", str(Path.home() / "Games/ut2004-3374"))).resolve()
DEFAULT_UT99_DIR = Path(os.environ.get("UT99_SYSTEM_DIR", str(Path.home() / "Games/ut99-469"))).resolve()


@dataclass
class SceneSpec:
    name: str
    game: str  # "ut2004" or "ut99"
    url: str
    extra_args: list[str]
    dump_frame: int = 45
    exit_frame: int = 50
    width: int = 1280
    height: int = 720
    user_ini_extra: str = ""
    exec_script: str = ""


UT2004_SCENES: list[SceneSpec] = [
    SceneSpec("ut2004_DM-Rankin", "ut2004", "DM-Rankin?spectatoronly=1?numbots=0", [], 35, 40),
    SceneSpec("ut2004_ONS-Torlan", "ut2004", "ONS-Torlan?spectatoronly=1?numbots=0", [], 35, 40),
    SceneSpec("ut2004_DM-Deck17", "ut2004", "DM-Deck17?spectatoronly=1?numbots=0", [], 35, 40),
    SceneSpec("ut2004_CTF-FaceClassic", "ut2004", "CTF-FaceClassic?spectatoronly=1?numbots=0", [], 35, 40),
    SceneSpec("ut2004_DM-Antalus", "ut2004", "DM-Antalus?spectatoronly=1?numbots=0", [], 35, 40),
    SceneSpec("ut2004_AS-MotherShip", "ut2004", "AS-MotherShip?spectatoronly=1?numbots=0", [], 35, 40),
    SceneSpec("ut2004_DM-Curse4", "ut2004", "DM-Curse4?spectatoronly=1?numbots=0", [], 35, 40),
    SceneSpec("ut2004_BR-Anubis", "ut2004", "BR-Anubis?spectatoronly=1?numbots=0", [], 35, 40),
    SceneSpec("ut2004_1stPerson_Weapon", "ut2004", "DM-Rankin?numbots=0", [], 40, 45),
    SceneSpec("ut2004_MainMenu", "ut2004", "", [], 45, 50),
]

UT99_SCENES: list[SceneSpec] = [
    SceneSpec("ut99_DM-Deck16", "ut99", "DM-Deck16][?spectatoronly=1?numbots=0", [], 35, 40),
    SceneSpec("ut99_CTF-Face", "ut99", "CTF-Face?spectatoronly=1?numbots=0", [], 35, 40),
    SceneSpec("ut99_DM-Fractal", "ut99", "DM-Fractal?spectatoronly=1?numbots=0", [], 35, 40),
    SceneSpec("ut99_CTF-Coret", "ut99", "CTF-Coret?spectatoronly=1?numbots=0", [], 35, 40),
    SceneSpec("ut99_DM-Gothic", "ut99", "DM-Gothic?spectatoronly=1?numbots=0", [], 35, 40),
    SceneSpec("ut99_DM-Morpheus", "ut99", "DM-Morpheus?spectatoronly=1?numbots=0", [], 35, 40),
    SceneSpec("ut99_CityIntro", "ut99", "CityIntro", [], 35, 40),
    SceneSpec("ut99_1stPerson_Weapon", "ut99", "DM-Deck16][?numbots=0", [], 35, 40),
]


def record_game_exit(command: list[str]) -> list[str]:
    # gamescope can exit successfully even when the application it launched failed.
    return ["sh", "-c", '"$@"; rc=$?; printf "\\nharness game exit: %s\\n" "$rc"; exit "$rc"',
            "harness", *command]


def game_exit_status(wrapper_rc: int, run_log: str, shutdown_requested: bool = False) -> int:
    exits = re.findall(r"^harness game exit: (\d+)$", run_log, re.M)
    if wrapper_rc and not (shutdown_requested and wrapper_rc in (130, -signal.SIGINT)):
        return wrapper_rc
    return int(exits[-1]) if exits else 1


@contextmanager
def game_sandbox(prefix: str):
    def terminate(signum, frame):
        raise SystemExit(128 + signum)

    main_thread = threading.current_thread() is threading.main_thread()
    if main_thread:
        previous = signal.signal(signal.SIGTERM, terminate)
    try:
        with tempfile.TemporaryDirectory(prefix=prefix) as directory:
            yield Path(directory)
    finally:
        if main_thread:
            signal.signal(signal.SIGTERM, previous)


def launch_game(command: list[str], sys_dir: Path, env: dict[str, str], runlog: Path,
                timeout_s: float, shutdown_timeout_s: float = 4) -> int:
    # An exception inside Popen can lose the only handle to the new group.
    pending = []

    def defer(signum, frame):
        pending.append(signum)

    # Adopt orphaned grandchildren on Linux so we can reap our group even if its wrapper exits first.
    prctl = ctypes.CDLL(None).prctl
    set_subreaper, get_subreaper = 36, 37
    previous = ctypes.c_int()
    if prctl(get_subreaper, ctypes.byref(previous), 0, 0, 0) or prctl(set_subreaper, 1, 0, 0, 0):
        raise RuntimeError("Could not enable child reaping")
    try:
        with open(runlog, "wb") as rl:
            handlers = {}
            if threading.current_thread() is threading.main_thread():
                for sig in (signal.SIGINT, signal.SIGTERM):
                    handlers[sig] = signal.signal(sig, defer)
            try:
                proc = subprocess.Popen(command, cwd=str(sys_dir), env=env, stdout=rl,
                                        stderr=subprocess.STDOUT, start_new_session=True)
            finally:
                for sig, handler in handlers.items():
                    signal.signal(sig, handler)
            if pending:
                wait_for_game(proc, 0, shutdown_timeout_s)
                raise SystemExit(128 + pending[0])
            return wait_for_game(proc, timeout_s, shutdown_timeout_s)
    finally:
        prctl(set_subreaper, previous.value, 0, 0, 0)


def wait_for_game(proc: subprocess.Popen, timeout_s: float, shutdown_timeout_s: float = 4) -> int:
    group = False
    if isinstance(proc.pid, int) and proc.pid > 1:
        with suppress(ProcessLookupError):
            group = os.getpgid(proc.pid) == proc.pid
    try:
        return proc.wait(timeout=timeout_s)
    except subprocess.TimeoutExpired:
        return 124
    finally:
        if proc.returncode is None:
            if group:
                with suppress(ProcessLookupError):
                    os.killpg(proc.pid, signal.SIGTERM)
            else:
                proc.terminate()
            try:
                proc.wait(timeout=shutdown_timeout_s)
            except subprocess.TimeoutExpired:
                if group:
                    with suppress(ProcessLookupError):
                        os.killpg(proc.pid, signal.SIGKILL)
                else:
                    proc.kill()
                proc.wait()
        if group:
            # Only touch children in this launch's private process group.
            with suppress(ChildProcessError):
                while True:
                    pid, _ = os.waitpid(-proc.pid, os.WNOHANG)
                    if not pid:
                        with suppress(ProcessLookupError):
                            os.killpg(proc.pid, signal.SIGKILL)
                        os.waitpid(-proc.pid, 0)


def collect_run_errors(log: str, run_log: str, renderer: str) -> tuple[list[str], list[str]]:
    lines = (log + "\n" + run_log).splitlines()
    gl_re = re.compile(r"\b(?:OpenGL|GL) error\b", re.I)
    urgl_re = re.compile(
        r"UrGLDrv:.*(?:GL debug|failed|shader compile|shader link|error|incomplete|unavailable|unsupported|"
        r"cannot|missing|required|exception during|skipped|ResizeViewport returned 0|could not restore|"
        r"not available|not supported|no usable|incompatible|null window|has no window|invalid INI|"
        r"combiner tree exceeds|differs from original|the rest are ignored|requires non-empty alpha)",
        re.I,
    )
    crash_re = re.compile(r"Segmentation fault|Assertion failed|Signal: SIGSEGV|Critical:|Developer Backtrace:", re.I)
    gl_errors = [line.strip() for line in lines
                 if gl_re.search(line) or (renderer == "urgl" and urgl_re.search(line))]
    crashes = [line.strip() for line in lines if crash_re.search(line)]
    return gl_errors, crashes


def renderer_failure(log: str, renderer: str) -> str | None:
    if not log.strip():
        return "missing or empty engine log"
    if renderer == "urgl":
        if "UrGLDrv: GL_VERSION" not in log:
            return "missing UrGLDrv: GL_VERSION in engine log"
    else:
        after_init = log.partition("Initializing OpenGLDrv...")[2]
        if "UrGLDrv: Init" in log or not re.search(r"^(?:Log: |Warning: )?GL_RENDERER\s*:", after_init, re.M):
            return "stock OpenGLDrv startup not confirmed in engine log"
    return None


def capture_failure(filename: str | None) -> str | None:
    if not filename or not Path(filename).is_file():
        return f"missing screenshot: {filename}" if filename else "missing screenshot"
    try:
        with Image.open(filename) as image:
            if not image.convert("RGB").getbbox():
                return f"black screenshot: {filename}"
    except (OSError, ValueError, Image.DecompressionBombError) as exc:
        return f"unreadable screenshot {filename}: {exc}"
    return None


def run_failures(run: dict[str, Any], captures: tuple[str | None, ...] = ()) -> list[str]:
    failures = []
    if run.get("exit_frame", 0) > 0 and not run.get("frame_complete"):
        failures.append(f"did not reach exit frame {run['exit_frame']}")
    if run["rc"] and not (run.get("frame_complete") and run["rc"] in (130, -signal.SIGINT)):
        failure = f"exit code {run['rc']}"
        if run.get("run_log"):
            failure += f" (see {run['run_log']})"
        failures.append(failure)
    for key in ("renderer_failure", "recording_failure", "travel_failure"):
        if run.get(key):
            failures.append(run[key])
    for key, label in (("crashes", "crash"), ("gl_errors", "GL error")):
        if run[key]:
            detail = run[key][0] if isinstance(run[key], list) else f"{run[key]} logged"
            failures.append(f"{label}: {detail}")
    for filename in captures:
        if failure := capture_failure(filename):
            failures.append(failure)
    return failures


def compare_captures(stock: str | None, urgl: str | None, out_dir: Path, scene: str) -> dict[str, Any] | None:
    if stock and urgl:
        try:
            return compare_images(Path(stock), Path(urgl), out_dir, scene)
        except (OSError, ValueError, Image.DecompressionBombError) as exc:
            print(f"FAIL [{scene}]: comparison failed: {exc}", file=sys.stderr)
    return None


def report_scene_failures(results: list[dict[str, Any]], image_key: str, *, urgl_only: bool = False) -> int:
    if not results:
        print("No scenes matched filter.", file=sys.stderr)
        return 2
    failed = False
    for scene in results:
        name = scene["scene"]
        if scene.get("error"):
            print(f"FAIL [{name}]: {scene['error']}", file=sys.stderr)
            failed = True
            continue
        renderers = ("urgl",) if urgl_only else ("stock", "urgl")
        for renderer in renderers:
            run = scene[renderer]
            for failure in run_failures(run, (run[image_key],)):
                print(f"FAIL [{name}/{renderer}]: {failure}", file=sys.stderr)
                failed = True
        if not urgl_only and scene["diff"] is None:
            print(f"FAIL [{name}]: comparison missing", file=sys.stderr)
            failed = True
    return int(failed)


def compile_shim(out_so: Path) -> None:
    src = REPO_ROOT / "scripts/ab_capture_shim.c"
    ver = REPO_ROOT / "scripts/ab_capture_shim.map"
    cmd = [
        "gcc",
        "-shared",
        "-fPIC",
        "-O2",
        f"-Wl,--version-script={ver}",
        "-o",
        str(out_so),
        str(src),
        "-ldl",
    ]
    subprocess.run(cmd, check=True)


def valid_demo(path: Path) -> bool:
    return not path.parent.is_symlink() and not path.is_symlink() and path.is_file() and path.stat().st_size > 0


def private_file(path: Path) -> Path:
    if path.parent.is_symlink():
        raise ValueError(f"Linked sandbox directory: {path.parent}")
    if path.is_symlink():
        path.unlink()
    return path


def sandbox_shim(shim_so: Path, sb: Path) -> str:
    dest = private_file(sb / "ab_capture_shim.so")
    shutil.copy2(shim_so, dest)
    # ld.so cannot escape separators, even if TMPDIR itself contains one.
    return "../../ab_capture_shim.so" if re.search(r"[:\s]", str(dest)) else str(dest)


def prepare_game_sandbox(src_dir: Path, sb: Path) -> None:
    for sub in ("game", "game/System", "game/Demos", "game/Cache", "game/Save", "game/Logs", "game/ScreenShots",
                "home", "xdg-config", "xdg-data", "out"):
        if (sb / sub).is_symlink():
            raise ValueError(f"Linked sandbox directory: {sb / sub}")
        (sb / sub).mkdir(parents=True, exist_ok=True)
    for item in src_dir.iterdir():
        if (item.name in ("System", "Demos", "Cache", "Save", "Logs", "ScreenShots")
                or item.suffix.lower() in (".dem", ".demo4")):
            continue
        os.symlink(item, sb / "game" / item.name)
    for item in (src_dir / "System").iterdir():
        name = item.name
        if name in ("UT2004", "ut2004-bin", "ut2004-bin-amd64", "ut-bin", "ut-bin-amd64",
                    "ut2004-sandbox", "ut-bin-sandbox", "UrGLDrv.so", "UrGLDrv.int"):
            continue
        if (name.endswith((".ini", ".log", ".ucl")) or item.suffix.lower() in (".dem", ".demo4")
                or name.lower() in ("ab_exec.txt", "step_cmd.txt")):
            continue
        os.symlink(item, sb / "game/System" / name)
    for pattern in ("*.ucl", "*.ini"):
        for item in (src_dir / "System").glob(pattern):
            if not item.is_file():
                continue
            if item.name in ("Running.ini", "Detected.ini", "UT2004.ini", "UnrealTournament.ini", "User.ini"):
                continue
            shutil.copy2(item, private_file(sb / "game/System" / item.name), follow_symlinks=True)


def set_ini_key(text: str, section: str, key: str, value: str) -> str:
    sec_re = re.compile(rf"(?m)^\[{re.escape(section)}\]\r?$")
    m = sec_re.search(text)
    if not m:
        if text and not text.endswith("\n"):
            text += "\n"
        return text + f"\n[{section}]\n{key}={value}\n"
    start = m.end()
    next_sec = re.search(r"(?m)^\[[^\]]+\]\r?$", text[start:])
    end = start + next_sec.start() if next_sec else len(text)
    body = text[start:end]
    key_re = re.compile(rf"(?mi)^{re.escape(key)}=.*$")
    if key_re.search(body):
        body = key_re.sub(f"{key}={value}", body, count=1)
    else:
        if not body.startswith("\n"):
            body = "\n" + body
        if not body.endswith("\n"):
            body += "\n"
        body += f"{key}={value}\n"
    return text[:start] + body + text[end:]


def urgl_env_for_preset(preset: str) -> dict[str, str]:
    if preset == "parity":
        return {
            "URGL_GL_DEBUG": "1",
            "URGL_SIDECAR_PBR": "0",
            "URGL_SIDECAR_DIFFUSE": "0",
            "URGL_MSAA": "0",
            "URGL_BLOOM": "0",
            "URGL_TONEMAP": "0",
            "URGL_EXPOSURE": "1.0",
            "URGL_SOFT_PARTICLES": "0",
            "URGL_GTAO": "0",
            "URGL_SSR": "0",
            "URGL_FXAA": "0",
            "URGL_SHARPEN": "0.0",
            "URGL_AMBIENT_IBL": "0",
            "URGL_BICUBIC_LIGHTMAPS": "0",
            "URGL_ANISOTROPY": "1",
            "URGL_VSYNC": "0",
        }
    if preset == "fast":
        return {
            "URGL_GL_DEBUG": "1",
            "URGL_SIDECAR_PBR": "0",
            "URGL_SIDECAR_DIFFUSE": "0",
            "URGL_MSAA": "0",
            "URGL_BLOOM": "0",
            "URGL_TONEMAP": "0",
            "URGL_SOFT_PARTICLES": "0",
            "URGL_GTAO": "0",
            "URGL_SSR": "0",
            "URGL_FXAA": "0",
            "URGL_SHARPEN": "0.0",
            "URGL_AMBIENT_IBL": "0",
            "URGL_ANISOTROPY": "8",
            "URGL_VSYNC": "0",
        }
    if preset == "modern":
        return {
            "URGL_GL_DEBUG": "1",
            "URGL_SIDECAR_PBR": "1",
            "URGL_SIDECAR_DIFFUSE": "1",
            "URGL_MSAA": "4",
            "URGL_BLOOM": "1",
            "URGL_TONEMAP": "1",
            "URGL_EXPOSURE": "1.0",
            "URGL_SOFT_PARTICLES": "1",
            "URGL_GTAO": "1",
            "URGL_SSR": "1",
            "URGL_FXAA": "0",
            "URGL_SHARPEN": "0.25",
            "URGL_ANISOTROPY": "16",
            "URGL_VSYNC": "0",
        }
    raise ValueError(f"Unknown preset: {preset}")


def run_single(
    scene: SceneSpec,
    renderer: str,  # "stock" or "urgl"
    preset: str,
    build_dir: Path,
    shim_so: Path,
    ut2004_dir: Path,
    ut99_dir: Path,
    out_dir: Path,
    timeout_s: int = 35,
    extra_env: dict[str, str] | None = None,
) -> dict[str, Any]:
    src_dir = ut2004_dir if scene.game == "ut2004" else ut99_dir
    out_dir = out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    with game_sandbox(f"urgl-ab-{scene.name}-{renderer}-") as sb:
        prepare_game_sandbox(src_dir, sb)
        sys_dir = sb / "game/System"
        if scene.game == "ut2004":
            src_bin = src_dir / "System/UT2004"
            if not src_bin.is_file():
                src_bin = src_dir / "System/ut2004-bin-amd64"
            dst_bin = sys_dir / "ut2004-sandbox"
            shutil.copy2(src_bin, private_file(dst_bin), follow_symlinks=True)
            dst_bin.chmod(0o755)
            shutil.copy2(build_dir / "UrGLDrv.so", private_file(sys_dir / "UrGLDrv.so"))
            shutil.copy2(REPO_ROOT / "System/UrGLDrv.int", private_file(sys_dir / "UrGLDrv.int"))
            if (src_dir / "System/User.ini").is_file():
                shutil.copy2(src_dir / "System/User.ini", private_file(sys_dir / "User.ini"))
            ini_src = src_dir / "System/UT2004.ini"
            if not ini_src.is_file():
                ini_src = src_dir / "System/Default.ini"
            ini_dst = sys_dir / "UT2004.ini"
            shutil.copy2(ini_src, private_file(ini_dst))
            txt = ini_dst.read_text(encoding="latin-1")
            rdev = "OpenGLDrv.OpenGLRenderDevice" if renderer == "stock" else "UrGLDrv.UrGLRenderDevice"
            txt = set_ini_key(txt, "Engine.Engine", "RenderDevice", rdev)
            txt = set_ini_key(txt, "SDLDrv.SDLClient", "StartupFullscreen", "False")
            txt = set_ini_key(txt, "SDLDrv.SDLClient", "WindowedViewportX", str(scene.width))
            txt = set_ini_key(txt, "SDLDrv.SDLClient", "WindowedViewportY", str(scene.height))
            txt = set_ini_key(txt, "SDLDrv.SDLClient", "Brightness", "0.500000")
            txt = set_ini_key(txt, "SDLDrv.SDLClient", "Contrast", "0.500000")
            txt = set_ini_key(txt, "SDLDrv.SDLClient", "Gamma", "1.000000")
            txt = set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "UseVSync", "False")
            txt = set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "MaxAnisotropy", "1" if preset == "parity" else "16")
            txt = set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "DetailTextures", "True")
            txt = set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "UseTrilinear", "True")
            txt = set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "ReduceMouseLag", "False")
            if renderer == "urgl" and preset == "parity":
                txt = set_ini_key(txt, "UrGLDrv.UrGLRenderDevice", "UseVSync", "False")
                txt = set_ini_key(txt, "UrGLDrv.UrGLRenderDevice", "SidecarPBR", "False")
                txt = set_ini_key(txt, "UrGLDrv.UrGLRenderDevice", "SidecarDiffuse", "False")
                txt = set_ini_key(txt, "UrGLDrv.UrGLRenderDevice", "MSAA", "0")
                txt = set_ini_key(txt, "UrGLDrv.UrGLRenderDevice", "Bloom", "False")
                txt = set_ini_key(txt, "UrGLDrv.UrGLRenderDevice", "ToneMap", "0")
                txt = set_ini_key(txt, "UrGLDrv.UrGLRenderDevice", "Anisotropy", "1")
                txt = set_ini_key(txt, "UrGLDrv.UrGLRenderDevice", "BicubicLightmaps", "False")
            ini_dst.write_text(txt, encoding="latin-1")
            if scene.exec_script:
                private_file(sys_dir / "ab_exec.txt").write_text(scene.exec_script, encoding="latin-1")
            log_path = out_dir / f"{renderer}.log"
            game_cmd = ["./ut2004-sandbox"]
            if scene.url:
                game_cmd.append(scene.url)
            game_cmd += list(scene.extra_args)
            if scene.exec_script:
                game_cmd.append("-exec=ab_exec.txt")
            game_cmd += [
                "-nohomedir", "-nosound", "-forcelogflush",
                "-ini=UT2004.ini", "-userini=User.ini", f"-log={log_path}",
            ]
        else:
            src_bin = src_dir / "System/ut-bin-amd64"
            dst_bin = sys_dir / "ut-bin-sandbox"
            shutil.copy2(src_bin, private_file(dst_bin), follow_symlinks=True)
            dst_bin.chmod(0o755)
            shutil.copy2(build_dir / "ut99/UrGLDrv.so", private_file(sys_dir / "UrGLDrv.so"))
            shutil.copy2(REPO_ROOT / "System/ut99/UrGLDrv.int", private_file(sys_dir / "UrGLDrv.int"))
            if (src_dir / "System/User.ini").is_file():
                shutil.copy2(src_dir / "System/User.ini", private_file(sys_dir / "User.ini"))
            elif (src_dir / "System/DefUser.ini").is_file():
                shutil.copy2(src_dir / "System/DefUser.ini", private_file(sys_dir / "User.ini"))
            ini_src = src_dir / "System/Default.ini"
            if not ini_src.is_file():
                ini_src = src_dir / "System/UnrealTournament.ini"
            ini_dst = sys_dir / "UnrealTournament.ini"
            shutil.copy2(ini_src, private_file(ini_dst))
            txt = ini_dst.read_text(encoding="latin-1")
            rdev = "OpenGLDrv.OpenGLRenderDevice" if renderer == "stock" else "UrGLDrv.UrGLRenderDevice"
            txt = set_ini_key(txt, "FirstRun", "FirstRun", "469")
            txt = set_ini_key(txt, "Engine.Engine", "GameRenderDevice", rdev)
            txt = set_ini_key(txt, "Engine.Engine", "WindowedRenderDevice", rdev)
            txt = set_ini_key(txt, "Engine.Engine", "RenderDevice", rdev)
            txt = set_ini_key(txt, "Engine.Engine", "ViewportManager", "SDLDrv.SDLClient")
            txt = set_ini_key(txt, "Engine.Engine", "AudioDevice", "ALAudio.ALAudioSubsystem")
            txt = set_ini_key(txt, "SDLDrv.SDLClient", "StartupFullscreen", "False")
            txt = set_ini_key(txt, "SDLDrv.SDLClient", "WindowedViewportX", str(scene.width))
            txt = set_ini_key(txt, "SDLDrv.SDLClient", "WindowedViewportY", str(scene.height))
            txt = set_ini_key(txt, "SDLDrv.SDLClient", "Brightness", "0.500000")
            txt = set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "SwapInterval", "0")
            txt = set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "MaxAnisotropy", "1" if preset == "parity" else "16")
            txt = set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "DetailTextures", "True")
            txt = set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "UseTrilinear", "True")
            txt = set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "UseAA", "False")
            txt = set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "NumAASamples", "1")
            txt = set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "UseS3TC", "True")
            txt = set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "UsePrecache", "False")
            txt = set_ini_key(txt, "OpenGLDrv.OpenGLRenderDevice", "FrameRateLimit", "0")
            ini_dst.write_text(txt, encoding="latin-1")
            log_path = out_dir / f"{renderer}.log"
            game_cmd = ["./ut-bin-sandbox"]
            if scene.url:
                game_cmd.append(scene.url)
            game_cmd += list(scene.extra_args)
            game_cmd += [
                "-nohomedir", "-nosound", "-forcelogflush",
                "-ini=UnrealTournament.ini", "-userini=User.ini", f"-log={log_path}",
            ]

        timing_csv = out_dir / f"{renderer}_timing.csv"
        mem_csv = out_dir / f"{renderer}_mem.csv"
        dump_dir = out_dir / f"{renderer}_frames"
        dump_dir.mkdir(parents=True, exist_ok=True)
        ppm_path = dump_dir / f"frame_{scene.dump_frame:04d}.ppm"
        for old_output in (ppm_path, log_path, timing_csv, mem_csv):
            old_output.unlink(missing_ok=True)
        runlog = out_dir / f"{renderer}_run.log"

        env = os.environ.copy()
        env.pop("WAYLAND_DISPLAY", None)
        env.pop("DISPLAY", None)
        env.pop("LD_PRELOAD", None)
        env["HOME"] = str(sb / "home")
        env["XDG_CONFIG_HOME"] = str(sb / "xdg-config")
        env["XDG_DATA_HOME"] = str(sb / "xdg-data")
        if renderer == "urgl":
            env.update(urgl_env_for_preset(preset))
        if extra_env:
            env.update(extra_env)

        exit_marker = sb / "exit_frame"
        shim_env = [
            "env",
            f"LD_PRELOAD={sandbox_shim(shim_so, sb)}",
            f"AB_TIMING_CSV={timing_csv}",
            f"AB_MEM_CSV={mem_csv}",
            f"AB_DUMP_DIR={dump_dir}",
            f"AB_DUMP_FRAMES={scene.dump_frame if scene.dump_frame > 0 else ''}",
            f"AB_EXIT_FRAME={scene.exit_frame}",
            f"AB_EXIT_MARKER={exit_marker}",
            f"AB_WIDTH={scene.width}",
            f"AB_HEIGHT={scene.height}",
        ]

        full_cmd = [
            "gamescope", "--backend", "headless",
            "-W", str(scene.width), "-H", str(scene.height), "--",
            "bwrap", "--dev-bind", "/", "/",
            "--ro-bind", str(src_dir), str(src_dir),
            "--die-with-parent", "--",
        ] + record_game_exit(shim_env + game_cmd)

        t0 = time.monotonic()
        rc = launch_game(full_cmd, sys_dir, env, runlog, timeout_s)
        elapsed = time.monotonic() - t0

        log_txt = log_path.read_text(encoding="latin-1", errors="replace") if log_path.is_file() else ""
        run_txt = runlog.read_text(encoding="latin-1", errors="replace") if runlog.is_file() else ""
        gl_errors, crashes = collect_run_errors(log_txt, run_txt, renderer)

        frame_complete = (scene.exit_frame > 0 and exit_marker.is_file()
                          and exit_marker.read_bytes().strip() == str(scene.exit_frame).encode())
        timing_stats = summarize_timing(timing_csv)
        mem_stats = summarize_mem(mem_csv)
        return {
            "renderer": renderer,
            "renderer_failure": renderer_failure(log_txt, renderer),
            "rc": game_exit_status(rc, run_txt, frame_complete),
            "exit_frame": scene.exit_frame,
            "frame_complete": frame_complete,
            "elapsed_s": round(elapsed, 2),
            "ppm": str(ppm_path) if ppm_path.is_file() else None,
            "gl_errors": gl_errors,
            "crashes": crashes,
            "timing": timing_stats,
            "mem": mem_stats,
            "log": str(log_path),
            "run_log": str(runlog),
        }


def summarize_timing(csv_path: Path, warmup_frames: int = 15) -> dict[str, Any]:
    if not csv_path.is_file():
        return {"frames": 0}
    consecutive_frame = 1  # The first swap starts the clock.
    dts_all: list[float] = []
    dts_steady: list[float] = []
    with open(csv_path, newline="") as f:
        r = csv.DictReader(f)
        for row in r:
            try:
                fr = int(row["frame"])
                dt_ms = float(row["dt_us"]) / 1000.0
            except (KeyError, TypeError, ValueError):
                continue
            if not math.isfinite(dt_ms) or dt_ms < 0:
                continue
            if fr == consecutive_frame + 1:
                consecutive_frame = fr
            dts_all.append(dt_ms)
            if fr > warmup_frames:
                dts_steady.append(dt_ms)
    arr = np.array(dts_steady if len(dts_steady) >= 10 else dts_all, dtype=np.float64)
    if arr.size == 0:
        return {"frames": 0}
    arr_pos = np.maximum(arr, 1e-3)
    mean_ms = float(np.mean(arr_pos))
    p50_ms = float(np.percentile(arr_pos, 50))
    p99_ms = float(np.percentile(arr_pos, 99))
    p999_ms = float(np.percentile(arr_pos, 99.9))
    max_ms = float(np.max(arr_pos))
    cold_max_ms = float(np.max(dts_all)) if dts_all else max_ms
    # 1% low and 0.1% low FPS = 1000 / mean of slowest 1% / 0.1% frame times
    sorted_desc = np.sort(arr_pos)[::-1]
    n1 = max(1, int(math.ceil(arr_pos.size * 0.01)))
    n01 = max(1, int(math.ceil(arr_pos.size * 0.001)))
    low1_fps = 1000.0 / float(np.mean(sorted_desc[:n1]))
    low01_fps = 1000.0 / float(np.mean(sorted_desc[:n01]))
    return {
        "frames": int(len(dts_all)),
        "consecutive_frame": consecutive_frame,
        "steady_frames": int(arr.size),
        "avg_fps": round(1000.0 / mean_ms, 2),
        "p50_fps": round(1000.0 / p50_ms, 2),
        "low1_fps": round(low1_fps, 2),
        "low01_fps": round(low01_fps, 2),
        "mean_ms": round(mean_ms, 3),
        "p99_ms": round(p99_ms, 3),
        "p999_ms": round(p999_ms, 3),
        "max_steady_ms": round(max_ms, 3),
        "max_cold_ms": round(cold_max_ms, 3),
    }


def summarize_mem(csv_path: Path) -> dict[str, Any]:
    if not csv_path.is_file():
        return {}
    rss: list[int] = []
    vm: list[int] = []
    with open(csv_path, newline="") as f:
        for row in csv.DictReader(f):
            try:
                rss.append(int(row["rss_kb"]))
                vm.append(int(row["vmsize_kb"]))
            except (KeyError, ValueError):
                pass
    if not rss:
        return {}
    return {
        "rss_first_mb": round(rss[0] / 1024.0, 1),
        "rss_last_mb": round(rss[-1] / 1024.0, 1),
        "rss_max_mb": round(max(rss) / 1024.0, 1),
        "vm_max_mb": round(max(vm) / 1024.0, 1),
    }


def box_filter_2d(img: np.ndarray, k: int = 11) -> np.ndarray:
    pad = k // 2
    p = np.pad(img, ((pad, pad), (pad, pad)), mode="edge")
    cs = np.cumsum(p, axis=0)
    cs = np.vstack([np.zeros((1, cs.shape[1]), dtype=cs.dtype), cs])
    v = cs[k:, :] - cs[:-k, :]
    cs2 = np.cumsum(v, axis=1)
    cs2 = np.hstack([np.zeros((cs2.shape[0], 1), dtype=cs2.dtype), cs2])
    out = (cs2[:, k:] - cs2[:, :-k]) / float(k * k)
    return out


def compute_ssim(a: np.ndarray, b: np.ndarray) -> float:
    # Standard Wang et al. SSIM per channel averaged over RGB.
    c1 = (0.01 * 255.0) ** 2
    c2 = (0.03 * 255.0) ** 2
    scores = []
    for ch in range(3):
        x = a[:, :, ch].astype(np.float64)
        y = b[:, :, ch].astype(np.float64)
        mu_x = box_filter_2d(x, 11)
        mu_y = box_filter_2d(y, 11)
        sig_x2 = np.maximum(box_filter_2d(x * x, 11) - mu_x * mu_x, 0.0)
        sig_y2 = np.maximum(box_filter_2d(y * y, 11) - mu_y * mu_y, 0.0)
        sig_xy = box_filter_2d(x * y, 11) - mu_x * mu_y
        num = (2.0 * mu_x * mu_y + c1) * (2.0 * sig_xy + c2)
        den = (mu_x * mu_x + mu_y * mu_y + c1) * (sig_x2 + sig_y2 + c2)
        scores.append(float(np.mean(num / den)))
    return float(np.mean(scores))


def compare_images(stock_ppm: Path, urgl_ppm: Path, out_dir: Path, label: str) -> dict[str, Any]:
    im_s = Image.open(stock_ppm).convert("RGB")
    im_u = Image.open(urgl_ppm).convert("RGB")
    if im_s.size != im_u.size:
        raise ValueError(f"screenshot size mismatch: stock {im_s.size}, urgl {im_u.size}")
    a = np.asarray(im_s, dtype=np.float64)
    b = np.asarray(im_u, dtype=np.float64)
    diff = np.abs(a - b)
    mse = float(np.mean(diff * diff))
    psnr = 99.99 if mse < 1e-10 else 10.0 * math.log10((255.0 * 255.0) / mse)
    ssim = compute_ssim(a, b)
    pix_max = np.max(diff, axis=2)
    mean_delta = float(np.mean(diff))
    p95_delta = float(np.percentile(pix_max, 95))
    p99_delta = float(np.percentile(pix_max, 99))
    max_delta = float(np.max(pix_max))
    pct_gt8 = float(np.mean(pix_max > 8.0) * 100.0)
    pct_gt24 = float(np.mean(pix_max > 24.0) * 100.0)
    mean_luma_s = float(np.mean(a))
    mean_luma_u = float(np.mean(b))

    stock_png = out_dir / "stock.png"
    urgl_png = out_dir / "urgl.png"
    diff_png = out_dir / "diff_4x.png"
    sbs_png = out_dir / "side_by_side.png"
    im_s.save(stock_png)
    im_u.save(urgl_png)

    # Heatmap: black -> blue -> cyan -> yellow -> red scaled 4x
    mag = np.clip(pix_max * 4.0, 0.0, 255.0) / 255.0
    hm = np.zeros((mag.shape[0], mag.shape[1], 3), dtype=np.uint8)
    hm[:, :, 0] = np.clip((mag * 2.0 - 0.5) * 255.0, 0, 255).astype(np.uint8)
    hm[:, :, 1] = np.clip((1.0 - np.abs(mag - 0.5) * 2.0) * 255.0 * (mag > 0.02), 0, 255).astype(np.uint8)
    hm[:, :, 2] = np.clip((1.0 - mag * 2.0) * 255.0 * (mag > 0.02), 0, 255).astype(np.uint8)
    im_hm = Image.fromarray(hm)
    im_hm.save(diff_png)

    # Side-by-side strip (Stock | UrGLDrv | 4x Diff) scaled 50% for quick visual inspection
    w, h = im_s.size
    tw, th = w // 2, h // 2
    sbs = Image.new("RGB", (tw * 3, th + 28), (18, 18, 22))
    sbs.paste(im_s.resize((tw, th), Image.Resampling.LANCZOS), (0, 28))
    sbs.paste(im_u.resize((tw, th), Image.Resampling.LANCZOS), (tw, 28))
    sbs.paste(im_hm.resize((tw, th), Image.Resampling.LANCZOS), (tw * 2, 28))
    draw = ImageDraw.Draw(sbs)
    draw.text((8, 6), f"{label} | Stock OpenGLDrv (luma={mean_luma_s:.1f})", fill=(230, 230, 230))
    draw.text((tw + 8, 6), f"UrGLDrv Parity (luma={mean_luma_u:.1f})", fill=(180, 240, 180))
    draw.text((tw * 2 + 8, 6), f"4x Diff | SSIM={ssim:.4f} PSNR={psnr:.1f}dB mean={mean_delta:.2f} >24={pct_gt24:.2f}%", fill=(255, 200, 120))
    sbs.save(sbs_png)

    return {
        "ssim": round(ssim, 5),
        "psnr_db": round(psnr, 2),
        "mean_delta": round(mean_delta, 3),
        "p95_delta": round(p95_delta, 2),
        "p99_delta": round(p99_delta, 2),
        "max_delta": round(max_delta, 1),
        "pct_gt8": round(pct_gt8, 3),
        "pct_gt24": round(pct_gt24, 3),
        "mean_luma_stock": round(mean_luma_s, 2),
        "mean_luma_urgl": round(mean_luma_u, 2),
        "stock_png": str(stock_png),
        "urgl_png": str(urgl_png),
        "diff_png": str(diff_png),
        "side_by_side_png": str(sbs_png),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Automated offscreen A/B visual & perf harness for UrGLDrv vs stock OpenGLDrv")
    ap.add_argument("--build-dir", type=Path, default=REPO_ROOT / "build")
    ap.add_argument("--out-dir", type=Path, required=True)
    ap.add_argument("--game", choices=["all", "ut2004", "ut99"], default="all")
    ap.add_argument("--filter", type=str, default="", help="Substring filter on scene name")
    ap.add_argument("--preset", choices=["parity", "fast", "modern"], default="parity")
    ap.add_argument("--dump-frame", type=int, default=0, help="Override dump frame for all scenes")
    ap.add_argument("--exit-frame", type=int, default=0, help="Override exit frame for all scenes")
    ap.add_argument("--width", type=int, default=0)
    ap.add_argument("--height", type=int, default=0)
    ap.add_argument("--timeout", type=int, default=45)
    ap.add_argument("--urgl-only", action="store_true")
    args = ap.parse_args()
    args.out_dir = args.out_dir.resolve()
    args.build_dir = args.build_dir.resolve()

    scenes: list[SceneSpec] = []
    if args.game in ("all", "ut2004"):
        scenes.extend(UT2004_SCENES)
    if args.game in ("all", "ut99"):
        scenes.extend(UT99_SCENES)
    if args.filter:
        scenes = [s for s in scenes if args.filter.lower() in s.name.lower()]
    if not scenes:
        print("No scenes matched filter.", file=sys.stderr)
        return 2

    args.out_dir.mkdir(parents=True, exist_ok=True)
    shim_so = args.out_dir / "ab_capture_shim.so"
    compile_shim(shim_so)

    results: list[dict[str, Any]] = []
    for base in scenes:
        scene = SceneSpec(
            name=base.name,
            game=base.game,
            url=base.url,
            extra_args=list(base.extra_args),
            dump_frame=args.dump_frame if args.dump_frame > 0 else base.dump_frame,
            exit_frame=args.exit_frame if args.exit_frame > 0 else base.exit_frame,
            width=args.width if args.width > 0 else base.width,
            height=args.height if args.height > 0 else base.height,
            user_ini_extra=base.user_ini_extra,
            exec_script=base.exec_script,
        )
        sdir = args.out_dir / scene.name
        print(f"=== [{scene.name}] ({scene.width}x{scene.height}, preset={args.preset}) ===", flush=True)
        stock_res = None
        if not args.urgl_only:
            stock_res = run_single(
                scene, "stock", args.preset, args.build_dir, shim_so,
                DEFAULT_UT2004_DIR, DEFAULT_UT99_DIR, sdir, timeout_s=args.timeout,
            )
            print(f"  stock: rc={stock_res['rc']} frames={stock_res['timing'].get('frames', 0)} "
                  f"fps={stock_res['timing'].get('avg_fps', 0)} ppm={bool(stock_res['ppm'])} "
                  f"crashes={len(stock_res['crashes'])}", flush=True)
        urgl_res = run_single(
            scene, "urgl", args.preset, args.build_dir, shim_so,
            DEFAULT_UT2004_DIR, DEFAULT_UT99_DIR, sdir, timeout_s=args.timeout,
        )
        print(f"  urgl:  rc={urgl_res['rc']} frames={urgl_res['timing'].get('frames', 0)} "
              f"fps={urgl_res['timing'].get('avg_fps', 0)} ppm={bool(urgl_res['ppm'])} "
              f"gl_errs={len(urgl_res['gl_errors'])} crashes={len(urgl_res['crashes'])}", flush=True)

        cmp_res = None
        if stock_res:
            cmp_res = compare_captures(stock_res["ppm"], urgl_res["ppm"], sdir, scene.name)
        if cmp_res:
            print(f"  DIFF:  SSIM={cmp_res['ssim']:.4f}  PSNR={cmp_res['psnr_db']:.2f}dB  "
                  f"mean={cmp_res['mean_delta']:.2f}  p99={cmp_res['p99_delta']:.1f}  "
                  f">8={cmp_res['pct_gt8']:.2f}%  >24={cmp_res['pct_gt24']:.2f}%  "
                  f"luma(S/U)={cmp_res['mean_luma_stock']:.1f}/{cmp_res['mean_luma_urgl']:.1f}", flush=True)
        results.append({
            "scene": scene.name,
            "game": scene.game,
            "preset": args.preset,
            "stock": stock_res,
            "urgl": urgl_res,
            "diff": cmp_res,
        })

    summary_path = args.out_dir / "summary.json"
    summary_path.write_text(json.dumps(results, indent=2))
    print(f"\nWrote summary to {summary_path}")
    return report_scene_failures(results, "ppm", urgl_only=args.urgl_only)


if __name__ == "__main__":
    raise SystemExit(main())
