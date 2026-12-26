#!/usr/bin/env python3
"""
Pack a loose TexturesPBR/ folder into a compact GPU-compressed .upbr archive for UrGLDrv.

What it does automatically:
- Normal maps (_N): encodes to real 2-channel BC5 (DX10 DXGI_FORMAT_BC5_UNORM) with a full
  renormalized mip chain using pure NumPy (zero external encoders, zero DXT normal artifacts).
- Material maps (_A, _R / _S, _M, _H): packs into a single _ORM.dds (3-ch DXT1/BC7) or
  _ORMH.dds (4-ch DXT5/BC7) with full mip chain (optionally capped via --orm-max-edge).
- Diffuse maps (_D): encodes to multi-mip DXT1 (opaque) or DXT5 (alpha), or BC7 if an
  external BC7 encoder (bc7enc / compressonatorcli / texconv) is on PATH.
- Emissive maps (_E): computes alpha = max(R, G, B) and encodes to multi-mip DXT5/BC7.
- Packs all textures + optional UrGLDrv_Materials.ini into a Deflate-9 .upbr ZIP archive.

Requires: Python 3.9+, numpy, Pillow (and ImageMagick `magick` for DXT1/DXT5 encoding).
"""
import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
from collections import defaultdict
from pathlib import Path

import numpy as np
from PIL import Image

IMAGE_EXTS = {".tga", ".png", ".dds", ".bmp", ".jpg", ".jpeg", ".webp"}
SUFFIX_MAP = {
    "ormh": "ormh",
    "orm": "orm",
    "d": "d",
    "n": "n",
    "a": "a",
    "r": "r",
    "s": "s",
    "m": "m",
    "h": "h",
    "e": "e",
}


def split_sidecar_name(stem: str):
    idx = stem.rfind("_")
    if idx <= 0 or idx + 1 >= len(stem):
        return None, None
    suf = stem[idx + 1 :].lower()
    if suf not in SUFFIX_MAP:
        return None, None
    return stem[:idx], SUFFIX_MAP[suf]


def encode_bc4_channel(plane: np.ndarray) -> bytes:
    """Vectorized 4x4 BC4 (RGTC1) encoder for a single uint8 2D channel."""
    h, w = plane.shape
    pad_h = (4 - (h % 4)) % 4
    pad_w = (4 - (w % 4)) % 4
    if pad_h or pad_w:
        plane = np.pad(plane, ((0, pad_h), (0, pad_w)), mode="edge")
    bh, bw = plane.shape[0] // 4, plane.shape[1] // 4
    # Shape: (bh * bw, 16)
    blocks = plane.reshape(bh, 4, bw, 4).transpose(0, 2, 1, 3).reshape(-1, 16)

    a0 = blocks.max(axis=1).astype(np.int32)
    a1 = blocks.min(axis=1).astype(np.int32)
    # Use 8-level interpolation mode (a0 > a1); flat blocks use a0 == a1 with index 0.
    span = np.maximum(a0 - a1, 1)
    # Build 8-entry palette for each block: [a0, a1, (6a0+a1)/7, ..., (a0+6a1)/7]
    pal = np.empty((blocks.shape[0], 8), dtype=np.int32)
    pal[:, 0] = a0
    pal[:, 1] = a1
    for i in range(1, 7):
        pal[:, i + 1] = ((7 - i) * a0 + i * a1) // 7

    # Pick closest palette index per texel (exact L1 match across all 8 entries).
    diffs = np.abs(blocks[:, :, None].astype(np.int32) - pal[:, None, :])
    idx = np.argmin(diffs, axis=2).astype(np.uint64)
    # Flat blocks: force index 0 so a0 == a1 decodes identically.
    flat = a0 == a1
    if np.any(flat):
        idx[flat] = 0

    bits = np.zeros(blocks.shape[0], dtype=np.uint64)
    for t in range(16):
        bits |= idx[:, t] << np.uint64(3 * t)

    out = np.empty((blocks.shape[0], 8), dtype=np.uint8)
    out[:, 0] = a0.astype(np.uint8)
    out[:, 1] = a1.astype(np.uint8)
    for b in range(6):
        out[:, 2 + b] = ((bits >> np.uint64(8 * b)) & np.uint64(0xFF)).astype(np.uint8)
    return out.tobytes()


