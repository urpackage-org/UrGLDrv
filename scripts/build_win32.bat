@echo off
rem Builds build_win32\UrGLDrv.dll (x86, retail UT2004 v3369).
rem Run from an "x86 Native Tools" or "x64_x86 Cross Tools" prompt, i.e. after
rem vcvars32.bat or vcvarsamd64_x86.bat. No engine .lib files are needed.
setlocal

if /i not "%VSCMD_ARG_TGT_ARCH%"=="x86" (
    echo error: run vcvars32.bat or vcvarsamd64_x86.bat first ^(target must be x86^)
    exit /b 1
)

pushd "%~dp0.." || exit /b 1
set "OUT=build_win32"
if not exist "%OUT%" mkdir "%OUT%"
del /q "%OUT%\*.obj" 2>nul

set "CFLAGS=/nologo /c /MP /std:c++20 /O2 /EHsc /MT /W3 /DNDEBUG /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX"

cl %CFLAGS% /GR- /Fo"%OUT%\\" src\abi\win32_3369\UrGLRenderDevice.cpp src\abi\win32_3369\win32_platform.cpp src\abi\linux_3374\material_translate.cpp
if errorlevel 1 goto :fail

if defined URGL_CORE_LIB (
    if not exist "%URGL_CORE_LIB%" (
        echo error: URGL_CORE_LIB not found: "%URGL_CORE_LIB%"
        goto :fail
    )
    link /nologo /DLL /Brepro /MACHINE:X86 /OUT:"%OUT%\UrGLDrv.dll" "%OUT%\UrGLRenderDevice.obj" "%OUT%\win32_platform.obj" "%OUT%\material_translate.obj" "%URGL_CORE_LIB%" opengl32.lib gdi32.lib user32.lib
) else (
    cl %CFLAGS% /Fo"%OUT%\\" src\gl\gl_loader.cpp src\gl\gl_shaders.cpp src\gl\gl_backend.cpp src\gl\sidecar_pbr.cpp src\gl\urgl_config.cpp
    if errorlevel 1 goto :fail
    link /nologo /DLL /Brepro /MACHINE:X86 /OUT:"%OUT%\UrGLDrv.dll" "%OUT%\UrGLRenderDevice.obj" "%OUT%\win32_platform.obj" "%OUT%\material_translate.obj" "%OUT%\gl_loader.obj" "%OUT%\gl_shaders.obj" "%OUT%\gl_backend.obj" "%OUT%\sidecar_pbr.obj" "%OUT%\urgl_config.obj" opengl32.lib gdi32.lib user32.lib
)
if errorlevel 1 goto :fail

dumpbin /nologo /exports "%OUT%\UrGLDrv.dll" > "%OUT%\exports.txt"
if errorlevel 1 goto :fail
type "%OUT%\exports.txt"
findstr /r /c:" GPackage" "%OUT%\exports.txt" >nul
if errorlevel 1 (
    echo error: GPackage is not exported
    goto :fail
)
findstr /r /c:" autoclassUUrGLRenderDevice" "%OUT%\exports.txt" >nul
if errorlevel 1 (
    echo error: autoclassUUrGLRenderDevice is not exported
    goto :fail
)

echo.
echo OK: %CD%\%OUT%\UrGLDrv.dll
popd
exit /b 0

:fail
popd
exit /b 1
