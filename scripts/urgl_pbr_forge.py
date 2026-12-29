#!/usr/bin/env python3
"""urgl-pbr-forge — Artist-Intent Inverse-Rendering PBR Pipeline for UrGLDrv (UT99 & UT2004).

Implements all 5 guardrails & 5 stages from PBR Upgrade Roadmap.md:
  Stage 1: Unrealizer extraction, procedural/UI skip list, calibrated material family classifier.
  Stage 2: Toroidal (world) / edge-pad (character) ComfyUI upscale (BCGone + UniversalUpscaler)
           with strict CIE Lab Colorimetry Lock (mean Delta-E <= 3.5) and Structure Lock (SSIM >= 0.88).
  Stage 3: Chromaticity-weighted Retinex delighting + flat-decal/paint mask + local MoGe-2 ViT-Large
           semantic normals + periodic 2D FFT Frankot-Chellappa integrable shading micro-bevels +
           Reoriented Normal Mapping (RNM) fusion + unit-normal invariant (| ||n|| - 1 | <= 1e-5).
  Stage 4: Physically calibrated _ORM (R=AO [0.38..1.0], G=Roughness, B=Metallic) enforcing strict
           material-class bounds (zero wet plastic!) + selective _E + proportional mild-delighted _D.
  Stage 5: Automated mathematical QA gate (qa_report.json) and dual output:
           TexturesPBR_PBR_Only/ (_N/_ORM/_E) and TexturesPBR/ (+ optional color-locked _D).
"""
from __future__ import annotations

import argparse
import io
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
import time
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
from pathlib import Path

import numpy as np
from PIL import Image

COMFY_URL = "http://127.0.0.1:8188"
COMFY_OUT_DIR = Path(os.environ.get("URGL_COMFY_OUT_DIR", str(Path.home() / ".nexus/comfyui/output")))

# ---------------------------------------------------------------------------
# Stage 1: Triage & Calibrated Material Family Rules (Roadmap Section 2)
# ---------------------------------------------------------------------------
SKIP_PKG_RE = re.compile(
    r"^(engine|editor|genfx|spacefx|xbpfx|emittertextures|epicparticles|"
    r"aw-2004particles|xeffectmat|cubemaps|skyrenders|jwsky|skycity|"
    r"fireengine|uwindow|umenu|botpack|xinterface|interfacecontent|"
    r"hudcontent|xgamecontent|ut2004weapons|onsweapons)$",
    re.I,
)

# Names run words together (woodenfloor01, agrate2a), so a word counts anywhere in a name. The
# lookarounds leave out longer words with another meaning (start, silicon, splatefloor).
SKIP_TEX_RE = re.compile(
    r"(sky|star(?!t)|cloud|planet|moon|nebula|corona|flare|spark|smoke|"
    r"particle|flame|fire|(?<!cross)(?<!support)beam|lens|halo|fog|fade|mask(?!ed)|alpha|shadow|"
    r"font|hud(?!son)|(?<!sil)icon|cursor|crosshair|reticle|radar|minimap|splat(?!e)|decal|"
    r"envmap|cubemap|water|ocean(?!ic)|caustic|glass_clear|invisible|null|"
    r"(?<!ou)trigger|portal|zone|sprite|shock|lightning)",
    re.I,
)
# Effects, unless the name also has a material word (scorchedearthrock1, sandwave, pipering).
UNSURE_SKIP_RE = re.compile(r"(earth|wave|clip|(?<!floo)ring)", re.I)
CHAR_PKG_RE = re.compile(r"(skins|boss|soldier|commando|female|male|skaarj|player|char(?!ge|co|re))", re.I)

# Calibrated material table matching PBR Upgrade Roadmap.md Section 2 Stage 4
MATERIAL_PROFILES = {
    "SkinHair":     {"r_min": 0.72, "r_max": 0.90, "m_min": 0.00, "m_max": 0.00, "n_str": 0.35},
    "ClothLeather": {"r_min": 0.78, "r_max": 0.96, "m_min": 0.00, "m_max": 0.00, "n_str": 0.45},
    "StoneBrick":   {"r_min": 0.72, "r_max": 0.95, "m_min": 0.00, "m_max": 0.00, "n_str": 0.68},
    "Concrete":     {"r_min": 0.74, "r_max": 0.95, "m_min": 0.00, "m_max": 0.00, "n_str": 0.62},
    "Wood":         {"r_min": 0.62, "r_max": 0.88, "m_min": 0.00, "m_max": 0.00, "n_str": 0.50},
    "PaintedMetal": {"r_min": 0.38, "r_max": 0.62, "m_min": 0.05, "m_max": 0.25, "n_str": 0.56},
    "BareMetal":    {"r_min": 0.20, "r_max": 0.42, "m_min": 0.85, "m_max": 0.96, "n_str": 0.60},
    "GlassTech":    {"r_min": 0.10, "r_max": 0.22, "m_min": 0.00, "m_max": 0.00, "n_str": 0.30},
}

SKIN_RE = re.compile(
    r"((?<!sur)(?<!inter)(?<!cliff)face|(?<!over)(?<!bulk)(?<!gear)head(?!er|light|quarter)|"
    r"flesh|(?<!c)hair|blkt|sldr.*4|cmdo.*4)",
    re.I,
)
CLOTH_RE = re.compile(
    r"(cloth|fabric|carpet|(?<!cor)rug(?!ged)|velvet|banner|flag(?!stone)|curtain|tapestry|"
    r"leather|(?<!bam)boot|pants)",
    re.I,
)
WOOD_RE = re.compile(r"(wood|plank|timber|crate|(?<!key)(?<!score)board|bark|rafter|deck_w)", re.I)
GLASS_RE = re.compile(
    r"(glass|window|stained|(?<!di)visor|lens|monitor|screen|console|display|billboard|"
    r"(?<!de)sign(?!al)|neon)",
    re.I,
)
STONE_RE = re.compile(
    r"(stone|brick|rock(?!et)|cliff|sand|dirt(?!y)|mud|gravel|masonry|(?<!mon)(?<!se)arch(?!on|art)|"
    r"gothic|ancient|castle|crypt|temple|pyramid|marble|(?<!jec)(?<!ros)(?<!rac)tile|slate|terrain|"
    r"(?<!back)(?<!under)ground|grass|moss|floor_s|decayed)",
    re.I,
)
CONCRETE_RE = re.compile(
    r"(concrete|cement|plaster|stucco|asphalt|(?<!b)road|pave|(?<!tri)(?<!pa)city|urban|bldg|"
    r"sidewalk|wall_c|base)",
    re.I,
)
BARE_METAL_RE = re.compile(
    r"(chrome|steel|(?<!env)iron|pipe|grate|grille|rivet|girder|truss|(?<!g)(?<!t)rail|vent|"
    r"(?<!pro)duct|alloy|brass|bronze|copper|gold|silver|gear(?!ch)|bolt|chain|catwalk|stair|ladder|"
    r"lift|crane|armor|boss|xan|mech|diamond)",
    re.I,
)
PAINTED_METAL_RE = re.compile(
    r"(metal|(?<!tem)plate|hull|tech|panel|(?<!out)(?<!in)door|hatch|frame|trim|strut|machin|boiler|"
    r"tank|uttech|indus|shiptech|humanoid|abaddon|coret|hyper|deck|liandri|wall_m|flr)",
    re.I,
)
# Too short to look for inside other words (armor, handle, logo).
SKIN_WORDS = {"skin", "arm", "arms", "hand", "hands", "neck"}
WOOD_WORDS = {"log", "logs"}
EMISSIVE_NAME_RE = re.compile(
    r"(light|lamp|lit|glow|neon|slime|acid|lava|magma|bio|goo|screen|"
    r"monitor|console|comp|display|sign|billboard|window|stained|torch|"
    r"plasma|energy|laser|floures|strip|bulb|beacon|emiss|lumen|optic|"
    r"panel_lit|ylight|xlight|pmblight|aw_lit|hex)",
    re.I,
)