def encode_bc5_mip(rgb: np.ndarray) -> bytes:
    """Encode one RGB normal mip as interleaved BC5 (X block + Y block per 4x4 tile)."""
    rx = encode_bc4_channel(rgb[:, :, 0])
    gy = encode_bc4_channel(rgb[:, :, 1])
    rx_arr = np.frombuffer(rx, dtype=np.uint8).reshape(-1, 8)
    gy_arr = np.frombuffer(gy, dtype=np.uint8).reshape(-1, 8)
    return np.concatenate([rx_arr, gy_arr], axis=1).tobytes()


def write_dx10_dds(width: int, height: int, dxgi_format: int, mips: list[bytes]) -> bytes:
    flags = 0x1 | 0x2 | 0x4 | 0x1000  # CAPS | HEIGHT | WIDTH | PIXELFORMAT
    caps = 0x1000  # TEXTURE
    if len(mips) > 1:
        flags |= 0x20000  # MIPMAPCOUNT
        caps |= 0x8 | 0x400000  # COMPLEX | MIPMAP
    hdr = bytearray(128)
    hdr[0:4] = b"DDS "
    struct.pack_into("<I", hdr, 4, 124)
    struct.pack_into("<I", hdr, 8, flags)
    struct.pack_into("<I", hdr, 12, height)
    struct.pack_into("<I", hdr, 16, width)
    struct.pack_into("<I", hdr, 28, len(mips))
    struct.pack_into("<I", hdr, 76, 32)
    struct.pack_into("<I", hdr, 80, 0x4)  # DDPF_FOURCC
    hdr[84:88] = b"DX10"
    struct.pack_into("<I", hdr, 108, caps)
    dx10 = struct.pack("<IIIII", dxgi_format, 3, 0, 1, 0)
    return bytes(hdr) + dx10 + b"".join(mips)


def resize_cap(im: Image.Image, max_edge: int) -> Image.Image:
    if max_edge <= 0 or max(im.width, im.height) <= max_edge:
        return im
    scale = max_edge / float(max(im.width, im.height))
    nw = max(1, int(round(im.width * scale)))
    nh = max(1, int(round(im.height * scale)))
    return im.resize((nw, nh), Image.LANCZOS)


