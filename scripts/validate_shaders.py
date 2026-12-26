#!/usr/bin/env python3
"""Validate all embedded GLSL shaders in src/gl/gl_shaders.cpp with Khronos glslangValidator."""
import os
import re
import shutil
import subprocess
import sys
import tempfile

EXPECTED_PAIRS = [
    ("kVertexShaderSrc", "kFragmentShaderSrc"),
    ("kPostVertexShaderSrc", "kCompositeFragmentShaderSrc"),
    ("kPostVertexShaderSrc", "kBrightFragmentShaderSrc"),
    ("kPostVertexShaderSrc", "kBlurFragmentShaderSrc"),
]


def main() -> int:
    tool = shutil.which("glslangValidator")
    if not tool:
        print("FAIL: glslangValidator not found in PATH", file=sys.stderr)
        return 1

    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    shader_cpp = os.path.join(repo_root, "src", "gl", "gl_shaders.cpp")
    with open(shader_cpp, "r", encoding="utf-8") as f:
        src = f.read()

    decls = re.findall(r'const char\*\s+(\w+)\s*=\s*((?:R"GLSL\(.*?\)GLSL"\s*)+);', src, re.S)
    shaders = {}
    for name, raw in decls:
        parts = re.findall(r'R"GLSL\((.*?)\)GLSL"', raw, re.S)
        shaders[name] = "".join(parts).lstrip("\n")

    if len(shaders) < 6:
        print(f"FAIL: expected at least 6 GLSL shaders in {shader_cpp}, found {len(shaders)}", file=sys.stderr)
        return 1

    failed = False
    with tempfile.TemporaryDirectory(prefix="urgl-glsl-") as tmpdir:
        paths = {}
        for name, code in shaders.items():
            ext = "vert" if "Vertex" in name else "frag"
            path = os.path.join(tmpdir, f"{name}.{ext}")
            with open(path, "w", encoding="utf-8") as f:
                f.write(code)
            paths[name] = path
            res = subprocess.run([tool, path], capture_output=True, text=True)
            if res.returncode != 0:
                failed = True
                print(f"FAIL compile {name} ({ext}):", file=sys.stderr)
                if res.stdout.strip():
                    print(res.stdout.strip(), file=sys.stderr)
                if res.stderr.strip():
                    print(res.stderr.strip(), file=sys.stderr)

        for v_name, f_name in EXPECTED_PAIRS:
            if v_name not in paths or f_name not in paths:
                failed = True
                print(f"FAIL missing shader pair: {v_name} + {f_name}", file=sys.stderr)
                continue
            res = subprocess.run([tool, "-l", paths[v_name], paths[f_name]], capture_output=True, text=True)
            if res.returncode != 0:
                failed = True
                print(f"FAIL link {v_name} + {f_name}:", file=sys.stderr)
                if res.stdout.strip():
                    print(res.stdout.strip(), file=sys.stderr)
                if res.stderr.strip():
                    print(res.stderr.strip(), file=sys.stderr)

    if failed:
        return 1
    print(f"PASS: glslangValidator validated {len(shaders)} shaders and {len(EXPECTED_PAIRS)} linked programs")
    return 0


if __name__ == "__main__":
    sys.exit(main())
