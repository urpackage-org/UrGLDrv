#!/usr/bin/env python3
"""Build clean-room Linux link-time stub libraries for CI builds.

Creates minimal empty shared libraries with matching ELF SONAMEs, symbol types,
and SDL3 symbol versions (`SDL3_0.0.0`) so CMake can link both Linux release
targets (`UrGLDrv.so` for UT2004 v3374 and `ut99/UrGLDrv.so` for UT99 v469f)
without proprietary game binaries present on the build runner:

    scripts/build_linux_ci_stubs.py --out-dir /tmp/urgl-stubs

    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \\
        -DUT2004_SYSTEM_DIR=/tmp/urgl-stubs/ut2004 \\
        -DUT99_SYSTEM_DIR=/tmp/urgl-stubs/ut99
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path

SYMBOL_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
VERSION_NODE_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_.]*$")
PATH_SEGMENT_RE = re.compile(r"^[A-Za-z0-9._-]+$")


@dataclass(frozen=True)
class ObjectSymbol:
    name: str
    size: int
    align: int = 8


@dataclass(frozen=True)
class StubLibrary:
    subdir: str
    soname: str
    functions: tuple[str, ...] = ()
    objects: tuple[ObjectSymbol, ...] = ()
    version_node: str | None = None


# Clean-room link-time symbol declarations derived from UrGLDrv's own headers
# and Linux adapters (include/ue2_abi_3374_linux.h, include/ue1_abi_469_linux.h,
# src/abi/linux_3374/, src/abi/ut99_469_linux/). Shared libraries compiled with
# -fPIC reference external objects via GOT entries (no copy relocations); at
# runtime dladdr1 checks symbol sizes against the real game's Engine.so.
UT2004_UCLASS_SIZE = 2504  # <= kUClassStorage (4096) in ue2_abi_3374_linux.h
UT99_UCLASS_SIZE = 2424    # kUClassSize in ue1_abi_469_linux.h

STUB_LIBRARIES: tuple[StubLibrary, ...] = (
    StubLibrary(
        subdir="ut2004",
        soname="Core.so",
        functions=(
            "_ZN13FOutputDevice4LogfEPKwz",
            "_ZN6UClassC1E18ENativeConstructorjjPS_S1_5FGuidPKwS4_S4_jPFvPvEM7UObjectFvvE",
            "_ZN7UObjectC2Ev",
            "_ZN7UObjectdlEPvm",
        ),
        objects=(
            ObjectSymbol("GLog", 8, 8),
            ObjectSymbol("GIsOpenGL", 4, 4),
            ObjectSymbol("GIsPixomatic", 4, 4),
            ObjectSymbol("_ZN5FName5NamesE", 16, 8),
            ObjectSymbol("_ZN7UObject18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
        ),
    ),
    StubLibrary(
        subdir="ut2004",
        soname="Engine.so",
        functions=(
            "_ZN13URenderDeviceD2Ev",
        ),
        objects=(
            ObjectSymbol("_ZTV13URenderDevice", 47 * 8, 8),
            ObjectSymbol("_ZN13URenderDevice18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
            ObjectSymbol("_ZN9UModifier18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
            ObjectSymbol("_ZN12UTexModifier18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
            ObjectSymbol("_ZN11UFinalBlend18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
            ObjectSymbol("_ZN14UColorModifier18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
            ObjectSymbol("_ZN16UOpacityModifier18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
            ObjectSymbol("_ZN7UShader18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
            ObjectSymbol("_ZN9UCombiner18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
            ObjectSymbol("_ZN15UBitmapMaterial18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
            ObjectSymbol("_ZN8UTexture18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
            ObjectSymbol("_ZN8UCubemap18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
            ObjectSymbol("_ZN17UConstantMaterial18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
            ObjectSymbol("_ZN12UVertexColor18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
            ObjectSymbol("_ZN16UTerrainMaterial18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
            ObjectSymbol("_ZN17UParticleMaterial18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
            ObjectSymbol("_ZN18UProjectorMaterial18PrivateStaticClassE", UT2004_UCLASS_SIZE, 8),
        ),
    ),
    StubLibrary(
        subdir="ut2004",
        soname="libSDL3.so.0",
        version_node="SDL3_0.0.0",
        functions=(
            "SDL_GL_CreateContext",
            "SDL_GL_DestroyContext",
            "SDL_GL_GetProcAddress",
            "SDL_GL_LoadLibrary",
            "SDL_GL_MakeCurrent",
            "SDL_GL_ResetAttributes",
            "SDL_GL_SetAttribute",
            "SDL_GL_SetSwapInterval",
            "SDL_GL_SwapWindow",
            "SDL_GL_UnloadLibrary",
            "SDL_GetDesktopDisplayMode",
            "SDL_GetError",
            "SDL_GetFullscreenDisplayModes",
            "SDL_GetPrimaryDisplay",
            "SDL_GetWindowSizeInPixels",
            "SDL_free",
        ),
    ),
    StubLibrary(
        subdir="ut99",
        soname="Core.so",
        functions=(
            "_ZN13FOutputDevice4LogfEPKwz",
            "_ZN6UClassC1E18ENativeConstructorjjPS_S1_5FGuidPKwS4_S4_jPFvPvEM7UObjectFvvE",
            "_ZN7UObjectC2Ev",
            "_ZN7UObjectdlEPvm",
            "_ZNK7UObject11GetFullNameEPw",
        ),
        objects=(
            ObjectSymbol("GLog", 8, 8),
            ObjectSymbol("GIsEditor", 4, 4),
            ObjectSymbol("_ZN7UObject18PrivateStaticClassE", UT99_UCLASS_SIZE, 8),
        ),
    ),
    StubLibrary(
        subdir="ut99",
        soname="Engine.so",
        functions=(
            "_ZN25URenderDeviceOldUnreal469D2Ev",
            "_ZN12FTextureInfo4LoadEv",
            "_ZN12FTextureInfo6UnloadEv",
        ),
        objects=(
            ObjectSymbol("_ZTV25URenderDeviceOldUnreal469", 67 * 8, 8),
            ObjectSymbol("_ZN25URenderDeviceOldUnreal46918PrivateStaticClassE", UT99_UCLASS_SIZE, 8),
        ),
    ),
    StubLibrary(
        subdir="ut99",
        soname="libSDL3.so.0",
        version_node="SDL3_0.0.0",
        functions=(
            "SDL_GL_CreateContext",
            "SDL_GL_DestroyContext",
            "SDL_GL_GetProcAddress",
            "SDL_GL_LoadLibrary",
            "SDL_GL_MakeCurrent",
            "SDL_GL_ResetAttributes",
            "SDL_GL_SetAttribute",
            "SDL_GL_SetSwapInterval",
            "SDL_GL_SwapWindow",
            "SDL_GL_UnloadLibrary",
            "SDL_GetDesktopDisplayMode",
            "SDL_GetDisplayForWindow",
            "SDL_GetError",
            "SDL_GetPrimaryDisplay",
            "SDL_GetWindowFlags",
            "SDL_GetWindowSizeInPixels",
        ),
    ),
)


def _validate_stub(stub: StubLibrary) -> None:
    if (
        not PATH_SEGMENT_RE.fullmatch(stub.subdir)
        or stub.subdir in (".", "..")
        or not PATH_SEGMENT_RE.fullmatch(stub.soname)
        or stub.soname in (".", "..")
    ):
        raise ValueError(f"invalid stub path segment: {stub.subdir!r}/{stub.soname!r}")
    if stub.version_node is not None and not VERSION_NODE_RE.fullmatch(stub.version_node):
        raise ValueError(f"invalid version node: {stub.version_node!r}")
    seen: set[str] = set()
    for name in stub.functions:
        if not SYMBOL_RE.fullmatch(name):
            raise ValueError(f"invalid function symbol name: {name!r}")
        if name in seen:
            raise ValueError(f"duplicate symbol in {stub.subdir}/{stub.soname}: {name!r}")
        seen.add(name)
    for obj in stub.objects:
        if not SYMBOL_RE.fullmatch(obj.name):
            raise ValueError(f"invalid object symbol name: {obj.name!r}")
        if obj.size <= 0 or obj.align <= 0 or (obj.align & (obj.align - 1)) != 0:
            raise ValueError(f"invalid size/alignment for {obj.name!r}: {obj.size}/{obj.align}")
        if obj.name in seen:
            raise ValueError(f"duplicate symbol in {stub.subdir}/{stub.soname}: {obj.name!r}")
        seen.add(obj.name)


def render_stub_c(stub: StubLibrary) -> str:
    """Render minimal clean-room C defining the stub's exported functions and objects."""
    _validate_stub(stub)
    lines = [
        "/* Clean-room link-time stub generated by scripts/build_linux_ci_stubs.py. */",
        "",
    ]
    for idx, fn in enumerate(stub.functions):
        lines.append(
            f'__attribute__((visibility("default"))) '
            f'void _urgl_stub_fn_{idx}(void) __asm__("{fn}");'
        )
        lines.append(f"void _urgl_stub_fn_{idx}(void) {{}}")
    if stub.functions and stub.objects:
        lines.append("")
    for idx, obj in enumerate(stub.objects):
        lines.append(
            f'__attribute__((visibility("default"), aligned({obj.align}))) '
            f'unsigned char _urgl_stub_obj_{idx}[{obj.size}] __asm__("{obj.name}") = {{0}};'
        )
    lines.append("")
    return "\n".join(lines)


