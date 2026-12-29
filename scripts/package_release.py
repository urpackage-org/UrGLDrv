#!/usr/bin/env python3
"""Pack the seven release archives and SHA256SUMS.txt.

Every archive holds a file called UrGLDrv.dll or UrGLDrv.so, so each library is checked first: it
must be for the right processor and name the game it was built for. The same input always gives the
same bytes.

    scripts/package_release.py --version v0.3.7 --windows-dir DIR --linux-dir build --out-dir DIR

The Windows folder holds the build_* folders that the scripts/build_*.bat files make.
"""

import argparse
import gzip
import hashlib
import io
import struct
import subprocess
import sys
import tarfile
import time
import zipfile
from pathlib import Path
from typing import NamedTuple

ROOT = Path(__file__).resolve().parents[1]
RELEASES = "https://github.com/urpackage-org/UrGLDrv/releases"
X64, X86 = 0x8664, 0x014C


class Target(NamedTuple):
    archive: str   # end of the archive's name
    library: str   # below --windows-dir or --linux-dir
    marker: bytes  # text that only this build contains
    machine: int   # processor in the PE or ELF header
    game: str
    other: str     # what to take instead, for the game people mix it up with


TARGETS = (
    Target("ut2004-win64-v3374.zip", "build_win64/UrGLDrv.dll", b"UT2004 v3374 (64-bit)", X64,
           "UT2004 v3374 (OldUnreal), 64-bit Windows",
           "UT2004 v3369 (retail and Steam) take ut2004-win32-v3369"),
    Target("ut2004-win32-v3369.zip", "build_win32/UrGLDrv.dll", b"UT2004 v3369 (32-bit)", X86,
           "UT2004 v3369 (retail and Steam), 32-bit Windows",
           "UT2004 v3374 (OldUnreal) take ut2004-win64-v3374"),
    Target("ut99-win64-v469f.zip", "build_ut99_win64/UrGLDrv.dll", b"UT99 v469f (64-bit)", X64,
           "UT99 v469f (OldUnreal), 64-bit Windows",
           "the 32-bit game take ut99-win32-v469f, for UT99 v436 (retail, Steam) ut99-win32-v436"),
    Target("ut99-win32-v469f.zip", "build_ut99_win32/UrGLDrv.dll", b"UT99 v469f (32-bit)", X86,
           "UT99 v469f (OldUnreal), 32-bit Windows",
           "the 64-bit game take ut99-win64-v469f, for UT99 v436 (retail, Steam) ut99-win32-v436"),
    Target("ut99-win32-v436.zip", "build_ut99_436_win32/UrGLDrv.dll", b"UT99 v436 (32-bit)", X86,
           "UT99 v436 (retail and Steam), 32-bit Windows",
           "UT99 v469f (OldUnreal) take ut99-win64-v469f or ut99-win32-v469f"),
    Target("ut2004-linux-x64-v3374.tar.gz", "UrGLDrv.so", b"Init (UT2004 v3374 Linux:", 0x3E,
           "UT2004 v3374 (OldUnreal), 64-bit Linux", ""),
    Target("ut99-linux-x64-v469f.tar.gz", "ut99/UrGLDrv.so", b"Init (UT99 v469f,", 0x3E,
           "UT99 v469f (OldUnreal), 64-bit Linux", ""),
)


def machine_of(data: bytes) -> int:
    """Processor of a complete Windows DLL or 64-bit Linux library, 0 for anything else."""
    if data[:5] == b"\x7fELF\x02" and len(data) >= 64:
        kind, machine = struct.unpack_from("<HH", data, 16)
        sections = struct.unpack_from("<Q", data, 40)[0]  # this table ends the file
        size, count = struct.unpack_from("<HH", data, 58)
        return machine if kind == 3 and len(data) >= sections + size * count else 0
    if data[:2] == b"MZ" and len(data) >= 64:
        pe = struct.unpack_from("<I", data, 60)[0]
        if data[pe:pe + 4] == b"PE\0\0" and len(data) >= pe + 24:
            machine, count = struct.unpack_from("<HH", data, pe + 4)
            optional, flags = struct.unpack_from("<HH", data, pe + 20)
            sections = pe + 24 + optional
            if flags & 0x2000 and len(data) >= sections + 40 * count:
                ends = [sum(struct.unpack_from("<II", data, sections + 40 * i + 16))
                        for i in range(count)]
                return machine if len(data) >= max(ends, default=0) else 0
    return 0


def check_library(target: Target, data: bytes) -> None:
    if machine_of(data) != target.machine:
        raise ValueError(f"{target.library} is not a complete library for the "
                         f"processor of {target.game}")
    if target.marker not in data:
        raise ValueError(f"{target.library} does not say that it is made for {target.game}")
    if b"libasan.so" in data or b"libubsan.so" in data:
        raise ValueError(f"{target.library} is a test build that needs sanitizer libraries")


