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

if defined URGL_CORE_LIB (
    if not exist "%URGL_CORE_LIB%" (
        echo error: URGL_CORE_LIB not found: "%URGL_CORE_LIB%"
        goto :fail
    )
    set "CORE_LIB=%URGL_CORE_LIB%"
) else (
    cl /MP %CFLAGS% /c /Fo"%OUT%\\" src\gl\gl_loader.cpp src\gl\gl_shaders.cpp src\gl\gl_backend.cpp src\gl\sidecar_pbr.cpp src\gl\urgl_config.cpp
    if errorlevel 1 goto :fail
    lib /nologo /out:"%OUT%\urgl_core.lib" "%OUT%\gl_loader.obj" "%OUT%\gl_shaders.obj" "%OUT%\gl_backend.obj" "%OUT%\sidecar_pbr.obj" "%OUT%\urgl_config.obj"
    if errorlevel 1 goto :fail
    set "CORE_LIB=%OUT%\urgl_core.lib"
)

rem The UT99 469 tests need the shared code with the brightness curve of that game.
if not exist "%OUT%\ut99" mkdir "%OUT%\ut99"
set "UT99_LIB=%OUT%\ut99\urgl_core.lib"
cl /MP %CFLAGS% /DURGL_UT99_469 /c /Fo"%OUT%\ut99\\" src\gl\gl_loader.cpp src\gl\gl_shaders.cpp src\gl\gl_backend.cpp src\gl\sidecar_pbr.cpp src\gl\urgl_config.cpp
if errorlevel 1 goto :fail
lib /nologo /out:"%UT99_LIB%" "%OUT%\ut99\gl_loader.obj" "%OUT%\ut99\gl_shaders.obj" "%OUT%\ut99\gl_backend.obj" "%OUT%\ut99\sidecar_pbr.obj" "%OUT%\ut99\urgl_config.obj"
if errorlevel 1 goto :fail

cl /MP %CFLAGS% /c /Fo"%OUT%\\" tests\test_sidecar_pbr.cpp tests\test_config.cpp tests\test_parser_fuzz.cpp
if errorlevel 1 goto :fail

call :link_and_run test_sidecar_pbr || goto :fail
call :link_and_run test_config || goto :fail
call :test test_frame_timing test_frame_timing || goto :fail
call :link_and_run test_parser_fuzz || goto :fail
call :test test_win_abi_layout_ut2004 test_win_abi_layout || goto :fail
call :test_ut99 test test_win_abi_layout_ut99 test_win_abi_layout || goto :fail
call :test_platform test_win_wgl || goto :fail
call :test_platform test_win_window || goto :fail
call :test_platform test_win_setres || goto :fail
call :test_ut99 test_platform test_win_setres || goto :fail
call :test_load || goto :fail
set "COUNT=11"
if /i "%VSCMD_ARG_TGT_ARCH%"=="x86" (
    call :test test_win_abi_layout_ut99_436 test_win_abi_layout /DURGL_TEST_UT99_WIN /DURGL_UT99_436 || goto :fail
    call :test_platform test_win_imports /DURGL_UT99_436 || goto :fail
    call :test_platform test_win_setres /DURGL_TEST_UT99_WIN /DURGL_UT99_436 || goto :fail
    set "COUNT=14"
)

echo PASS: all %COUNT% tests passed on %VSCMD_ARG_TGT_ARCH%
popd
exit /b 0

:link_and_run
echo Linking and running %1
link /nologo /SUBSYSTEM:CONSOLE /OUT:"%OUT%\%1.exe" "%OUT%\%1.obj" "%CORE_LIB%" opengl32.lib gdi32.lib user32.lib
if errorlevel 1 exit /b 1
"%OUT%\%1.exe"
exit /b %errorlevel%

:test_ut99
setlocal
set "CORE_LIB=%UT99_LIB%"
set "CFLAGS=%CFLAGS% /DURGL_TEST_UT99_WIN /DURGL_UT99_469"
call :%*
exit /b %errorlevel%

:test
echo Building and running %1
cl %CFLAGS% %3 %4 /Fo"%OUT%\%1.obj" /Fe"%OUT%\%1.exe" "tests\%2.cpp" "%CORE_LIB%" opengl32.lib gdi32.lib user32.lib
if errorlevel 1 exit /b 1
"%OUT%\%1.exe"
exit /b %errorlevel%

:test_platform
echo Building and running %1
cl %CFLAGS% %2 %3 /DURGL_NO_DLLMAIN /Fo"%OUT%\\" /Fe"%OUT%\%1.exe" "tests\%1.cpp" src\abi\win32_3369\win32_platform.cpp "%CORE_LIB%" opengl32.lib gdi32.lib user32.lib
if errorlevel 1 exit /b 1
"%OUT%\%1.exe"
exit /b %errorlevel%

:test_load
echo Building and running test_win_load
cl %CFLAGS% /Fo"%OUT%\\" /Fe"%OUT%\test_win_load.exe" tests\test_win_load.cpp
if errorlevel 1 exit /b 1
"%OUT%\test_win_load.exe"
exit /b %errorlevel%

:fail
echo FAIL: Windows tests stopped on %VSCMD_ARG_TGT_ARCH%
popd
exit /b 1