def render_version_script(stub: StubLibrary) -> str:
    """Render a GNU ld version script exporting only the stub's declared symbols."""
    _validate_stub(stub)
    exports = [*stub.functions, *(obj.name for obj in stub.objects)]
    header = f"{stub.version_node} {{" if stub.version_node else "{"
    lines = [header, "    global:"]
    for name in exports:
        lines.append(f"        {name};")
    lines.extend(["    local:", "        *;", "};", ""])
    return "\n".join(lines)


def resolve_compiler(cc: str | None = None) -> str:
    candidates = [cc] if cc else [os.environ.get("CC"), "cc", "gcc", "clang"]
    for candidate in candidates:
        if not candidate:
            continue
        found = shutil.which(candidate)
        if found:
            return found
    raise FileNotFoundError(
        f"no C compiler found (tried {[c for c in candidates if c]})"
    )


def build_stub_library(stub: StubLibrary, out_dir: Path, compiler: str) -> Path:
    _validate_stub(stub)
    dest_dir = out_dir / stub.subdir
    dest_dir.mkdir(parents=True, exist_ok=True)
    dest = dest_dir / stub.soname

    with tempfile.TemporaryDirectory(prefix="urgl-stub-") as tmp:
        tmp_path = Path(tmp)
        c_path = tmp_path / "stub.c"
        map_path = tmp_path / "stub.map"
        built_path = tmp_path / stub.soname
        c_path.write_text(render_stub_c(stub), encoding="ascii", newline="\n")
        map_path.write_text(render_version_script(stub), encoding="ascii", newline="\n")

        cmd = [
            compiler,
            "-shared",
            "-fPIC",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-nostdlib",
            f"-Wl,-soname,{stub.soname}",
            f"-Wl,--version-script,{map_path}",
            "-Wl,-z,noexecstack",
            str(c_path),
            "-o",
            str(built_path),
        ]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            raise RuntimeError(
                f"failed to compile {stub.subdir}/{stub.soname} with {compiler}:\n"
                f"{proc.stderr or proc.stdout}"
            )
        fd, staged = tempfile.mkstemp(prefix=f".{stub.soname}.", dir=dest_dir)
        os.close(fd)
        staged_path = Path(staged)
        try:
            shutil.copy2(built_path, staged_path)
            os.replace(staged_path, dest)
        except BaseException:
            staged_path.unlink(missing_ok=True)
            raise
    return dest


def build_all_stubs(out_dir: Path, cc: str | None = None) -> list[Path]:
    compiler = resolve_compiler(cc)
    out_dir.mkdir(parents=True, exist_ok=True)
    return [build_stub_library(stub, out_dir, compiler) for stub in STUB_LIBRARIES]


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Build clean-room Linux link-time stub libraries for UrGLDrv CI."
    )
    parser.add_argument(
        "--out-dir",
        type=Path,
        required=True,
        help="Output directory receiving ut2004/ and ut99/ stub libraries.",
    )
    parser.add_argument(
        "--cc",
        default=None,
        help="C compiler to invoke (defaults to $CC, cc, gcc, or clang).",
    )
    args = parser.parse_args(argv)
    try:
        built = build_all_stubs(args.out_dir, args.cc)
    except (OSError, ValueError, RuntimeError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    for path in built:
        print(path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