def install_text(target: Target, version: str) -> str:
    ut99, linux = target.archive.startswith("ut99"), target.archive.endswith(".tar.gz")
    library = "UrGLDrv.so" if linux else "UrGLDrv.dll"
    game = "UnrealTournament" if ut99 else "UT2004"
    home = f"~/{'.utpg' if ut99 else '.ut2004'}/" if linux else ""
    settings = f"{home}System/{game}.ini"
    keys = ("GameRenderDevice", "WindowedRenderDevice") if ut99 else ("RenderDevice",)
    lines = [
        f"UrGLDrv {version} for {target.game}",
        "",
        "This download only works with that version of the game. Get the others from",
        RELEASES,
        "",
        "INSTALL",
        "1. Close the game.",
        f"2. Copy {library} and UrGLDrv.int from this System folder into the game's System folder.",
        f"3. Open {settings} and find [Engine.Engine].",
    ]
    if linux:
        lines += ["   (With -nohomedir the game uses the System folder next to the game instead.)"]
    lines += [
        "   Write down what is set there now, then change it to:",
        *(f"     {key}=UrGLDrv.UrGLRenderDevice" for key in keys),
        "4. Start the game.",
        "",
    ]
    if ut99 or linux:
        lines += [
            "UPDATING FROM v0.3.6 OR OLDER",
            f"The options that every renderer has, such as DetailTextures, moved to {game}.ini.",
            "If you had changed them for UrGLDrv, set them once more in the game. Its other",
            "settings stay in UrGLDrv.ini.",
            "",
        ]
    lines += ["IF THE GAME DOES NOT START WITH URGLDRV"]
    if linux:
        lines += [
            "Start the game from a terminal and look for UrGLDrv in what it prints.",
            '- "Can\'t find file for package UrGLDrv": UrGLDrv.so is not in the System folder,',
            "  or it is for another game or version.",
        ]
    else:
        lines += [
            f"Open System/{game}.log and search for UrGLDrv.",
            '- "Can\'t find file for package UrGLDrv" or "Load failed: 193":',
            "  UrGLDrv.dll is not in the System folder, or the download was damaged, or it is a",
            "  32-bit file in a 64-bit game or the other way round.",
            '- "is made for ... and does not fit this game": the file is for another version.',
            f"For {target.other}.",
        ]
    if ut99 and "v469f" in target.archive and not linux:
        lines += [
            "",
            "32-BIT OR 64-BIT?",
            "Both kinds of UT99 v469f use the System folder. Look for Virt= in the log:",
            "  Init: Memory total: Phys=... Pagef=... Virt=4095M",
            "4095M or less: 32-bit game. A much longer number like 134217727M: 64-bit game.",
        ]
    lines += [
        "",
        "UNINSTALL",
        f"Put the old settings back in {settings}.",
        f"Then delete {library}, UrGLDrv.int and, if there is one, UrGLDrv.ini.",
        "",
        "README.md has all settings and texture pack instructions.",
    ]
    return "\n".join(lines) + "\n"


def write_zip(path: Path, files: dict[str, bytes], when: int) -> None:
    with zipfile.ZipFile(path, "w") as archive:
        for name, data in files.items():
            info = zipfile.ZipInfo(name, time.gmtime(when)[:6])
            info.compress_type = zipfile.ZIP_DEFLATED
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            archive.writestr(info, data, compresslevel=9)


def write_tar(path: Path, files: dict[str, bytes], when: int) -> None:
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.GNU_FORMAT) as archive:
        for name, data in files.items():
            info = tarfile.TarInfo(name)
            info.size, info.mtime = len(data), when
            info.mode = 0o755 if name.endswith(".so") else 0o644
            archive.addfile(info, io.BytesIO(data))
    with open(path, "wb") as out, \
            gzip.GzipFile("", "wb", 9, out, mtime=when) as packed:
        packed.write(raw.getvalue())


def package(version: str, windows: Path, linux: Path, out: Path, when: int) -> list[Path]:
    # Read and check everything before anything is written.
    libraries = {}
    for target in TARGETS:
        folder = linux if target.archive.endswith(".tar.gz") else windows
        libraries[target] = (folder / target.library).read_bytes()
        check_library(target, libraries[target])
    texts = {name: (ROOT / name).read_bytes().replace(b"\r\n", b"\n")  # as Git stores them
             for name in ("LICENSE", "README.md", "System/UrGLDrv.int", "System/ut99/UrGLDrv.int")}
    out.mkdir(parents=True, exist_ok=True)
    if any(out.iterdir()):
        raise ValueError(f"{out} is not empty")
    archives = []
    for target, library in libraries.items():
        is_zip = target.archive.endswith(".zip")
        folder = "System/ut99" if target.archive.startswith("ut99") else "System"
        # Notepad on old Windows versions needs CR LF.
        text = install_text(target, version).replace("\n", "\r\n" if is_zip else "\n")
        files = {
            "INSTALL.txt": text.encode("ascii"),
            "LICENSE": texts["LICENSE"],
            "README.md": texts["README.md"],
            "System/" + Path(target.library).name: library,
            "System/UrGLDrv.int": texts[f"{folder}/UrGLDrv.int"],
        }
        path = out / f"UrGLDrv-{version}-{target.archive}"
        (write_zip if is_zip else write_tar)(path, files, when)
        archives.append(path)
    archives.sort()
    sums = "".join(f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.name}\n"
                   for path in archives)
    (out / "SHA256SUMS.txt").write_text(sums, encoding="ascii", newline="\n")
    return archives


def main() -> int:
    parser = argparse.ArgumentParser(description="Pack the UrGLDrv release archives.")
    parser.add_argument("--version", required=True, help="for example v0.3.7")
    parser.add_argument("--windows-dir", type=Path, required=True)
    parser.add_argument("--linux-dir", type=Path, required=True)
    parser.add_argument("--out-dir", type=Path, required=True, help="new or empty folder")
    args = parser.parse_args()
    try:
        # The commit's date keeps the archives the same however often they are packed.
        when = int(subprocess.run(["git", "-C", str(ROOT), "log", "-1", "--format=%ct"],
                                  check=True, capture_output=True, text=True).stdout)
        archives = package(args.version, args.windows_dir, args.linux_dir, args.out_dir, when)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    for path in archives:
        print(f"{path.stat().st_size:>9}  {path.name}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
