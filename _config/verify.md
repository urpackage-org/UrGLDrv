# UrGLDrv: Verification Contract

Read before editing; verify every applicable target after the final change (see shared `verify` skill).

## Automated checks
- Fast local pre-push gate (GLSL `glslangValidator` + Release + ASan/UBSan builds + all CTests on GPU): `./scripts/pre_push_check.sh`
- Full static analysis + live offscreen 5-map UT2004/UT99 smoke test: `./scripts/pre_push_check.sh --all`
- Shader validation only: `python3 scripts/validate_shaders.py`

## Numeric targets
| Metric | Target | How to measure |
|---|---|---|
| CTest pass rate | `12/12` (`0` failures) | `./scripts/pre_push_check.sh` |
| GLSL validation errors | `0` | `glslangValidator` via `scripts/validate_shaders.py` |
| ASan / UBSan findings | `0` | `./scripts/pre_push_check.sh` |
| Offscreen smoke test crashes / Karma errors | `0` | `./scripts/pre_push_check.sh --smoke` |
| PBR QA (when forging `.upbr`) | `Delta-E <= 3.5`, `SSIM >= 0.88`, seam `<= 4/255`, `0` wet-plastic | PBR forge QA report |

## End-to-end human check
- Inspect offscreen smoke/A-B renders (`scripts/ab_parity_test.py` / `scripts/ab_deterministic.py`) before declaring visual work done.
- Verify Windows builds (`scripts/build_win*.bat` / `scripts/smoke_test_win.ps1`) on the Legion before release.
