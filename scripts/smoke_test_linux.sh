#!/usr/bin/env bash
# Offscreen live smoke test for UrGLDrv (Linux UT2004 v3374 and UT99 v469f).
# Uses isolated /tmp sandboxes with bwrap read-only bind mounts over the source
# game directories, isolated HOME/XDG dirs, and gamescope --backend headless so
# live game installs and the active desktop are never touched.
check_ppm_nonblank() {
    local ppm="$1"
    python3 - "$ppm" <<'PY'
import sys
path = sys.argv[1]
with open(path, "rb") as f:
    magic = f.readline().strip()
    if magic != b"P6":
        raise SystemExit(f"bad PPM magic: {magic!r}")
    dims = f.readline().strip()
    while dims.startswith(b"#"):
        dims = f.readline().strip()
    w, h = map(int, dims.split())
    maxval = int(f.readline().strip())
    data = f.read()
expected = w * h * 3
if len(data) != expected or w <= 0 or h <= 0 or maxval != 255:
    raise SystemExit(f"invalid PPM payload: {w}x{h} max={maxval} len={len(data)}/{expected}")
step = max(1, (w * h) // 4096)
vals = []
for i in range(0, len(data), step * 3):
    vals.append((data[i] + data[i+1] + data[i+2]) / 3.0)
mean = sum(vals) / len(vals)
var = sum((v - mean) ** 2 for v in vals) / len(vals)
print(f"  screenshot {w}x{h}: mean_luma={mean:.1f}, stddev={var**0.5:.1f}")
if mean < 3.0 or mean > 250.0 or var < 4.0:
    raise SystemExit(f"screenshot looks blank or uniform (mean={mean:.1f}, var={var:.1f})")
PY
}

check_log_clean() {
    local log="$1"
    local runlog="$2"
    local label="$3"
    local err_pat="UrGLDrv:.*(GL debug|GL error|OpenGL error|failed|exception|skipped|SwapWindow|shader compile|shader link|error|incomplete|unavailable|unsupported|cannot|missing|required)"
    if [[ ! -f "$log" ]] || ! grep -q "UrGLDrv:" "$log"; then
        echo "FAIL [$label]: UrGLDrv did not log initialization in $log" >&2
        return 1
    fi
    local logs=("$log")
    [[ ! -f "$runlog" ]] || logs+=("$runlog")
    if grep -E -i "$err_pat|(^|[[:space:]])(OpenGL|GL) error[[:space:]:]" "${logs[@]}" >&2; then
        echo "FAIL [$label]: GL or runtime errors in the logs" >&2
        return 1
    fi
    if grep -E -i "(Segmentation fault|Assertion failed|Signal: SIGSEGV|Critical:|Developer Backtrace:)" "${logs[@]}" >&2; then
        echo "FAIL [$label]: fatal engine crash detected in logs" >&2
        return 1
    fi
    return 0
}

prepare_game_sandbox() {
    local src_dir="$1"
    local sb="$2"
    mkdir -p "$sb/game/System" "$sb/game/Cache" "$sb/game/Save" "$sb/game/Logs" \
             "$sb/game/ScreenShots" "$sb/home" "$sb/xdg-config" "$sb/xdg-data" "$sb/out"
    for item in "$src_dir"/*; do
        local name
        name="$(basename "$item")"
        case "$name" in
            System|Cache|Save|Logs|ScreenShots) continue ;;
        esac
        ln -s "$item" "$sb/game/$name"
    done
    for item in "$src_dir/System"/*; do
        local name
        name="$(basename "$item")"
        case "$name" in
            UT2004|ut2004-bin|ut2004-bin-amd64|ut-bin|ut-bin-amd64|ut2004-sandbox|ut-bin-sandbox) continue ;;
            *.ini|*.log|*.ucl|UrGLDrv.so|UrGLDrv.int) continue ;;
        esac
        ln -s "$item" "$sb/game/System/$name"
    done
    # Copy small writable metadata files (e.g. .ucl, non-main .ini) rather than symlinking.
    for item in "$src_dir/System"/*.ucl "$src_dir/System"/*.ini; do
        [[ -f "$item" ]] || continue
        local name
        name="$(basename "$item")"
        case "$name" in
            Running.ini|Detected.ini|UT2004.ini|UnrealTournament.ini|User.ini|UrGLDrv.ini) continue ;;
        esac
        cp -L "$item" "$sb/game/System/$name"
    done
}

check_smoke_exit() {
    local wrapper_rc="$1"
    local game_rc="$2"
    if [[ "$wrapper_rc" != 0 && "$wrapper_rc" != 130 ]]; then
        echo "FAIL: sandbox wrapper exited with code $wrapper_rc" >&2
        return 1
    fi
    if [[ "$game_rc" != 0 && "$game_rc" != 130 ]]; then
        echo "FAIL: sandboxed game exited unexpectedly with code ${game_rc:-unknown}" >&2
        return 1
    fi
}

run_sandboxed_game() {
    local src_dir="$1"
    local sb="$2"
    local ppm="$3"
    local log="$4"
    local runlog="$5"
    shift 5
    local max_wait_raw="${URGL_SMOKE_TIMEOUT:-10}"
    if [[ ! "$max_wait_raw" =~ ^[0-9]+$ ]]; then
        echo "FAIL: URGL_SMOKE_TIMEOUT must be a positive integer (got '$max_wait_raw')" >&2
        return 1
    fi
    local max_wait=$((10#$max_wait_raw))
    if (( max_wait <= 0 )); then
        echo "FAIL: URGL_SMOKE_TIMEOUT must be > 0 (got '$max_wait_raw')" >&2
        return 1
    fi
    local outer_wait=$((max_wait + 15))
    local rc=0
    (
        cd "$sb/game/System"
        env -u WAYLAND_DISPLAY -u DISPLAY \
            HOME="$sb/home" \
            XDG_CONFIG_HOME="$sb/xdg-config" \
            XDG_DATA_HOME="$sb/xdg-data" \
            URGL_GL_DEBUG=1 URGL_MSAA="${URGL_SMOKE_MSAA:-4}" URGL_BLOOM="${URGL_SMOKE_BLOOM:-1}" URGL_FPS_LOG=1 \
            URGL_DUMP_FRAME="${URGL_SMOKE_FRAME:-30}" URGL_DUMP_PATH="$ppm" \
            timeout -k 5s -s TERM "${outer_wait}s" \
            gamescope --backend headless -W 1280 -H 720 -- \
            bwrap --dev-bind / / --ro-bind "$src_dir" "$src_dir" --die-with-parent -- \
            python3 -c '
import os, signal, subprocess, sys, time

ppm, max_wait = sys.argv[1], float(sys.argv[2])
cmd = sys.argv[3:]

def reset_signals():
    signal.signal(signal.SIGINT, signal.SIG_DFL)
    signal.signal(signal.SIGTERM, signal.SIG_DFL)

def finish(rc):
    print(f"\nharness smoke exit: {rc}", flush=True)
    sys.exit(rc)

def frame_written():
    # Look at the picture. UT2004 keeps its log in memory until it exits.
    try:
        with open(ppm, "rb") as f:
            f.readline()
            width, height = map(int, f.readline().split())
            f.readline()
            return os.path.getsize(ppm) == f.tell() + width * height * 3
    except (OSError, ValueError):
        return False

proc = subprocess.Popen(cmd, preexec_fn=reset_signals)
deadline = time.monotonic() + max_wait

while not (dumped := frame_written()):
    if proc.poll() is not None or time.monotonic() >= deadline:
        break
    time.sleep(0.1)

interrupted = proc.poll() is None
if interrupted:
    proc.send_signal(signal.SIGINT)
    try:
        proc.wait(timeout=5.0)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()
        finish(137)

rc = proc.returncode
if rc < 0:
    rc = 128 + (-rc)
if not dumped and rc in (0, 130):
    finish(124)
if rc == 130 and not interrupted:
    finish(1)
finish(rc)
' "$ppm" "$max_wait" "$@" \
            >"$runlog" 2>&1
    ) || rc=$?
    # 0 = clean exit after frame dump, 130 = clean SIGINT exit after frame dump.
    # 124 = timed out waiting for frame dump (or outer hang), 137 = hung on shutdown (SIGKILL).
    local game_rc
    game_rc="$(sed -n 's/^harness smoke exit: \([0-9][0-9]*\)$/\1/p' "$runlog" | tail -n 1)" || game_rc=
    check_smoke_exit "$rc" "$game_rc"
}

# The optional second argument is an engine option to put into UT2004.ini. Without it the
# renderer's own defaults count.
run_ut2004_map() {
    local map="$1"
    local option="${2:-}"
    local sb="$SANDBOX_BASE/ut2004-${map//[^a-zA-Z0-9_-]/_}"
    prepare_game_sandbox "$UT2004_DIR" "$sb"

    local src_bin="$UT2004_DIR/System/UT2004"
    [[ -x "$src_bin" ]] || src_bin="$UT2004_DIR/System/ut2004-bin-amd64"
    cp -L "$src_bin" "$sb/game/System/ut2004-sandbox"
    chmod +x "$sb/game/System/ut2004-sandbox"
    cp "$BUILD_DIR/UrGLDrv.so" "$sb/game/System/UrGLDrv.so"
    cp "$REPO_ROOT/System/UrGLDrv.int" "$sb/game/System/UrGLDrv.int"
    [[ -f "$UT2004_DIR/System/User.ini" ]] && cp "$UT2004_DIR/System/User.ini" "$sb/game/System/User.ini"
    if [[ -f "$UT2004_DIR/System/UT2004.ini" ]]; then
        cp "$UT2004_DIR/System/UT2004.ini" "$sb/game/System/UT2004.ini"
    else
        cp "$UT2004_DIR/System/Default.ini" "$sb/game/System/UT2004.ini"
    fi
    python3 - "$sb/game/System/UT2004.ini" "$option" <<'PY'
import re, sys
p = sys.argv[1]
txt = open(p, encoding="latin-1").read()
if sys.argv[2]:
    txt += f"\n[UrGLDrv.UrGLRenderDevice]\n{sys.argv[2]}\n"
txt = re.sub(r"(?m)^RenderDevice=.*$", "RenderDevice=UrGLDrv.UrGLRenderDevice", txt)
txt = re.sub(r"(?m)^StartupFullscreen=.*$", "StartupFullscreen=False", txt)
txt = re.sub(r"(?m)^WindowedViewportX=.*$", "WindowedViewportX=1280", txt)
txt = re.sub(r"(?m)^WindowedViewportY=.*$", "WindowedViewportY=720", txt)
open(p, "w", encoding="latin-1").write(txt)
PY

    local ppm="$sb/out/frame.ppm"
    local log="$sb/out/UT2004.log"
    local runlog="$sb/out/run.log"
    echo "[UT2004] $map (MSAA=4, Bloom=1, GL_DEBUG=1)..."
    if ! run_sandboxed_game "$UT2004_DIR" "$sb" "$ppm" "$log" "$runlog" \
            ./ut2004-sandbox "${map}?spectatoronly=1?numbots=4" -nohomedir -nosound -forcelogflush \
            -ini=UT2004.ini -userini=User.ini -log="$log"; then
        FAILED=1
        tail -n 30 "$log" "$runlog" >&2 2>/dev/null || true
        return 1
    fi
    if [[ ! -f "$ppm" ]]; then
        FAILED=1
        echo "FAIL [UT2004 $map]: screenshot was not dumped (game did not reach frame 30)" >&2
        tail -n 30 "$log" "$runlog" >&2 2>/dev/null || true
        return 1
    fi
    if ! check_ppm_nonblank "$ppm" || ! check_log_clean "$log" "$runlog" "UT2004 $map"; then
        FAILED=1
        return 1
    fi
    local detail=1
    [[ "$option" != "DetailTextures=False" ]] || detail=0
    if ! grep -q "UrGLDrv: HighDetailActors=1 SuperHighDetailActors=1 DetailTextures=$detail" "$log"; then
        FAILED=1
        echo "FAIL [UT2004 $map]: engine options do not match UT2004.ini" >&2
        grep "HighDetailActors=" "$log" >&2 || true
        return 1
    fi
    echo "PASS [UT2004 $map]"
}

# run_ut99_map MAP [OPTION]: OPTION is an engine option written to UnrealTournament.ini.
run_ut99_map() {
    local map="$1"
    local option="${2:-}"
    local sb="$SANDBOX_BASE/ut99-${map//[^a-zA-Z0-9_-]/_}"
    prepare_game_sandbox "$UT99_DIR" "$sb"

    cp -L "$UT99_DIR/System/ut-bin-amd64" "$sb/game/System/ut-bin-sandbox"
    chmod +x "$sb/game/System/ut-bin-sandbox"
    cp "$BUILD_DIR/ut99/UrGLDrv.so" "$sb/game/System/UrGLDrv.so"
    cp "$REPO_ROOT/System/ut99/UrGLDrv.int" "$sb/game/System/UrGLDrv.int"
    if [[ -f "$UT99_DIR/System/User.ini" ]]; then
        cp "$UT99_DIR/System/User.ini" "$sb/game/System/User.ini"
    elif [[ -f "$UT99_DIR/System/DefUser.ini" ]]; then
        cp "$UT99_DIR/System/DefUser.ini" "$sb/game/System/User.ini"
    fi
    if [[ -f "$UT99_DIR/System/Default.ini" ]]; then
        cp "$UT99_DIR/System/Default.ini" "$sb/game/System/UnrealTournament.ini"
    else
        cp "$UT99_DIR/System/UnrealTournament.ini" "$sb/game/System/UnrealTournament.ini"
    fi
    python3 - "$sb/game/System/UnrealTournament.ini" "$option" <<'PY'
import re, sys
p = sys.argv[1]
txt = open(p, encoding="latin-1").read()
txt = re.sub(r"(?m)^FirstRun=.*$", "FirstRun=469", txt)
txt = re.sub(r"(?m)^GameRenderDevice=.*$", "GameRenderDevice=UrGLDrv.UrGLRenderDevice", txt)
txt = re.sub(r"(?m)^WindowedRenderDevice=.*$", "WindowedRenderDevice=UrGLDrv.UrGLRenderDevice", txt)
txt = re.sub(r"(?m)^RenderDevice=.*$", "RenderDevice=UrGLDrv.UrGLRenderDevice", txt)
txt = re.sub(r"(?m)^ViewportManager=.*$", "ViewportManager=SDLDrv.SDLClient", txt)
txt = re.sub(r"(?m)^AudioDevice=.*$", "AudioDevice=ALAudio.ALAudioSubsystem", txt)
txt = re.sub(r"(?m)^StartupFullscreen=.*$", "StartupFullscreen=False", txt)
txt = re.sub(r"(?m)^WindowedViewportX=.*$", "WindowedViewportX=1280", txt)
txt = re.sub(r"(?m)^WindowedViewportY=.*$", "WindowedViewportY=720", txt)
if sys.argv[2]:
    txt += "\n[UrGLDrv.UrGLRenderDevice]\n" + sys.argv[2] + "\n"
open(p, "w", encoding="latin-1").write(txt)
PY

    local ppm="$sb/out/frame.ppm"
    local log="$sb/out/UnrealTournament.log"
    local runlog="$sb/out/run.log"
    echo "[UT99] $map (MSAA=4, Bloom=1, GL_DEBUG=1)..."
    if ! run_sandboxed_game "$UT99_DIR" "$sb" "$ppm" "$log" "$runlog" \
            ./ut-bin-sandbox "${map}?spectatoronly=1?numbots=4" -nohomedir -nosound -forcelogflush \
            -ini=UnrealTournament.ini -userini=User.ini -log="$log"; then
        FAILED=1
        tail -n 30 "$log" "$runlog" >&2 2>/dev/null || true
        return 1
    fi
    if [[ ! -f "$ppm" ]]; then
        FAILED=1
        echo "FAIL [UT99 $map]: screenshot was not dumped (game did not reach frame 30)" >&2
        tail -n 30 "$log" "$runlog" >&2 2>/dev/null || true
        return 1
    fi
    if ! check_ppm_nonblank "$ppm" || ! check_log_clean "$log" "$runlog" "UT99 $map"; then
        FAILED=1
        return 1
    fi
    local coronas=1
    [[ "$option" != "Coronas=False" ]] || coronas=0
    if ! grep -q "UrGLDrv: VolumetricLighting=1 ShinySurfaces=1 Coronas=$coronas HighDetailActors=1 DetailTextures=1" "$log"; then
        FAILED=1
        echo "FAIL [UT99 $map]: engine options do not match UnrealTournament.ini" >&2
        grep "ShinySurfaces=" "$log" >&2 || true
        return 1
    fi
    echo "PASS [UT99 $map]"
}

run_ut99_default_fullscreen() {
    local sb="$SANDBOX_BASE/ut99-default-fullscreen"
    prepare_game_sandbox "$UT99_DIR" "$sb"

    cp -L "$UT99_DIR/System/ut-bin-amd64" "$sb/game/System/ut-bin-sandbox"
    chmod +x "$sb/game/System/ut-bin-sandbox"
    cp "$BUILD_DIR/ut99/UrGLDrv.so" "$sb/game/System/UrGLDrv.so"
    cp "$REPO_ROOT/System/ut99/UrGLDrv.int" "$sb/game/System/UrGLDrv.int"
    if [[ -f "$UT99_DIR/System/User.ini" ]]; then
        cp "$UT99_DIR/System/User.ini" "$sb/game/System/User.ini"
    elif [[ -f "$UT99_DIR/System/DefUser.ini" ]]; then
        cp "$UT99_DIR/System/DefUser.ini" "$sb/game/System/User.ini"
    fi
    if [[ -f "$UT99_DIR/System/Default.ini" ]]; then
        cp "$UT99_DIR/System/Default.ini" "$sb/game/System/UnrealTournament.ini"
    else
        cp "$UT99_DIR/System/UnrealTournament.ini" "$sb/game/System/UnrealTournament.ini"
    fi
    python3 - "$sb/game/System/UnrealTournament.ini" <<'PY'
import re, sys
p = sys.argv[1]
txt = open(p, encoding="latin-1").read()
txt = re.sub(r"(?m)^FirstRun=.*$", "FirstRun=469", txt)
txt = re.sub(r"(?m)^GameRenderDevice=.*$", "GameRenderDevice=UrGLDrv.UrGLRenderDevice", txt)
txt = re.sub(r"(?m)^WindowedRenderDevice=.*$", "WindowedRenderDevice=UrGLDrv.UrGLRenderDevice", txt)
txt = re.sub(r"(?m)^RenderDevice=.*$", "RenderDevice=UrGLDrv.UrGLRenderDevice", txt)
txt = re.sub(r"(?m)^ViewportManager=.*$", "ViewportManager=SDLDrv.SDLClient", txt)
txt = re.sub(r"(?m)^AudioDevice=.*$", "AudioDevice=ALAudio.ALAudioSubsystem", txt)
txt = re.sub(r"(?m)^StartupFullscreen=.*$", "StartupFullscreen=True", txt)
txt = re.sub(r"(?m)^FullscreenViewportX=.*$", "FullscreenViewportX=1280", txt)
txt = re.sub(r"(?m)^FullscreenViewportY=.*$", "FullscreenViewportY=720", txt)
open(p, "w", encoding="latin-1").write(txt)
PY

    local ppm="$sb/out/frame.ppm"
    local log="$sb/out/UnrealTournament.log"
    local runlog="$sb/out/run.log"
    echo "[UT99] default fullscreen CityIntro (stock defaults, GL_DEBUG=1)..."
    if ! URGL_SMOKE_MSAA=0 URGL_SMOKE_BLOOM=0 URGL_SMOKE_FRAME=150 \
            run_sandboxed_game "$UT99_DIR" "$sb" "$ppm" "$log" "$runlog" \
            ./ut-bin-sandbox -nohomedir -nosound -forcelogflush \
            -ini=UnrealTournament.ini -userini=User.ini -log="$log"; then
        FAILED=1
        tail -n 30 "$log" "$runlog" >&2 2>/dev/null || true
        return 1
    fi
    if [[ ! -f "$ppm" ]]; then
        FAILED=1
        echo "FAIL [UT99 default fullscreen]: screenshot was not dumped" >&2
        tail -n 30 "$log" "$runlog" >&2 2>/dev/null || true
        return 1
    fi
    if ! check_ppm_nonblank "$ppm" || ! check_log_clean "$log" "$runlog" "UT99 default fullscreen"; then
        FAILED=1
        return 1
    fi
    if ! grep -Eq "UrGLDrv: SetRes [0-9]+x[0-9]+ fullscreen" "$log"; then
        FAILED=1
        echo "FAIL [UT99 default fullscreen]: missing fullscreen SetRes confirmation in log" >&2
        return 1
    fi
    echo "PASS [UT99 default fullscreen]"
}

if [[ "${BASH_SOURCE[0]}" != "$0" ]]; then
    return 0
fi

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
UT2004_DIR="${UT2004_SYSTEM_DIR:-$HOME/Games/ut2004-3374}"
UT99_DIR="${UT99_SYSTEM_DIR:-$HOME/Games/ut99-469}"
[[ -e "$UT2004_DIR" ]] && UT2004_DIR="$(realpath "$UT2004_DIR")"
[[ -e "$UT99_DIR" ]] && UT99_DIR="$(realpath "$UT99_DIR")"
[[ "$(basename "$UT2004_DIR")" == "System" ]] && UT2004_DIR="$(dirname "$UT2004_DIR")"
[[ "$(basename "$UT99_DIR")" == "System" ]] && UT99_DIR="$(dirname "$UT99_DIR")"

BUILD_DIR="$(realpath -m "${URGL_BUILD_DIR:-$REPO_ROOT/build}")"
RUN_UT2004=1
RUN_UT99=1
EXPLICIT_ALL=0

for arg in "$@"; do
    case "$arg" in
        --ut2004) RUN_UT2004=1; RUN_UT99=0 ;;
        --ut99)   RUN_UT2004=0; RUN_UT99=1 ;;
        --all)    RUN_UT2004=1; RUN_UT99=1; EXPLICIT_ALL=1 ;;
        -h|--help)
            echo "Usage: $0 [--all|--ut2004|--ut99]"
            exit 0
            ;;
        *)
            echo "Unknown option: $arg" >&2
            exit 2
            ;;
    esac
done

if ! command -v gamescope >/dev/null 2>&1; then
    echo "FAIL: gamescope is required for offscreen headless live tests" >&2
    exit 1
fi
if ! command -v bwrap >/dev/null 2>&1; then
    echo "FAIL: bubblewrap (bwrap) is required to lock live game installs read-only" >&2
    exit 1
fi

SANDBOX_BASE="$(mktemp -d /tmp/urgl-smoke.XXXXXX)"
FAILED=0
cleanup() {
    local status=$?
    pkill -KILL -f -- "$SANDBOX_BASE" 2>/dev/null || true
    sleep 0.2
    if [[ "$FAILED" -eq 0 && "$status" -eq 0 ]]; then
        rm -rf "$SANDBOX_BASE"
    else
        echo "Preserving failed sandbox logs at: $SANDBOX_BASE" >&2
    fi
}
trap cleanup EXIT
trap 'FAILED=1; exit 130' INT TERM

RAN=0
SKIPPED=0
if [[ "$RUN_UT2004" -eq 1 ]]; then
    if [[ -f "$BUILD_DIR/UrGLDrv.so" && ( -x "$UT2004_DIR/System/ut2004-bin-amd64" || -x "$UT2004_DIR/System/UT2004" ) ]]; then
        run_ut2004_map "DM-Rankin"
        run_ut2004_map "ONS-Torlan" DetailTextures=False
        RAN=$((RAN + 1))
    else
        echo "SKIP [UT2004]: $BUILD_DIR/UrGLDrv.so or $UT2004_DIR not found"
        SKIPPED=$((SKIPPED + 1))
    fi
fi

if [[ "$RUN_UT99" -eq 1 ]]; then
    if [[ -f "$BUILD_DIR/ut99/UrGLDrv.so" && -x "$UT99_DIR/System/ut-bin-amd64" ]]; then
        run_ut99_default_fullscreen
        run_ut99_map "DM-Deck16]["
        run_ut99_map "CTF-Coret" Coronas=False
        run_ut99_map "DM-Fractal"
        RAN=$((RAN + 1))
    else
        echo "SKIP [UT99]: $BUILD_DIR/ut99/UrGLDrv.so or $UT99_DIR not found"
        SKIPPED=$((SKIPPED + 1))
    fi
fi

if [[ "$RAN" -eq 0 ]]; then
    FAILED=1
    echo "FAIL: no games were tested" >&2
    exit 1
fi
if [[ "$EXPLICIT_ALL" -eq 1 && "$SKIPPED" -gt 0 ]]; then
    FAILED=1
    echo "FAIL: --all requested, but $SKIPPED game(s) were skipped" >&2
    exit 1
fi
if [[ "$SKIPPED" -gt 0 ]]; then
    echo "PARTIAL LIVE SMOKE TESTS PASSED ($RAN game(s) ran, $SKIPPED skipped)"
else
    echo "ALL LIVE OFFSCREEN SMOKE TESTS PASSED"
fi