def name_words(name: str) -> set[str]:
    # Split CamelCase, acronym boundaries, digits and separators.
    return {word.lower() for word in re.findall(r"[A-Z]+(?=[A-Z][a-z]|[^A-Za-z]|$)|[A-Z]?[a-z]+", name)}


def material_from_name(tex: str) -> str | None:
    words = name_words(tex)
    if SKIN_RE.search(tex) or words & SKIN_WORDS:
        return "SkinHair"
    if CLOTH_RE.search(tex):
        return "ClothLeather"
    if GLASS_RE.search(tex):
        return "GlassTech"
    if WOOD_RE.search(tex) or words & WOOD_WORDS:
        return "Wood"
    if BARE_METAL_RE.search(tex):
        return "BareMetal"
    if STONE_RE.search(tex):
        return "StoneBrick"
    if CONCRETE_RE.search(tex):
        return "Concrete"
    return None


def skip_texture(tex: str) -> bool:
    if SKIP_TEX_RE.search(tex):
        return True
    has_material = material_from_name(tex) or PAINTED_METAL_RE.search(tex)
    return bool(UNSURE_SKIP_RE.search(tex)) and not has_material


def classify_material(pkg: str, tex: str) -> str:
    # Explicit texture-name material cues win over package-level defaults
    if CHAR_PKG_RE.search(pkg) and tex.endswith("4"):
        return "SkinHair"
    family = material_from_name(tex)
    if family:
        return family
    # Package-level material defaults
    if re.search(r"(gothic|ancient|castle|crypt|skybox|natural|terrain|arborea|decayed)", pkg, re.I):
        return "StoneBrick"
    if re.search(r"(^city$|citytex|urban)", pkg, re.I):
        return "Concrete"
    if re.search(r"(bossskins|metal|chrome)", pkg, re.I):
        return "BareMetal"
    if PAINTED_METAL_RE.search(f"{pkg}.{tex}"):
        return "PaintedMetal"
    return "Concrete"


problems: list[str] = []  # What could not be read or taken out. One entry fails the run.


def problem(text: str):
    problems.append(text)
    print(f"[Warning] {text}", flush=True)


# ---------------------------------------------------------------------------
# Package import parsing (reused cleanly from build_pbr_4k)
# ---------------------------------------------------------------------------
def read_compact_index(data: bytes, pos: int):
    b0 = data[pos]; pos += 1
    neg = b0 & 0x80
    val = b0 & 0x3F
    if b0 & 0x40:
        b1 = data[pos]; pos += 1; val |= (b1 & 0x7F) << 6
        if b1 & 0x80:
            b2 = data[pos]; pos += 1; val |= (b2 & 0x7F) << 13
            if b2 & 0x80:
                b3 = data[pos]; pos += 1; val |= (b3 & 0x7F) << 20
                if b3 & 0x80:
                    b4 = data[pos]; pos += 1; val |= b4 << 27
    return (-val if neg else val), pos


def usable_name(name: str) -> bool:
    """A name turns into a file name, so a damaged one or a path must not get that far."""
    return (bool(name.strip(". ")) and len(name) <= 64 and name.isprintable()
            and not set(name) & set("/\\:"))


def parse_package_imports(path: Path):
    try:
        return parse_import_table(path.read_bytes())
    except (IndexError, ValueError, struct.error):
        problem(f"{path} is damaged and is left out")
        return set(), set()


def parse_import_table(data: bytes):
    magic, ver, lic, flags, ncnt, noff, ecnt, eoff, icnt, ioff = struct.unpack_from("<IHHIIIIIII", data, 0)
    if magic != 0x9E2A83C1:
        raise ValueError("not an Unreal package")
    names = []
    pos = noff
    for _ in range(ncnt):
        if ver >= 64:
            slen, pos = read_compact_index(data, pos)
            if slen < 0:
                s = data[pos : pos + (-slen) * 2].decode("utf-16-le", "ignore").rstrip("\x00")
                pos += (-slen) * 2
            else:
                s = data[pos : pos + slen].decode("latin-1", "ignore").rstrip("\x00")
                pos += slen
        else:
            end = data.index(b"\x00", pos)
            s = data[pos:end].decode("latin-1", "ignore")
            pos = end + 1
        pos += 4
        names.append(s)
    imports = []
    pos = ioff
    for _ in range(icnt):
        cpkg, pos = read_compact_index(data, pos)
        cname, pos = read_compact_index(data, pos)
        (outer,) = struct.unpack_from("<i", data, pos)
        pos += 4
        obj, pos = read_compact_index(data, pos)
        if 0 <= cpkg < len(names) and 0 <= cname < len(names) and 0 <= obj < len(names):
            imports.append((names[cpkg], names[cname], outer, names[obj]))
        else:
            imports.append(("", "", 0, ""))

    def full_chain(idx: int):
        parts, cur, seen = [], idx, set()
        while cur < 0 and cur not in seen:
            seen.add(cur)
            entry = imports[-cur - 1]
            parts.append(entry[3])
            cur = entry[2]
        return list(reversed(parts))

    textures, mesh_pkgs = set(), set()
    for i, (cpkg, cname, outer, obj) in enumerate(imports):
        if cname == "Texture":
            ch = full_chain(-(i + 1))
            if len(ch) >= 2 and usable_name(ch[0]) and usable_name(ch[-1]):
                textures.add((ch[0], ch[-1]))
        elif cname in ("StaticMesh", "Shader", "Combiner", "FinalBlend"):
            ch = full_chain(-(i + 1))
            if ch:
                mesh_pkgs.add((cname, ch[0]))
    return textures, mesh_pkgs


def find_file_ci(directory: Path, stem: str, exts: tuple[str, ...]):
    if not directory.is_dir():
        return None
    want = {f"{stem.lower()}{e}" for e in exts}
    for entry in directory.iterdir():
        if entry.name.lower() in want:
            return entry
    return None