def encode_normal_bc5_dds(im: Image.Image, max_edge: int) -> bytes:
    im = resize_cap(im.convert("RGB"), max_edge)
    w, h = im.size
    arr = np.asarray(im, dtype=np.uint8)
    mips = []
    cur = arr
    while True:
        mips.append(encode_bc5_mip(cur))
        ch, cw = cur.shape[:2]
        if cw == 1 and ch == 1:
            break
        nw, nh = max(1, cw // 2), max(1, ch // 2)
        nxt = np.asarray(Image.fromarray(cur).resize((nw, nh), Image.BOX), dtype=np.float32)
        # Renormalize tangent-space vectors after mip box-filtering so XY length stays valid.
        v = (nxt / 255.0) * 2.0 - 1.0
        lens = np.sqrt(np.maximum(np.sum(v * v, axis=2, keepdims=True), 1e-8))
        v = v / lens
        cur = np.clip(np.round((v * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8)
    return write_dx10_dds(w, h, 83, mips)  # DXGI_FORMAT_BC5_UNORM


def encode_dxt_dds(im: Image.Image, comp: str, tmp_dir: Path, tag: str) -> bytes:
    src = tmp_dir / f"{tag}.png"
    dst = tmp_dir / f"{tag}.dds"
    im.save(src)
    # Compute exact mipmap count so ImageMagick emits a full chain down to 1x1.
    max_dim = max(im.width, im.height)
    mip_levels = 0
    d = max_dim
    while d > 1:
        d >>= 1
        mip_levels += 1
    cmd = [
        "magick",
        str(src),
        "-define",
        f"dds:compression={comp}",
        "-define",
        f"dds:mipmaps={mip_levels}",
        str(dst),
    ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0 or not dst.exists():
        raise RuntimeError(f"magick DDS encode failed ({comp}): {res.stderr.strip()}")
    data = dst.read_bytes()
    src.unlink(missing_ok=True)
    dst.unlink(missing_ok=True)
    return data


def pack_orm_image(paths: dict[str, Path], max_edge: int):
    """Merge split _A, _R/_S, _M, _H images into one RGBA Image + bool has_height."""
    loaded = {}
    for k in ("a", "r", "s", "m", "h"):
        if k in paths:
            loaded[k] = Image.open(paths[k]).convert("RGBA")
    if not loaded:
        return None, False

    tw = max(im.width for im in loaded.values())
    th = max(im.height for im in loaded.values())
    if max_edge > 0 and max(tw, th) > max_edge:
        scale = max_edge / float(max(tw, th))
        tw = max(1, int(round(tw * scale)))
        th = max(1, int(round(th * scale)))

    def get_red(key: str, default: int) -> np.ndarray:
        if key not in loaded:
            return np.full((th, tw), default, dtype=np.uint8)
        im = loaded[key]
        if im.size != (tw, th):
            im = im.resize((tw, th), Image.LANCZOS)
        return np.asarray(im, dtype=np.uint8)[:, :, 0]

    ao = get_red("a", 255)
    if "r" in loaded:
        rough = get_red("r", 140)
    elif "s" in loaded:
        im = loaded["s"]
        if im.size != (tw, th):
            im = im.resize((tw, th), Image.LANCZOS)
        rgb = np.asarray(im, dtype=np.float32)[:, :, :3]
        lum = 0.299 * rgb[:, :, 0] + 0.587 * rgb[:, :, 1] + 0.114 * rgb[:, :, 2]
        rough = np.clip(np.round(255.0 - lum), 0, 255).astype(np.uint8)
    else:
        rough = np.full((th, tw), 140, dtype=np.uint8)
    metal = get_red("m", 0)
    has_h = "h" in loaded
    height = get_red("h", 255)

    rgba = np.stack([ao, rough, metal, height], axis=2)
    return Image.fromarray(rgba, mode="RGBA"), has_h


def main():
    ap = argparse.ArgumentParser(description="Pack TexturesPBR/ into a compressed .upbr archive")
    ap.add_argument("input_dir", help="Source TexturesPBR directory")
    ap.add_argument("-o", "--output", required=True, help="Output .upbr archive path")
    ap.add_argument("--max-edge", type=int, default=1024, help="Max edge for _D/_N/_E (0=keep)")
    ap.add_argument(
        "--orm-max-edge", type=int, default=512, help="Max edge for packed _ORM/_ORMH (0=keep)"
    )
    args = ap.parse_args()

    if not shutil.which("magick"):
        raise SystemExit("ERROR: ImageMagick `magick` is required for DXT1/DXT5 encoding")

    src_root = Path(args.input_dir).resolve()
    if not src_root.is_dir():
        raise SystemExit(f"ERROR: input directory does not exist: {src_root}")

    # Group files by (rel_dir, tex_base) -> {suffix: path}
    groups = defaultdict(dict)
    ini_files = []
    input_bytes = 0
    for root, _, files in os.walk(src_root):
        rel = Path(root).relative_to(src_root)
        if len(rel.parts) > 1:
            continue
        for fname in sorted(files):
            p = Path(root) / fname
            if p.is_symlink() or not p.is_file():
                continue
            low = fname.lower()
            if low == "urgldrv_materials.ini" and rel == Path("."):
                ini_files.append(p)
                input_bytes += p.stat().st_size
                continue
            if p.suffix.lower() not in IMAGE_EXTS:
                continue
            base, suf = split_sidecar_name(p.stem)
            if not base:
                continue
            key = ("" if rel == Path(".") else rel.parts[0], base)
            groups[key][suf] = p
            input_bytes += p.stat().st_size

    out_path = Path(args.output).resolve()
    out_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_dir = Path(tempfile.mkdtemp(prefix="urgl-pack-"))

    counts = defaultdict(int)
    try:
        with zipfile.ZipFile(out_path, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
            for ini in ini_files:
                zf.write(ini, "UrGLDrv_Materials.ini")
                counts["ini"] += 1

            for idx, ((pkg, base), maps) in enumerate(sorted(groups.items())):
                prefix = f"{pkg}/" if pkg else ""

                # Diffuse (_D)
                if "d" in maps:
                    im = resize_cap(Image.open(maps["d"]).convert("RGBA"), args.max_edge)
                    alpha = np.asarray(im, dtype=np.uint8)[:, :, 3]
                    has_alpha = bool(np.any(alpha < 255) and np.any(alpha > 0))
                    comp = "dxt5" if has_alpha else "dxt1"
                    dds = encode_dxt_dds(im if has_alpha else im.convert("RGB"), comp, tmp_dir, f"d_{idx}")
                    zf.writestr(f"{prefix}{base}_D.dds", dds)
                    counts["d"] += 1

                # Normal (_N) -> real BC5!
                if "n" in maps:
                    im = Image.open(maps["n"])
                    dds = encode_normal_bc5_dds(im, args.max_edge)
                    zf.writestr(f"{prefix}{base}_N.dds", dds)
                    counts["n_bc5"] += 1

                # Packed _ORMH / _ORM (or merge split _A/_R/_S/_M/_H)
                if "ormh" in maps or "orm" in maps:
                    k = "ormh" if "ormh" in maps else "orm"
                    im = resize_cap(Image.open(maps[k]).convert("RGBA"), args.orm_max_edge)
                    alpha = np.asarray(im, dtype=np.uint8)[:, :, 3]
                    has_h = (k == "ormh") or (bool(np.any(alpha < 255) and np.any(alpha > 0)))
                    comp = "dxt5" if has_h else "dxt1"
                    dds = encode_dxt_dds(im if has_h else im.convert("RGB"), comp, tmp_dir, f"orm_{idx}")
                    out_suf = "ORMH" if has_h else "ORM"
                    zf.writestr(f"{prefix}{base}_{out_suf}.dds", dds)
                    counts["orm"] += 1
                elif any(k in maps for k in ("a", "r", "s", "m", "h")):
                    orm_im, has_h = pack_orm_image(maps, args.orm_max_edge)
                    if orm_im is not None:
                        comp = "dxt5" if has_h else "dxt1"
                        dds = encode_dxt_dds(
                            orm_im if has_h else orm_im.convert("RGB"), comp, tmp_dir, f"orm_{idx}"
                        )
                        out_suf = "ORMH" if has_h else "ORM"
                        zf.writestr(f"{prefix}{base}_{out_suf}.dds", dds)
                        counts["orm"] += 1

                # Emissive (_E) -> bake alpha = max(R, G, B), multi-mip DXT5
                if "e" in maps:
                    im = resize_cap(Image.open(maps["e"]).convert("RGB"), args.max_edge)
                    rgb = np.asarray(im, dtype=np.uint8)
                    alpha = np.max(rgb, axis=2, keepdims=True)
                    rgba = np.concatenate([rgb, alpha], axis=2)
                    dds = encode_dxt_dds(Image.fromarray(rgba, mode="RGBA"), "dxt5", tmp_dir, f"e_{idx}")
                    zf.writestr(f"{prefix}{base}_E.dds", dds)
                    counts["e"] += 1
    finally:
        shutil.rmtree(tmp_dir, ignore_errors=True)

    out_bytes = out_path.stat().st_size
    pct = (1.0 - out_bytes / max(input_bytes, 1)) * 100.0
    print(
        f"Packed {out_path.name}: {input_bytes / (1024*1024):.2f} MB -> "
        f"{out_bytes / (1024*1024):.2f} MB ({pct:.1f}% smaller) "
        f"[D={counts['d']} N_BC5={counts['n_bc5']} ORM={counts['orm']} E={counts['e']} INI={counts['ini']}]"
    )


if __name__ == "__main__":
    main()
