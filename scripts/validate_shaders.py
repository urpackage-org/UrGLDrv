#!/usr/bin/env python3
"""Validate all embedded GLSL shaders in src/gl/gl_shaders.cpp with Khronos glslangValidator."""
import os
import re
import shutil
import subprocess
import sys
import tempfile

# MSVC limits on one string literal and on adjacent literals joined together, in bytes.
MSVC_MAX_LITERAL = 16380
MSVC_MAX_STRING = 65535

# The UT99 469 builds compile src/gl with this define. The C++ compiler sees it, GLSL does not.
UT99_DEFINE = "URGL_UT99_469"

# Each entry is (vertex_shader, fragment_shader, defines_tuple).
EXPECTED_PROGRAMS = [
    ("kVertexShaderSrc", "kFragmentShaderSrc", ()),
    ("kVertexShaderSrc", "kFragmentShaderSrc", ("URGL_SSR",)),
    ("kVertexShaderSrc", "kFragmentShaderSrc", ("URGL_PBR",)),
    ("kVertexShaderSrc", "kFragmentShaderSrc", ("URGL_PBR", "URGL_SSR")),
    ("kVertexShaderSrc", "kFragmentShaderSrc", ("URGL_SOFT",)),
    ("kVertexShaderSrc", "kFragmentShaderSrc", ("URGL_MIX",)),
    ("kVertexShaderSrc", "kFragmentShaderSrc", ("URGL_SSR", "URGL_MIX")),
    ("kVertexShaderSrc", "kFragmentShaderSrc", ("URGL_PBR", "URGL_MIX")),
    ("kVertexShaderSrc", "kFragmentShaderSrc", ("URGL_PBR", "URGL_SSR", "URGL_MIX")),
    ("kVertexShaderSrc", "kFragmentShaderSrc", ("URGL_SOFT", "URGL_MIX")),
    ("kPostVertexShaderSrc", "kCompositeFragmentShaderSrc", ()),
    ("kPostVertexShaderSrc", "kCompositeFragmentShaderSrc", (UT99_DEFINE,)),
    ("kPostVertexShaderSrc", "kBrightFragmentShaderSrc", ()),
    ("kPostVertexShaderSrc", "kBlurFragmentShaderSrc", ()),
    ("kPostVertexShaderSrc", "kGtaoBlockFragmentShaderSrc", ()),
    ("kPostVertexShaderSrc", "kGtaoMarkFragmentShaderSrc", ()),
    ("kPostVertexShaderSrc", "kGtaoFragmentShaderSrc", ()),
    ("kPostVertexShaderSrc", "kGtaoBlurFragmentShaderSrc", ()),
    ("kPostVertexShaderSrc", "kGtaoApplyFragmentShaderSrc", ()),
    ("kPostVertexShaderSrc", "kDepthResolveFragmentShaderSrc", ()),
    ("kPostVertexShaderSrc", "kSsrResolveFragmentShaderSrc", ()),
    ("kPostVertexShaderSrc", "kSsrTraceFragmentShaderSrc", ()),
    ("kPostVertexShaderSrc", "kSsrApplyFragmentShaderSrc", ()),
    ("kPostVertexShaderSrc", "kFxaaFragmentShaderSrc", ()),
    ("kPostVertexShaderSrc", "kCasFragmentShaderSrc", ()),
]


def inject_defines(code: str, defines: tuple[str, ...]) -> str:
    if not defines:
        return code
    ver_idx = code.find("#version")
    if ver_idx == -1:
        prefix = "".join(f"#define {d} 1\n" for d in defines)
        return prefix + code
    nl = code.find("\n", ver_idx)
    if nl == -1:
        nl = len(code)
    else:
        nl += 1
    defs = "".join(f"#define {d} 1\n" for d in defines)
    return code[:nl] + defs + code[nl:]


def pick_lines(src: str, defined: bool) -> str:
    """Keep the lines of '#if defined(URGL_UT99_469)' or those after its '#else', like the compiler."""
    return re.sub(
        rf"#if defined\({UT99_DEFINE}\)\n(.*?)(?:#else\n(.*?))?#endif\n",
        lambda m: m[1] if defined else m[2] or "",
        src,
        flags=re.S,
    )