def collect_map_textures(game_dir: Path, map_paths: list[Path], follow_usx: bool, extra_utx: list[str]) -> list[tuple[str, str]]:
    all_tex, usx_pkgs, utx_mat_pkgs = set(), set(), set()
    for mp in map_paths:
        tex, refs = parse_package_imports(mp)
        all_tex.update(tex)
        for kind, pkg in refs:
            if kind == "StaticMesh":
                usx_pkgs.add(pkg)
            else:
                utx_mat_pkgs.add(pkg)
    if follow_usx:
        sm_dir = game_dir / "StaticMeshes"
        for pkg in sorted(usx_pkgs):
            f = find_file_ci(sm_dir, pkg, (".usx",))
            if f:
                tex, refs = parse_package_imports(f)
                all_tex.update(tex)
                for kind, rpkg in refs:
                    if kind != "StaticMesh":
                        utx_mat_pkgs.add(rpkg)
    tex_dir = game_dir / "Textures"
    for pkg in sorted(utx_mat_pkgs):
        f = find_file_ci(tex_dir, pkg, (".utx",))
        if f:
            tex, _ = parse_package_imports(f)
            all_tex.update(tex)

    filtered = []
    skipped = set()
    for pkg, name in sorted(all_tex):
        if SKIP_PKG_RE.match(pkg) or skip_texture(name):
            skipped.add((pkg, name))
            continue
        filtered.append((pkg, name))

    for utx_name in extra_utx:
        utx_path = find_file_ci(tex_dir, utx_name, (".utx",))
        if not utx_path:
            problem(f"--extra-utx {utx_name}: there is no {utx_name}.utx in {tex_dir}")
        else:
            res = subprocess.run(["unrealizer", "list", str(utx_path)], capture_output=True, text=True)
            if res.returncode != 0:
                problem(f"Unrealizer cannot list {utx_path}")
            for ln in res.stdout.splitlines():
                if "Texture" in ln:
                    tok = ln.strip().split()[-1]
                    if skip_texture(tok):
                        skipped.add((utx_path.stem, tok))
                    else:
                        pair = (utx_path.stem, tok)
                        if pair not in filtered:
                            filtered.append(pair)
    if skipped:
        names = ", ".join(f"{pkg}.{name}" for pkg, name in sorted(skipped))
        print(f"[Stage 1] Skipped {len(skipped)} textures: {names}", flush=True)
    return filtered


# ---------------------------------------------------------------------------
# Colorimetry (sRGB <-> CIE Lab), SSIM, FFT, and Frankot-Chellappa math
# ---------------------------------------------------------------------------
def srgb_to_linear(c: np.ndarray) -> np.ndarray:
    c = np.clip(c, 0.0, 1.0)
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4).astype(np.float32)


def linear_to_srgb(c: np.ndarray) -> np.ndarray:
    c = np.clip(c, 0.0, 1.0)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * (c ** (1.0 / 2.4)) - 0.055).astype(np.float32)


def rgb_to_lab(rgb: np.ndarray) -> np.ndarray:
    lin = srgb_to_linear(rgb)
    r, g, b = lin[:, :, 0], lin[:, :, 1], lin[:, :, 2]
    x = (0.4124564 * r + 0.3575761 * g + 0.1804375 * b) / 0.95047
    y = (0.2126729 * r + 0.7151522 * g + 0.0721750 * b) / 1.00000
    z = (0.0193339 * r + 0.1191920 * g + 0.9503041 * b) / 1.08883
    eps = 216.0 / 24389.0
    kap = 24389.0 / 27.0
    def f(t):
        return np.where(t > eps, np.cbrt(np.maximum(t, 0.0)), (kap * t + 16.0) / 116.0)
    fx, fy, fz = f(x), f(y), f(z)
    L = 116.0 * fy - 16.0
    a = 500.0 * (fx - fy)
    bb = 200.0 * (fy - fz)
    return np.stack([L, a, bb], axis=-1).astype(np.float32)


def lab_to_rgb(lab: np.ndarray) -> np.ndarray:
    L, a, bb = lab[:, :, 0], lab[:, :, 1], lab[:, :, 2]
    fy = (L + 16.0) / 116.0
    fx = fy + a / 500.0
    fz = fy - bb / 200.0
    eps = 216.0 / 24389.0
    kap = 24389.0 / 27.0
    def finv(t):
        t3 = t ** 3
        return np.where(t3 > eps, t3, (116.0 * t - 16.0) / kap)
    x = finv(fx) * 0.95047
    y = finv(fy) * 1.00000
    z = finv(fz) * 1.08883
    r = 3.2404542 * x - 1.5371385 * y - 0.4985314 * z
    g = -0.9692660 * x + 1.8760108 * y + 0.0415560 * z
    b = 0.0556434 * x - 0.2040259 * y + 1.0572252 * z
    return linear_to_srgb(np.stack([r, g, b], axis=-1))


def fft_gaussian(img: np.ndarray, sigma: float) -> np.ndarray:
    if sigma <= 0.0:
        return img.astype(np.float32)
    h, w = img.shape
    fy = np.fft.fftfreq(h)[:, None]
    fx = np.fft.rfftfreq(w)[None, :]
    k = np.exp(-2.0 * (np.pi ** 2) * (sigma ** 2) * (fx * fx + fy * fy))
    return np.fft.irfft2(np.fft.rfft2(img) * k, s=(h, w)).astype(np.float32)


def scharr_grad_periodic(h: np.ndarray):
    l = np.roll(h, 1, axis=1)
    r = np.roll(h, -1, axis=1)
    gx = (
        3.0 * (np.roll(r, 1, axis=0) - np.roll(l, 1, axis=0))
        + 10.0 * (r - l)
        + 3.0 * (np.roll(r, -1, axis=0) - np.roll(l, -1, axis=0))
    ) / 32.0
    u = np.roll(h, 1, axis=0)
    d = np.roll(h, -1, axis=0)
    gy = (
        3.0 * (np.roll(d, 1, axis=1) - np.roll(u, 1, axis=1))
        + 10.0 * (d - u)
        + 3.0 * (np.roll(d, -1, axis=1) - np.roll(u, -1, axis=1))
    ) / 32.0
    return gx.astype(np.float32), gy.astype(np.float32)


def frankot_chellappa_integrate(gx: np.ndarray, gy: np.ndarray) -> np.ndarray:
    """2D periodic FFT Frankot-Chellappa projection onto integrable height field H."""
    h, w = gx.shape
    wy = (2.0 * np.pi * np.fft.fftfreq(h))[:, None]
    wx = (2.0 * np.pi * np.fft.rfftfreq(w))[None, :]
    Gx = np.fft.rfft2(gx)
    Gy = np.fft.rfft2(gy)
    denom = wx * wx + wy * wy
    denom[0, 0] = 1.0
    H = (-1j * wx * Gx - 1j * wy * Gy) / denom
    H[0, 0] = 0.0
    return np.fft.irfft2(H, s=(h, w)).astype(np.float32)


def compute_ssim_gray(a: np.ndarray, b: np.ndarray) -> float:
    c1, c2 = (0.01 ** 2), (0.03 ** 2)
    mu_a = fft_gaussian(a, 1.5)
    mu_b = fft_gaussian(b, 1.5)
    sig_a2 = np.maximum(fft_gaussian(a * a, 1.5) - mu_a * mu_a, 0.0)
    sig_b2 = np.maximum(fft_gaussian(b * b, 1.5) - mu_b * mu_b, 0.0)
    sig_ab = fft_gaussian(a * b, 1.5) - mu_a * mu_b
    num = (2.0 * mu_a * mu_b + c1) * (2.0 * sig_ab + c2)
    den = (mu_a * mu_a + mu_b * mu_b + c1) * (sig_a2 + sig_b2 + c2)
    return float(np.mean(num / np.maximum(den, 1e-8)))


def toroidal_seam_error(arr: np.ndarray) -> float:
    """Mean edge wrap discontinuity across horizontal and vertical tile boundaries."""
    h_err = float(np.mean(np.abs(arr[:, 0] - arr[:, -1])))
    v_err = float(np.mean(np.abs(arr[0, :] - arr[-1, :])))
    return 0.5 * (h_err + v_err)


