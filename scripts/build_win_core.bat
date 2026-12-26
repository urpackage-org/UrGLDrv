@echo off
rem Builds shared build_core_win_<arch>\urgl_core.lib once for all Windows DLLs and tests.
rem Run from an x64 or x86 Native Tools prompt (vcvars64.bat / vcvars32.bat).
setlocal

if /i not "%VSCMD_ARG_TGT_ARCH%"=="x64" if /i not "%VSCMD_ARG_TGT_ARCH%"=="x86" (
    echo error: run vcvars64.bat or vcvars32.bat first
    exit /b 1
)

pushd "%~dp0.." || exit /b 1
set "OUT=build_core_win_%VSCMD_ARG_TGT_ARCH%"
if not exist "%OUT%" mkdir "%OUT%" || goto :fail
del /q "%OUT%\*.obj" "%OUT%\urgl_core.lib" 2>nul

set "CFLAGS=/nologo /c /MP /std:c++20 /O2 /EHsc /MT /W3 /DNDEBUG /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX"

cl %CFLAGS% /Fo"%OUT%\\" src\gl\gl_loader.cpp src\gl\gl_shaders.cpp src\gl\gl_backend.cpp src\gl\sidecar_pbr.cpp src\gl\urgl_config.cpp
if errorlevel 1 goto :fail

lib /nologo /out:"%OUT%\urgl_core.lib" "%OUT%\gl_loader.obj" "%OUT%\gl_shaders.obj" "%OUT%\gl_backend.obj" "%OUT%\sidecar_pbr.obj" "%OUT%\urgl_config.obj"
if errorlevel 1 goto :fail

echo OK: %CD%\%OUT%\urgl_core.lib
popd
exit /b 0

:fail
popd
exit /b 1