def main() -> int:
    tool = shutil.which("glslangValidator")
    if not tool:
        print("FAIL: glslangValidator not found in PATH", file=sys.stderr)
        return 1

    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    shader_cpp = os.path.join(repo_root, "src", "gl", "gl_shaders.cpp")
    with open(shader_cpp, "r", encoding="utf-8") as f:
        src = f.read()

    variants = []
    for defined in (False, True):
        decls = re.findall(r'const char\*\s+(\w+)\s*=\s*((?:R"GLSL\(.*?\)GLSL"\s*)+);', pick_lines(src, defined), re.S)
        shaders = {}
        for name, raw in decls:
            parts = re.findall(r'R"GLSL\((.*?)\)GLSL"', raw, re.S)
            shaders[name] = "".join(parts).lstrip("\n")
            sizes = [len(p.encode("utf-8")) for p in parts]
            if max(sizes) > MSVC_MAX_LITERAL or sum(sizes) > MSVC_MAX_STRING:
                print(
                    f"FAIL: {name} is too long for MSVC: parts of {sizes} bytes, at most {MSVC_MAX_LITERAL} "
                    f"each (C2026) and {MSVC_MAX_STRING} in all (C1091). Split it with ')GLSL\" R\"GLSL('.",
                    file=sys.stderr,
                )
                return 1
        variants.append(shaders)
    shaders, ut99_shaders = variants

    if len(shaders) < 6:
        print(f"FAIL: expected at least 6 GLSL shaders in {shader_cpp}, found {len(shaders)}", file=sys.stderr)
        return 1

    referenced = {s for v, f, _ in EXPECTED_PROGRAMS for s in (v, f)}
    unused = sorted(set(shaders) - referenced)
    if unused:
        print(f"FAIL: shaders not covered by EXPECTED_PROGRAMS: {', '.join(unused)}", file=sys.stderr)
        return 1

    for name, code in sorted([*shaders.items(), *ut99_shaders.items()]):
        lines = code.splitlines()
        first_line = lines[0].strip() if lines else ""
        if first_line != "#version 430 core":
            print(
                f"FAIL: {name} must start with '#version 430 core', got {first_line!r}",
                file=sys.stderr,
            )
            return 1
        if re.search(r"(?m)^\s*#\s*extension\b", code):
            print(f"FAIL: {name} must not contain #extension directives", file=sys.stderr)
            return 1
        if name == "kVertexShaderSrc" and not re.search(r"(?m)^\s*invariant\s+gl_Position\s*;", code):
            print(
                "FAIL: kVertexShaderSrc must declare 'invariant gl_Position;' for multi-pass PBR depth parity",
                file=sys.stderr,
            )
            return 1

    failed = False
    compiled_variants = 0
    with tempfile.TemporaryDirectory(prefix="urgl-glsl-") as tmpdir:
        stage_paths = {}
        for v_name, f_name, defines in EXPECTED_PROGRAMS:
            label = "_".join(defines) if defines else "stock"
            if v_name not in shaders or f_name not in shaders:
                failed = True
                print(f"FAIL missing shader pair: {v_name} + {f_name} [{label}]", file=sys.stderr)
                continue

            pair_paths = []
            for stage_name, ext in ((v_name, "vert"), (f_name, "frag")):
                key = (stage_name, defines if ext == "frag" else ())
                if key not in stage_paths:
                    stage_defs = defines if ext == "frag" else ()
                    if UT99_DEFINE in stage_defs:
                        code = ut99_shaders[stage_name]
                    else:
                        code = inject_defines(shaders[stage_name], stage_defs)
                    suffix = ("_" + "_".join(stage_defs)) if stage_defs else ""
                    path = os.path.join(tmpdir, f"{stage_name}{suffix}.{ext}")
                    with open(path, "w", encoding="utf-8") as f:
                        f.write(code)
                    stage_paths[key] = path
                    compiled_variants += 1
                    res = subprocess.run([tool, path], capture_output=True, text=True)
                    if res.returncode != 0:
                        failed = True
                        print(f"FAIL compile {stage_name}{suffix} ({ext}):", file=sys.stderr)
                        if res.stdout.strip():
                            print(res.stdout.strip(), file=sys.stderr)
                        if res.stderr.strip():
                            print(res.stderr.strip(), file=sys.stderr)
                pair_paths.append(stage_paths[key])

            res = subprocess.run([tool, "-l", pair_paths[0], pair_paths[1]], capture_output=True, text=True)
            if res.returncode != 0:
                failed = True
                print(f"FAIL link {v_name} + {f_name} [{label}]:", file=sys.stderr)
                if res.stdout.strip():
                    print(res.stdout.strip(), file=sys.stderr)
                if res.stderr.strip():
                    print(res.stderr.strip(), file=sys.stderr)

    if failed:
        return 1
    print(
        f"PASS: glslangValidator validated {compiled_variants} shader stages "
        f"and {len(EXPECTED_PROGRAMS)} linked programs"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