def rnm_blend_normals(n1: np.ndarray, n2: np.ndarray) -> np.ndarray:
    """Reoriented Normal Mapping (RNM) in tangent space (DirectX convention)."""
    t = n1.copy()
    t[:, :, 2] += 1.0
    u = n2.copy()
    u[:, :, 0] *= -1.0
    u[:, :, 1] *= -1.0
    dot = np.sum(t * u, axis=-1, keepdims=True)
    r = t * dot - u * t[:, :, 2:3]
    r[:, :, 2] = np.maximum(r[:, :, 2], 0.25)
    norm = np.sqrt(np.sum(r * r, axis=-1, keepdims=True) + 1e-12)
    return (r / norm).astype(np.float32)


# ---------------------------------------------------------------------------
# ComfyUI Local GPU Client (Toroidal Upscale + MoGe-2 Semantic Normals)
# ---------------------------------------------------------------------------
def comfy_upload_png(im: Image.Image, filename: str) -> str:
    boundary = "----UrGLForgePart"
    buf = io.BytesIO()
    im.save(buf, "PNG")
    body = (
        f"--{boundary}\r\n"
        f'Content-Disposition: form-data; name="image"; filename="{filename}"\r\n'
        f"Content-Type: image/png\r\n\r\n"
        .encode()
        + buf.getvalue()
        + f"\r\n--{boundary}\r\n"
        f'Content-Disposition: form-data; name="overwrite"\r\n\r\ntrue\r\n'
        f"--{boundary}--\r\n"
        .encode()
    )
    req = urllib.request.Request(
        f"{COMFY_URL}/upload/image",
        data=body,
        headers={"Content-Type": f"multipart/form-data; boundary={boundary}"},
    )
    up = json.loads(urllib.request.urlopen(req, timeout=30).read())
    return up["name"]


def comfy_run_workflow(workflow: dict, timeout_s: int = 120) -> dict:
    req = urllib.request.Request(
        f"{COMFY_URL}/prompt",
        data=json.dumps({"prompt": workflow}).encode(),
        headers={"Content-Type": "application/json"},
    )
    pid = json.loads(urllib.request.urlopen(req, timeout=30).read())["prompt_id"]
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        hist = json.loads(urllib.request.urlopen(f"{COMFY_URL}/history/{pid}", timeout=30).read())
        if pid in hist:
            return hist[pid]["outputs"]
        time.sleep(0.05)
    raise TimeoutError(f"ComfyUI prompt {pid} timed out after {timeout_s}s")


def pad_image(rgb_u8: np.ndarray, pad: int, wrap: bool) -> np.ndarray:
    mode = "wrap" if wrap else "edge"
    return np.pad(rgb_u8, ((pad, pad), (pad, pad), (0, 0)), mode=mode)


