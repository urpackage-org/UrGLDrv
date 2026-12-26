@echo off
rem Run from an x64 or x86 Native Tools prompt. No game or GL context required.
setlocal
if /i not "%VSCMD_ARG_TGT_ARCH%"=="x64" if /i not "%VSCMD_ARG_TGT_ARCH%"=="x86" (
    echo error: run vcvars64.bat or vcvars32.bat first
    exit /b 1
)

pushd "%~dp0.." || exit /b 1
set "OUT=build_test_win_%VSCMD_ARG_TGT_ARCH%"
if not exist "%OUT%" mkdir "%OUT%" || goto :fail
set "CFLAGS=/nologo /std:c++20 /O2 /EHsc /MT /W3 /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX"

cl %CFLAGS% /c /Fo"%OUT%\\" src\gl\gl_loader.cpp src\gl\gl_shaders.cpp src\gl\gl_backend.cpp src\gl\sidecar_pbr.cpp src\gl\urgl_config.cpp
if errorlevel 1 goto :fail
lib /nologo /out:"%OUT%\urgl_core.lib" "%OUT%\gl_loader.obj" "%OUT%\gl_shaders.obj" "%OUT%\gl_backend.obj" "%OUT%\sidecar_pbr.obj" "%OUT%\urgl_config.obj"
if errorlevel 1 goto :fail

call :test test_sidecar_pbr test_sidecar_pbr || goto :fail
call :test test_config test_config || goto :fail
call :test test_parser_fuzz test_parser_fuzz || goto :fail
call :test test_win_abi_layout_ut2004 test_win_abi_layout || goto :fail
call :test test_win_abi_layout_ut99 test_win_abi_layout /DURGL_TEST_UT99_WIN || goto :fail
set "COUNT=5"
if /i "%VSCMD_ARG_TGT_ARCH%"=="x86" (
    call :test test_win_abi_layout_ut99_436 test_win_abi_layout /DURGL_TEST_UT99_WIN /DURGL_UT99_436 || goto :fail
    set "COUNT=6"
)

echo PASS: all %COUNT% tests passed on %VSCMD_ARG_TGT_ARCH%
popd
exit /b 0

:test
echo Building and running %1
cl %CFLAGS% %3 %4 /Fo"%OUT%\%1.obj" /Fe"%OUT%\%1.exe" "tests\%2.cpp" "%OUT%\urgl_core.lib" opengl32.lib gdi32.lib user32.lib
if errorlevel 1 exit /b 1
"%OUT%\%1.exe"
exit /b %errorlevel%

:fail
echo FAIL: Windows tests stopped on %VSCMD_ARG_TGT_ARCH%
popd
exit /b 1
