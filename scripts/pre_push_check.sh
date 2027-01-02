#!/usr/bin/env bash
# Fast local pre-push check for UrGLDrv.
# Default: incremental Release + ASan/UBSan builds and all CTests on the local GPU (~1s warm).
# Optional: --tidy (parallel clang-tidy), --smoke (live offscreen 5-map smoke test), --all.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
RUN_TIDY=0
RUN_SMOKE=0

for arg in "$@"; do
    case "$arg" in
        --tidy)  RUN_TIDY=1 ;;
        --smoke) RUN_SMOKE=1 ;;
        --all)   RUN_TIDY=1; RUN_SMOKE=1 ;;
        -h|--help)
            echo "Usage: $0 [--tidy] [--smoke] [--all]"
            echo "  (default)  Incremental Release + ASan/UBSan builds and all CTests on GPU"
            echo "  --tidy     Also run parallel clang-tidy static analysis (matches CI)"
            echo "  --smoke    Also run live offscreen UT2004 + UT99 5-map smoke test"
            echo "  --all      Run everything above"
            exit 0
            ;;
        *)
            echo "Unknown option: $arg" >&2
            exit 2
            ;;
    esac
done

START_NS="$(date +%s%N)"
cd "$REPO_ROOT"

if command -v glslangValidator >/dev/null 2>&1; then
    echo "=== [0/2] Strict GLSL validation (glslangValidator) ==="
    python3 "$REPO_ROOT/scripts/validate_shaders.py"
else
    echo "SKIP: glslangValidator not installed; skipping strict GLSL check"
fi

echo "=== [1/2] Release build + all tests (GPU OpenGL 4.3+) ==="
cmake -S . -B build \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_FLAGS="-O2 -Wall -Wextra -Werror -Wno-unused-parameter" >/dev/null
cmake --build build --parallel
URGL_REQUIRE_GL_TEST=1 URGL_REQUIRE_SCRIPT_TESTS=1 \
    ctest --test-dir build --no-tests=error --output-on-failure

echo "=== [2/2] ASan + UBSan build + all tests (LSan on CPU/fuzz + GPU GL) ==="
cmake -S . -B build-san \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_CXX_FLAGS="-O1 -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror -Wno-unused-parameter" \
    -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined" >/dev/null
cmake --build build-san --parallel
ASAN_OPTIONS="detect_leaks=1:strict_string_checks=1:abort_on_error=1" \
UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1" \
    ctest --test-dir build-san --no-tests=error -E "^(gl_backend_headless|present_ut2004|present_ut99)$" --output-on-failure
URGL_REQUIRE_GL_TEST=1 \
ASAN_OPTIONS="detect_leaks=1:strict_string_checks=1:abort_on_error=1" \
UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1" \
    ctest --test-dir build-san --no-tests=error -R "^(gl_backend_headless|present_ut2004|present_ut99)$" --output-on-failure

if [[ "$RUN_TIDY" -eq 1 ]]; then
    echo "=== [extra] Parallel clang-tidy ==="
    if ! command -v clang-tidy >/dev/null 2>&1; then
        echo "FAIL: clang-tidy not installed" >&2
        exit 1
    fi
    cmake -S . -B build-tidy \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_EXPORT_COMPILE_COMMANDS=ON >/dev/null
    export TIDY_CHECKS="-*,bugprone-*,clang-analyzer-*,-bugprone-easily-swappable-parameters,-bugprone-narrowing-conversions,-bugprone-implicit-widening-of-multiplication-result,-bugprone-branch-clone,-bugprone-suspicious-include,-clang-analyzer-deadcode.DeadStores"
    export TIDY_ERRORS="clang-analyzer-core.*,clang-analyzer-cplusplus.*,clang-analyzer-security.*,bugprone-use-after-move,bugprone-dangling-handle,bugprone-infinite-loop,bugprone-misplaced-widening-cast,bugprone-sizeof-expression,bugprone-string-integer-assignment"
    TMP_LOG_DIR="$(mktemp -d)"
    export TMP_LOG_DIR
    trap 'rm -rf "$TMP_LOG_DIR"' EXIT

    tidy_rc=0
    printf '%s\n' \
        "01|cdb|src/gl/gl_loader.cpp" \
        "02|cdb|src/gl/gl_shaders.cpp" \
        "03|cdb|src/gl/gl_backend.cpp" \
        "04|cdb|src/gl/sidecar_pbr.cpp" \
        "05|cdb|src/gl/urgl_config.cpp" \
        "06|cdb|src/abi/linux_3374/material_translate.cpp" \
        "07|cdb|tests/test_gl_backend_headless.cpp" \
        "08|cdb|tests/test_parser_fuzz.cpp" \
        "09|abi|src/abi/linux_3374/UrGLRenderDevice.cpp" \
        "10|abi|src/abi/ut99_469_linux/UrGLRenderDevice.cpp|-DURGL_UT99_469" \
    | xargs -P "$(nproc)" -I {} bash -euo pipefail -c '
        IFS="|" read -r idx mode file define <<< "$1"
        log="$TMP_LOG_DIR/${idx}.log"
        status=0
        if [[ "$mode" == "cdb" ]]; then
            clang-tidy -p build-tidy --checks="$TIDY_CHECKS" --warnings-as-errors="$TIDY_ERRORS" "$file" >"$log" 2>&1 || status=$?
        else
            clang-tidy --checks="$TIDY_CHECKS" --warnings-as-errors="$TIDY_ERRORS" "$file" -- -std=c++20 -fno-rtti $define >"$log" 2>&1 || status=$?
        fi
        printf "%s|%s\n" "$status" "$file" > "$TMP_LOG_DIR/${idx}.meta"
        exit "$status"
    ' _ {} || tidy_rc=$?

    for meta in "$TMP_LOG_DIR"/*.meta; do
        [[ -f "$meta" ]] || continue
        IFS="|" read -r status file < "$meta"
        log="${meta%.meta}.log"
        if [[ "$status" -ne 0 || -s "$log" ]]; then
            echo "=== clang-tidy: $file (rc=$status) ==="
            cat "$log"
        fi
    done
    if [[ "$tidy_rc" -ne 0 ]]; then
        exit "$tidy_rc"
    fi
fi

if [[ "$RUN_SMOKE" -eq 1 ]]; then
    echo "=== [extra] Live offscreen smoke test (UT2004 + UT99) ==="
    URGL_BUILD_DIR="$REPO_ROOT/build" "$REPO_ROOT/scripts/smoke_test_linux.sh" --all
fi

END_NS="$(date +%s%N)"
ELAPSED_MS=$(( (END_NS - START_NS) / 1000000 ))
printf 'ALL PRE-PUSH CHECKS PASSED in %d.%03ds\n' $((ELAPSED_MS / 1000)) $((ELAPSED_MS % 1000))