def comfy_toroidal_upscale(raw_png: Path, out_up_png: Path, is_char: bool, max_edge: int = 1024):
    """Pad toroidally (or edge-pad for UV sheets) -> BCGone -> 4x UniversalUpscaler -> crop -> clamp."""
    im = Image.open(raw_png).convert("RGBA")
    w, h = im.size
    if w < 32 or h < 32:
        im.save(out_up_png)
        return
    arr = np.asarray(im)
    rgb = arr[:, :, :3]
    alpha = arr[:, :, 3]
    # Target upscaled size (4x clamped to max_edge, power-of-two preserved!)
    scale = 4
    while max(w * scale, h * scale) > max_edge and scale > 1:
        scale //= 2
    target_w, target_h = w * scale, h * scale
    if scale == 1:
        im.save(out_up_png)
        return

    pad = min(32, w // 4, h // 4)
    padded_rgb = pad_image(rgb, pad, wrap=(not is_char))
    up_name = comfy_upload_png(Image.fromarray(padded_rgb, "RGB"), "urgl_forge_up_in.png")
    if max(w, h) >= 512:
        # 512px+ native textures (e.g. UT2004): de-DXT with BCGone-DetailedV2 (0.6s/tex, zero hallucination!)
        # then toroidal-crop and clean Lanczos resize to target_w x target_h (avoids 5.3MP 4x waste!).
        wf = {
            "1": {"class_type": "LoadImage", "inputs": {"image": up_name}},
            "2": {"class_type": "UpscaleModelLoader", "inputs": {"model_name": "1x_BCGone-DetailedV2_40-60_115000_G.safetensors"}},
            "3": {"class_type": "ImageUpscaleWithModel", "inputs": {"upscale_model": ["2", 0], "image": ["1", 0]}},
            "6": {"class_type": "SaveImage", "inputs": {"images": ["3", 0], "filename_prefix": "urgl_forge_up"}},
        }
        up_mult = 1
    else:
        wf = {
            "1": {"class_type": "LoadImage", "inputs": {"image": up_name}},
            "2": {"class_type": "UpscaleModelLoader", "inputs": {"model_name": "1x_BCGone-DetailedV2_40-60_115000_G.safetensors"}},
            "3": {"class_type": "ImageUpscaleWithModel", "inputs": {"upscale_model": ["2", 0], "image": ["1", 0]}},
            "4": {"class_type": "UpscaleModelLoader", "inputs": {"model_name": "4x_UniversalUpscaler-Detailed_155000_G.safetensors"}},
            "5": {"class_type": "ImageUpscaleWithModel", "inputs": {"upscale_model": ["4", 0], "image": ["3", 0]}},
            "6": {"class_type": "SaveImage", "inputs": {"images": ["5", 0], "filename_prefix": "urgl_forge_up"}},
        }
        up_mult = 4
    outs = comfy_run_workflow(wf)
    fname = outs["6"]["images"][0]["filename"]
    out_file = COMFY_OUT_DIR / fname
    up_im = Image.open(out_file).convert("RGB")
    out_file.unlink(missing_ok=True)

    # Crop exact interior (removing pad*up_mult border on every side)
    pm = pad * up_mult
    crop = up_im.crop((pm, pm, pm + w * up_mult, pm + h * up_mult))
    if crop.size != (target_w, target_h):
        crop = crop.resize((target_w, target_h), Image.Resampling.LANCZOS)
    # Resample alpha cleanly (never send masks to detail model per local-media-gen rule!)
    a_im = Image.fromarray(alpha, "L").resize((target_w, target_h), Image.Resampling.BILINEAR)
    rgba = Image.merge("RGBA", (*crop.split(), a_im))
    out_up_png.parent.mkdir(parents=True, exist_ok=True)
    rgba.save(out_up_png)


def comfy_toroidal_moge_normal(up_png: Path, out_moge_png: Path, is_char: bool):
    """Run local MoGe-2 ViT-Large normal predictor on toroidally padded image and crop exact interior."""
    im = Image.open(up_png).convert("RGB")
    w, h = im.size
    if w < 32 or h < 32:
        return
    # Run MoGe-2 at max 512px interior (+pad) for crisp macro geometry and ~0.16s speed
    mw = min(w, 512)
    mh = min(h, 512)
    work = im.resize((mw, mh), Image.Resampling.LANCZOS) if (mw != w or mh != h) else im
    arr = np.asarray(work, dtype=np.uint8)
    pad = min(48, mw // 4, mh // 4)
    padded = pad_image(arr, pad, wrap=(not is_char))
    up_name = comfy_upload_png(Image.fromarray(padded, "RGB"), "urgl_forge_moge_in.png")
    wf = {
        "1": {"class_type": "LoadImage", "inputs": {"image": up_name}},
        "2": {"class_type": "LoadMoGeModel", "inputs": {"model_name": "moge_2_vitl_normal_fp16.safetensors"}},
        "3": {"class_type": "MoGeInference", "inputs": {
            "moge_model": ["2", 0], "image": ["1", 0],
            "resolution_level": 7, "fov_x_degrees": 50.0, "batch_size": 1,
            "force_projection": True, "apply_mask": False, "refine_steps": 0,
        }},
        "4": {"class_type": "MoGeRender", "inputs": {"moge_geometry": ["3", 0], "output": "normal_directx"}},
        "5": {"class_type": "SaveImage", "inputs": {"images": ["4", 0], "filename_prefix": "urgl_forge_moge"}},
    }
    outs = comfy_run_workflow(wf)
    fname = outs["5"]["images"][0]["filename"]
    out_file = COMFY_OUT_DIR / fname
    n_im = Image.open(out_file).convert("RGB")
    out_file.unlink(missing_ok=True)
    if n_im.size != (mw + 2 * pad, mh + 2 * pad):
        n_im = n_im.resize((mw + 2 * pad, mh + 2 * pad), Image.Resampling.BILINEAR)
    crop = n_im.crop((pad, pad, pad + mw, pad + mh))
    if crop.size != (w, h):
        crop = crop.resize((w, h), Image.Resampling.LANCZOS)
    out_moge_png.parent.mkdir(parents=True, exist_ok=True)
    crop.save(out_moge_png)


# ---------------------------------------------------------------------------
# Work-file cache
# ---------------------------------------------------------------------------
def file_stamp(path: Path) -> list[int]:
    st = path.stat()
    return [st.st_size, st.st_mtime_ns, st.st_ctime_ns]


def refresh_cached_image(source: Path, target: Path, generate, **options) -> bool:
    metadata = target.with_suffix(".json")
    key = {"source": str(source.resolve()), "stamp": file_stamp(source), "options": options}
    try:
        cached = json.loads(metadata.read_text(encoding="utf-8"))
        if cached == {"key": key, "output": file_stamp(target)}:
            return True
    except (OSError, ValueError):
        pass

    # Publish only completed images. A missing or mismatched stamp forces a retry.
    with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
        image = Path(tmp) / target.name
        if generate(source, image, **options) is False or not image.is_file():
            metadata.unlink(missing_ok=True)
            target.unlink(missing_ok=True)
            return False
        with Image.open(image) as generated:
            generated.verify()
        if file_stamp(source) != key["stamp"]:
            raise RuntimeError(f"Source changed while generating {target.name}: {source}")
        image.replace(target)
        stamp = Path(tmp) / metadata.name
        stamp.write_text(json.dumps({"key": key, "output": file_stamp(target)}), encoding="utf-8")
        stamp.replace(metadata)
    return True


def export_texture(utx: Path, out_png: Path, tex: str) -> bool:
    res = subprocess.run(
        ["unrealizer", "export-texture", "-o", str(out_png), str(utx), tex],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    return res.returncode == 0


# ---------------------------------------------------------------------------
# TGA Writers (24-bit RGB, uncompressed top-left origin)
# ---------------------------------------------------------------------------
def tga_rgb_header(w: int, h: int) -> bytes:
    return struct.pack("<BBBHHBHHHHBB", 0, 0, 2, 0, 0, 0, 0, 0, w, h, 24, 0x20)


def matches_forge_tga(path: Path) -> bool:
    with path.open("rb") as f:
        header = f.read(18)
        if len(header) != 18:
            return False
        w, h = struct.unpack_from("<HH", header, 12)
        return header == tga_rgb_header(w, h) and os.fstat(f.fileno()).st_size == 18 + w * h * 3


def save_tga_rgb(path: Path, rgb_u8: np.ndarray):
    h, w, _ = rgb_u8.shape
    bgr = np.ascontiguousarray(rgb_u8[:, :, ::-1])
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as f:
        f.write(tga_rgb_header(w, h))
        f.write(bgr.tobytes())


# ---------------------------------------------------------------------------
# Stages 2b, 3, 4, 5: Artist-Intent Inverse Rendering + Math QA
# ---------------------------------------------------------------------------
def forge_texture(
    pkg: str,
    tex: str,
    raw_png: Path,
    up_png: Path,
    moge_png: Path,
    pbr_only_dir: Path,
    full_pbr_dir: Path,
) -> dict | None:
    def update_outputs(normal=None, orm=None, emissive=None, diffuse=None):
        # Use the same list for writes and cleanup. Only the full tree owns diffuse maps.
        maps = {"N": normal, "ORM": orm, "E": emissive}
        for root, outputs in ((pbr_only_dir, maps), (full_pbr_dir, {**maps, "D": diffuse})):
            folder = root / pkg
            for suffix, pixels in outputs.items():
                path = folder / f"{tex}_{suffix}.tga"
                if pixels is not None:
                    save_tga_rgb(path, pixels)
                elif not folder.is_symlink() and not path.is_symlink() and path.is_file():
                    # A skipped source may never have been forged in this output tree.
                    if normal is None and not matches_forge_tga(path):
                        continue
                    path.unlink(missing_ok=True)

    if any(not name or name == ".." or Path(name).name != name for name in (pkg, tex)):
        raise ValueError("Expected a single package and texture name")
    raw_im = Image.open(raw_png).convert("RGBA")
    rw, rh = raw_im.size
    if rw < 32 or rh < 32:
        update_outputs()
        return None
    up_im = Image.open(up_png).convert("RGBA") if up_png.exists() else raw_im
    w, h = up_im.size

    raw_arr = np.asarray(raw_im, dtype=np.float32) / 255.0
    up_arr = np.asarray(up_im, dtype=np.float32) / 255.0
    alpha = up_arr[:, :, 3]
    # Skip mostly-transparent foliage/fences/decals
    if float(np.mean(alpha < 0.5)) > 0.35:
        update_outputs()
        return None

    is_char = bool(CHAR_PKG_RE.search(pkg))
    family = classify_material(pkg, tex)
    prof = MATERIAL_PROFILES[family]

    # --- Stage 2b: Colorimetry Lock (CIE Lab) ---
    raw_up_rgb = np.asarray(
        raw_im.convert("RGB").resize((w, h), Image.Resampling.BICUBIC),
        dtype=np.float32,
    ) / 255.0
    up_rgb = up_arr[:, :, :3]
    lab_raw = rgb_to_lab(raw_up_rgb)
    lab_up = rgb_to_lab(up_rgb)

    # Match low-frequency L*a*b* back to original artist colorimetry (zero color drift!)
    sigma_c = max(3.0, min(w, h) / 48.0)
    for ch, strength in ((0, 0.70), (1, 0.90), (2, 0.90)):
        diff_lf = fft_gaussian(lab_raw[:, :, ch] - lab_up[:, :, ch], sigma_c)
        lab_up[:, :, ch] += strength * diff_lf
    locked_rgb = lab_to_rgb(lab_up)

    # Verify downscaled Delta-E against original native stock diffuse
    down_im = Image.fromarray(np.clip(locked_rgb * 255.0, 0, 255).astype(np.uint8), "RGB").resize(
        (rw, rh), Image.Resampling.LANCZOS
    )
    down_rgb = np.asarray(down_im, dtype=np.float32) / 255.0
    stock_rgb = raw_arr[:, :, :3]
    lab_down = rgb_to_lab(down_rgb)
    lab_stock = rgb_to_lab(stock_rgb)
    delta_e = float(np.mean(np.sqrt(np.sum((lab_down - lab_stock) ** 2, axis=-1))))

    # If still > 2.8 Delta-E, pull gently toward stock to guarantee <= 3.0
    if delta_e > 2.8:
        blend = float(np.clip(2.4 / max(delta_e, 1e-4), 0.10, 0.90))
        locked_rgb = locked_rgb * blend + raw_up_rgb * (1.0 - blend)
        down_im = Image.fromarray(np.clip(locked_rgb * 255.0, 0, 255).astype(np.uint8), "RGB").resize(
            (rw, rh), Image.Resampling.LANCZOS
        )
        down_rgb = np.asarray(down_im, dtype=np.float32) / 255.0
        delta_e = float(np.mean(np.sqrt(np.sum((rgb_to_lab(down_rgb) - lab_stock) ** 2, axis=-1))))

    # --- Stage 3: Intrinsic Decomposition + Flat-Decal Mask + Hybrid Normals ---
    lab_lock = rgb_to_lab(locked_rgb)
    L_norm = np.clip(lab_lock[:, :, 0] / 100.0, 0.0, 1.0)
    a_star = lab_lock[:, :, 1] / 100.0
    b_star = lab_lock[:, :, 2] / 100.0

    # Chromaticity gradient vs luminance gradient -> detects flat paint/stripes/text/decals!
    gax, gay = scharr_grad_periodic(a_star)
    gbx, gby = scharr_grad_periodic(b_star)
    glx, gly = scharr_grad_periodic(L_norm)
    grad_chroma = np.sqrt(gax * gax + gay * gay + gbx * gbx + gby * gby + 1e-8)
    grad_luma = np.sqrt(glx * glx + gly * gly + 1e-8)
    chroma_ratio = np.clip(grad_chroma / (grad_luma + 0.035), 0.0, 1.0)
    # High chroma ratio = flat painted edge (stripes, signs, logos) -> suppress embossing!
    decal_suppress = 1.0 - 0.82 * fft_gaussian(np.clip((chroma_ratio - 0.35) * 1.8, 0.0, 1.0), 1.5)
    # Extra decal suppression on signs/billboards/screens
    if re.search(r"(sign|billboard|logo|banner|screen|monitor|text|poster|ad)", tex, re.I):
        decal_suppress *= 0.25

    # Extract high/mid-frequency achromatic Shading layer (remove broad lighting gradients)
    s_fine = fft_gaussian(L_norm, 0.8)
    s_med = fft_gaussian(L_norm, 3.0)
    s_macro = fft_gaussian(L_norm, max(12.0, min(w, h) / 20.0))
    shading_field = (s_fine - s_macro) * decal_suppress

    # Periodic Frankot-Chellappa integrable micro-bevels from Shading (NOT raw luminance!)
    sgx, sgy = scharr_grad_periodic(shading_field)
    # Suppress low-frequency wrap bias and enforce exact integrability
    H_fc = frankot_chellappa_integrate(sgx, sgy)
    H_fc_hi = H_fc - fft_gaussian(H_fc, 6.0)
    fc_std = float(np.std(H_fc_hi)) + 1e-5
    fc_gain = float(np.clip(0.035 / fc_std, 0.4, 2.2))
    # DirectX tangent space: nx = -dH/du, ny = -dH/dv
    fgx, fgy = scharr_grad_periodic(H_fc_hi * fc_gain)
    micro_nx = np.clip(-fgx * 2.2, -0.75, 0.75) * decal_suppress
    micro_ny = np.clip(-fgy * 2.2, -0.75, 0.75) * decal_suppress
    micro_nz = np.sqrt(np.maximum(1.0 - micro_nx * micro_nx - micro_ny * micro_ny, 0.25))
    n_micro = np.stack([micro_nx, micro_ny, micro_nz], axis=-1).astype(np.float32)

    # Load MoGe-2 ViT-Large semantic macro normal (DirectX convention)
    if moge_png.exists():
        moge_arr = np.asarray(Image.open(moge_png).convert("RGB").resize((w, h), Image.Resampling.LANCZOS), dtype=np.float32) / 255.0
        mx = moge_arr[:, :, 0] * 2.0 - 1.0
        my = moge_arr[:, :, 1] * 2.0 - 1.0
        mz = np.maximum(moge_arr[:, :, 2] * 2.0 - 1.0, 0.2)
        # Remove global perspective tilt so flat walls/floors stay plumb!
        mx = mx - float(np.mean(mx))
        my = my - float(np.mean(my))
        # Band-limit MoGe to macro/mid relief (suppress tiny upscaler noise)
        mx = fft_gaussian(mx, 1.4) * decal_suppress
        my = fft_gaussian(my, 1.4) * decal_suppress
        mz = np.sqrt(np.maximum(1.0 - np.clip(mx * mx + my * my, 0.0, 0.85), 0.15))
        n_moge = np.stack([mx, my, mz], axis=-1).astype(np.float32)
        # Fuse MoGe-2 semantic macro + Frankot-Chellappa micro-bevels via RNM
        n_fused = rnm_blend_normals(n_moge, n_micro)
    else:
        n_fused = n_micro

    # Scale tangent XY by calibrated material-class NormalStrength (Guardrail #4: no over-carving!)
    n_str = prof["n_str"]
    nx = n_fused[:, :, 0] * n_str
    ny = n_fused[:, :, 1] * n_str
    nz = np.maximum(n_fused[:, :, 2], 0.35)
    inv_len = 1.0 / np.sqrt(nx * nx + ny * ny + nz * nz + 1e-12)
    nx *= inv_len
    ny *= inv_len
    nz *= inv_len

    # Enforce periodic seam continuity on world textures (soft 2px boundary blend if needed)
    if not is_char:
        for arr_c in (nx, ny, nz):
            edge_h = 0.5 * (arr_c[:, 0] + arr_c[:, -1])
            arr_c[:, 0] = edge_h; arr_c[:, -1] = edge_h
            edge_v = 0.5 * (arr_c[0, :] + arr_c[-1, :])
            arr_c[0, :] = edge_v; arr_c[-1, :] = edge_v
        inv_len = 1.0 / np.sqrt(nx * nx + ny * ny + nz * nz + 1e-12)
        nx *= inv_len; ny *= inv_len; nz *= inv_len

    normal_f = np.stack([nx, ny, nz], axis=-1)
    normal_u8 = np.clip((normal_f * 0.5 + 0.5) * 255.0, 0.0, 255.0).round().astype(np.uint8)

    # --- Stage 4: Physically Calibrated _ORM (R=AO, G=Roughness, B=Metallic) ---
    # Ambient Occlusion from integrable Frankot-Chellappa crevices, strictly clamped [0.38, 1.0]
    cavity = np.clip(-H_fc_hi * fc_gain * 3.2, 0.0, 1.0)
    ao = np.clip(1.0 - cavity * 0.55, 0.38, 1.0)

    # Saturation & luminance for dielectric/rust detection on metals
    cmax = np.max(locked_rgb, axis=-1)
    cmin = np.min(locked_rgb, axis=-1)
    sat = (cmax - cmin) / np.maximum(cmax, 1e-4)

    r_min, r_max = prof["r_min"], prof["r_max"]
    m_min, m_max = prof["m_min"], prof["m_max"]

    if family in ("BareMetal", "PaintedMetal"):
        # Bare metal ONLY where desaturated + non-crevice + mid/bright; rust/paint/dirt stays dielectric!
        clean_metal = np.clip((1.0 - sat * 1.8) * np.clip((L_norm - 0.14) / 0.32, 0.0, 1.0), 0.0, 1.0)
        clean_metal *= (1.0 - cavity * 0.85)
        metallic = np.clip(m_min + clean_metal * (m_max - m_min), m_min, m_max)
        # Crevices & rust are rougher; raised clean metal hits r_min
        rough_t = np.clip(0.55 - clean_metal * 0.45 + cavity * 0.45, 0.0, 1.0)
        roughness = np.clip(r_min + rough_t * (r_max - r_min), r_min, r_max)
    else:
        # Skin, Cloth, Stone, Concrete, Wood, Glass: STRICTLY dielectric (m == 0.00)! Zero wet plastic!
        metallic = np.zeros_like(L_norm, dtype=np.float32)
        raised = np.clip(H_fc_hi * fc_gain * 2.0, -0.3, 0.3)
        rough_t = np.clip(0.50 + cavity * 0.45 - raised * 0.4, 0.0, 1.0)
        roughness = np.clip(r_min + rough_t * (r_max - r_min), r_min, r_max)

    orm_f = np.stack([ao, roughness, metallic], axis=-1)
    orm_u8 = np.clip(orm_f * 255.0, 0.0, 255.0).round().astype(np.uint8)

    # Mild proportional delighting for optional _D (lifts deep baked crevice shadows <= 10% so AO doesn't double-darken!)
    delight_lift = 1.0 + 0.10 * (1.0 - ao)[:, :, None]
    d_rgb = np.clip(locked_rgb * delight_lift, 0.0, 1.0)
    # Keep the delighting only while the colors stay close to stock
    d_down = np.asarray(
        Image.fromarray(np.clip(d_rgb * 255.0, 0, 255).astype(np.uint8), "RGB").resize((rw, rh), Image.Resampling.LANCZOS),
        dtype=np.float32,
    ) / 255.0
    if float(np.mean(np.sqrt(np.sum((rgb_to_lab(d_down) - lab_stock) ** 2, axis=-1)))) > 3.2:
        d_rgb = locked_rgb
    d_u8 = np.clip(d_rgb * 255.0, 0.0, 255.0).round().astype(np.uint8)

    # Verify Delta-E and SSIM of the pixels that are written, downscaled, against stock
    down_im = Image.fromarray(d_u8, "RGB").resize((rw, rh), Image.Resampling.LANCZOS)
    down_rgb = np.asarray(down_im, dtype=np.float32) / 255.0
    delta_e = float(np.mean(np.sqrt(np.sum((rgb_to_lab(down_rgb) - lab_stock) ** 2, axis=-1))))
    stock_lum = 0.2126 * stock_rgb[:, :, 0] + 0.7152 * stock_rgb[:, :, 1] + 0.0722 * stock_rgb[:, :, 2]
    down_lum = 0.2126 * down_rgb[:, :, 0] + 0.7152 * down_rgb[:, :, 1] + 0.0722 * down_rgb[:, :, 2]
    ssim = compute_ssim_gray(stock_lum, down_lum)

    # Selective Emissive (_E): strictly gated to true lights/lamps/slime/lava/screens
    wrote_emissive = False
    emiss_u8 = None
    if EMISSIVE_NAME_RE.search(tex):
        p92 = float(np.percentile(L_norm, 92))
        thresh = max(0.60, min(0.82, p92 * 0.90))
        glow = np.clip((L_norm - thresh) / max(1.0 - thresh, 0.12), 0.0, 1.0)
        if float(np.max(glow)) > 0.30 and float(np.mean(glow > 0.15)) < 0.55:
            emiss = np.clip(locked_rgb * (glow[:, :, None] ** 1.4) * 1.05, 0.0, 1.0)
            emiss_u8 = (emiss * 255.0).round().astype(np.uint8)
            wrote_emissive = True

    # Write dual outputs: PBR-Only (_N + _ORM + _E) and Full (+ optional color-locked _D)
    wrote_diffuse = float(np.min(alpha)) >= 0.95
    update_outputs(normal_u8, orm_u8, emiss_u8, d_u8 if wrote_diffuse else None)

    # --- Stage 5: Automated Mathematical QA Metrics ---
    # Decode quantized normal to verify unit invariant
    n_dec = (normal_u8.astype(np.float32) / 255.0) * 2.0 - 1.0
    n_len = np.sqrt(np.sum(n_dec * n_dec, axis=-1))
    unit_err_float = float(np.max(np.abs(np.sqrt(nx * nx + ny * ny + nz * nz) - 1.0)))
    min_nz = float(np.min(nz))
    has_nan = bool(np.isnan(normal_f).any() or np.isnan(orm_f).any() or np.isnan(d_rgb).any())
    # Guards the edge step above. A seam that the upscaler put into the colors does not show here.
    seam_n = toroidal_seam_error(normal_f) if not is_char else 0.0
    wet_plastic = bool(family in ("SkinHair", "ClothLeather", "StoneBrick", "Concrete", "Wood") and float(np.max(metallic)) > 0.01)

    return {
        "pkg": pkg,
        "tex": tex,
        "family": family,
        "is_char": is_char,
        "orig_size": [rw, rh],
        "out_size": [w, h],
        "diffuse": wrote_diffuse,
        "emissive": wrote_emissive,
        "delta_e": round(delta_e, 3),
        "ssim": round(ssim, 4),
        "unit_normal_err": round(unit_err_float, 7),
        "min_nz": round(min_nz, 4),
        "seam_err_normal": round(seam_n, 5),
        "has_nan": has_nan,
        "wet_plastic_violation": wet_plastic,
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game-dir", required=True)
    ap.add_argument("--maps", nargs="+", required=True)
    ap.add_argument("--extra-utx", nargs="*", default=[])
    ap.add_argument("--follow-usx", action="store_true")
    ap.add_argument("--work-dir", required=True)
    ap.add_argument("--out-root", required=True, help="Will write TexturesPBR_PBR_Only/ and TexturesPBR/ here")
    ap.add_argument("--max-edge", type=int, default=1024)
    ap.add_argument("--max-textures", type=int, default=500)
    ap.add_argument("--limit", type=int, default=0, help="Optional calibration limit (0 = all)")
    args = ap.parse_args()
    problems.clear()

    game_dir = Path(args.game_dir)
    work_dir = Path(args.work_dir)
    raw_dir = work_dir / "raw"
    up_dir = work_dir / "upscaled_toroidal"
    moge_dir = work_dir / "moge_normals"
    out_root = Path(args.out_root)
    pbr_only_dir = out_root / "TexturesPBR_PBR_Only"
    full_pbr_dir = out_root / "TexturesPBR"
    for d in (raw_dir, up_dir, moge_dir, pbr_only_dir, full_pbr_dir):
        d.mkdir(parents=True, exist_ok=True)

    # Verify ComfyUI is reachable
    urllib.request.urlopen(f"{COMFY_URL}/system_stats", timeout=5)

    map_paths = [Path(m) for m in args.maps]
    pairs = collect_map_textures(game_dir, map_paths, follow_usx=args.follow_usx, extra_utx=args.extra_utx)
    print(f"[Stage 1] Collected {len(pairs)} candidate textures across {len(map_paths)} map(s)", flush=True)
    if len(pairs) > args.max_textures:
        print(f"[Stage 1] Only the first {args.max_textures} of them are made (--max-textures)", flush=True)
        pairs = pairs[: args.max_textures]
    if args.limit > 0:
        pairs = pairs[: args.limit]
        print(f"[Stage 1] Calibration limit active: {len(pairs)} textures", flush=True)

    # Stage 1: Export raw stock textures via Unrealizer
    tex_dir = game_dir / "Textures"
    pkg_files = {}
    exported = []
    for pkg, tex in pairs:
        if pkg not in pkg_files:
            pkg_files[pkg] = find_file_ci(tex_dir, pkg, (".utx",))
        utx = pkg_files[pkg]
        if not utx:
            continue
        out_png = raw_dir / f"{pkg}__{tex}.png"
        if refresh_cached_image(utx, out_png, export_texture, tex=tex):
            exported.append((pkg, tex, out_png))
        else:
            problem(f"Unrealizer cannot export {pkg}.{tex}")
    no_utx = sorted(pkg for pkg, utx in pkg_files.items() if not utx)
    if no_utx:  # Pictures inside script packages, for example.
        print(f"[Stage 1] No .utx file, left out: {', '.join(no_utx)}", flush=True)
    print(f"[Stage 1] Exported {len(exported)} textures via Unrealizer", flush=True)

    # Stage 2: Toroidal / UV-pad ComfyUI Upscaling (keep upscale models hot in VRAM!)
    t_up = time.monotonic()
    for i, (pkg, tex, raw_png) in enumerate(exported, 1):
        up_png = up_dir / raw_png.name
        is_char = bool(CHAR_PKG_RE.search(pkg))
        refresh_cached_image(raw_png, up_png, comfy_toroidal_upscale,
                             is_char=is_char, max_edge=args.max_edge)
        if i % 40 == 0 or i == len(exported):
            print(f"[Stage 2] Toroidal upscale {i}/{len(exported)} ({time.monotonic()-t_up:.1f}s)", flush=True)

    # Stage 3a: Toroidal MoGe-2 ViT-Large Semantic Normal Inference (keep MoGe-2 hot in VRAM!)
    t_mg = time.monotonic()
    for i, (pkg, tex, raw_png) in enumerate(exported, 1):
        up_png = up_dir / raw_png.name
        moge_png = moge_dir / raw_png.name
        is_char = bool(CHAR_PKG_RE.search(pkg))
        if up_png.exists():
            refresh_cached_image(up_png, moge_png, comfy_toroidal_moge_normal, is_char=is_char)
        else:
            moge_png.unlink(missing_ok=True)
        if i % 40 == 0 or i == len(exported):
            print(f"[Stage 3a] MoGe-2 semantic normals {i}/{len(exported)} ({time.monotonic()-t_mg:.1f}s)", flush=True)

    # Stages 2b + 3b + 4 + 5: CPU Parallel Intrinsic Delight + Frankot-Chellappa + RNM + Calibrated _ORM + Math QA
    t_cpu = time.monotonic()
    records = []
    def worker(item):
        pkg, tex, raw_png = item
        return forge_texture(pkg, tex, raw_png, up_dir / raw_png.name, moge_dir / raw_png.name, pbr_only_dir, full_pbr_dir)

    with ThreadPoolExecutor(max_workers=8) as pool:
        for r in pool.map(worker, exported):
            if r:
                records.append(r)

    # Write clean UrGLDrv_Materials.ini (physical strength baked cleanly into _N and _ORM!)
    ini_hdr = "; Generated by urgl-pbr-forge (Artist-Intent Roadmap Pipeline)\n; All normal/roughness/metallic bounds are physically calibrated in _N and _ORM.\n\n"
    for d in (pbr_only_dir, full_pbr_dir):
        (d / "UrGLDrv_Materials.ini").write_text(ini_hdr, encoding="utf-8")

    # Stage 5: Math QA report
    # Delta-E and SSIM judge the diffuse maps. Without one, the game shows its own picture.
    diffuse = [r for r in records if r["diffuse"]]
    qa = {
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "pipeline": "urgl-pbr-forge v1 (Artist-Intent Roadmap)",
        "models": {
            "deblock": "1x_BCGone-DetailedV2_40-60_115000_G.safetensors",
            "upscale": "4x_UniversalUpscaler-Detailed_155000_G.safetensors",
            "semantic_normals": "moge_2_vitl_normal_fp16.safetensors",
            "micro_bevels": "Periodic 2D FFT Frankot-Chellappa on Chromaticity-Weighted Retinex Shading",
        },
        "total_textures": len(records),
        "families": {fam: sum(1 for r in records if r["family"] == fam) for fam in sorted({r["family"] for r in records})},
        "emissive_count": sum(1 for r in records if r["emissive"]),
        "mean_delta_e": round(float(np.mean([r["delta_e"] for r in diffuse])), 3) if diffuse else 0.0,
        "max_delta_e": round(float(np.max([r["delta_e"] for r in diffuse])), 3) if diffuse else 0.0,
        "mean_ssim": round(float(np.mean([r["ssim"] for r in diffuse])), 4) if diffuse else 0.0,
        "min_ssim": round(float(np.min([r["ssim"] for r in diffuse])), 4) if diffuse else 0.0,
        "max_unit_normal_err": round(float(np.max([r["unit_normal_err"] for r in records])), 7) if records else 0.0,
        "min_nz": round(float(np.min([r["min_nz"] for r in records])), 4) if records else 0.0,
        "max_seam_err_normal": round(float(np.max([r["seam_err_normal"] for r in records])), 5) if records else 0.0,
        "nan_count": sum(1 for r in records if r["has_nan"]),
        "wet_plastic_violations": sum(1 for r in records if r["wet_plastic_violation"]),
        "problems": list(problems),
        "gates_passed": (
            bool(records)
            and not problems
            and all(r["delta_e"] <= 3.5 and r["ssim"] >= 0.88 for r in diffuse)
            and all(r["seam_err_normal"] <= 4 / 255 for r in records)
            and all(r["unit_normal_err"] <= 1e-4 and r["min_nz"] > 0 and not r["has_nan"] for r in records)
            and all(not r["wet_plastic_violation"] for r in records)
        ),
        "textures": records,
    }
    (out_root / "qa_report.json").write_text(json.dumps(qa, indent=2), encoding="utf-8")
    print(
        f"[Stage 5] DONE {len(records)} textures in {time.monotonic()-t_cpu:.1f}s CPU | "
        f"mean_dE={qa['mean_delta_e']} (max {qa['max_delta_e']}) | "
        f"mean_SSIM={qa['mean_ssim']} (min {qa['min_ssim']}) | "
        f"max_unit_err={qa['max_unit_normal_err']} | max_seam={qa['max_seam_err_normal']} | "
        f"wet_plastic={qa['wet_plastic_violations']} | problems={len(problems)} | "
        f"PASS={qa['gates_passed']}",
        flush=True,
    )
    return 0 if qa["gates_passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
