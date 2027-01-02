# UrGLDrv: Verification Contract

Read before editing; verify every applicable target after the final change (see shared `verify` skill).

## Automated checks
- Fast local pre-push gate (GLSL `glslangValidator` + Release + ASan/UBSan builds + all CTests on GPU): `./scripts/pre_push_check.sh`
- Full static analysis + live offscreen 5-map UT2004/UT99 smoke test: `./scripts/pre_push_check.sh --all`
- Shader validation only: `python3 scripts/validate_shaders.py`
- Headless Mesa `llvmpipe` isolation: always set a per-job temporary `MESA_SHADER_CACHE_DIR` so parallel runs never race on a shared shader cache.
- CodeQL alert count (never trust a green check mark alone): query `gh api "repos/urpackage-org/UrGLDrv/code-scanning/alerts?ref=refs/pull/<N>/merge&state=open" --jq length` (and `refs/heads/master` after merge) and require `0`.

## Numeric targets
| Metric | Target | How to measure |
|---|---|---|
| CTest pass rate | `18/18` (`0` failures) | `./scripts/pre_push_check.sh` |
| GLSL validation errors | `0` | `glslangValidator` via `scripts/validate_shaders.py` |
| ASan / UBSan findings | `0` | `./scripts/pre_push_check.sh` |
| Open CodeQL alerts (PR merge ref & `master`) | `0` | GitHub `code-scanning/alerts` API (`state=open`) |
| Offscreen smoke test crashes / Karma errors | `0` | `./scripts/pre_push_check.sh --smoke` |
| PBR QA (when forging `.upbr`) | `Delta-E <= 3.5`, `SSIM >= 0.88`, seam `<= 4/255`, `0` wet-plastic | PBR forge QA report |

## End-to-end human check
- Inspect offscreen smoke/A-B renders (`scripts/ab_parity_test.py` / `scripts/ab_deterministic.py`) before declaring visual work done, including Linux below-native fullscreen scaling (`SDL_GetWindowSizeInPixels`, linear UT2004 / nearest UT99, `SHOT` at render size) and UT99 v469 brightness parity (`GammaOffset=0.1`).
- In Linux clean-room launch harnesses, check flushed post-exit logs plus final screenshots rather than failing solely on mid-run stdout polls (redirected UT2004 stdout buffers in 4 KiB blocks).
- Verify Windows builds (`scripts/build_win*.bat` / `scripts/smoke_test_win.ps1`) on Windows AMD hardware before release:
  - Whenever adding a vertex layout, blend mode, color mask, target format, or full-screen pass, add it to `WarmupVertexLayouts()` in `src/gl/gl_backend.cpp` and test a **second launch with a warm AMD shader cache**, measuring frame pacing externally from end-of-swap to end-of-swap.
  - Verify UT99 v436 external window close (`WM_CLOSE`/Alt+F4) with Bloom, SSR, or GTAO active (not only the `exit` console command).
