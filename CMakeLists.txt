cmake_minimum_required(VERSION 3.20)
project(UrGLDrv VERSION 0.3.8 LANGUAGES CXX) # x-release-please-version

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
if(MSVC)
    add_compile_options(/W3 /EHsc)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX)
else()
    add_compile_options(-Wall -Wextra -Wno-unused-parameter)
    # Keep the builder's source path out of binaries, debug builds included.
    add_compile_options("-ffile-prefix-map=${CMAKE_SOURCE_DIR}=.")
endif()

set(URGL_CORE_SOURCES src/gl/gl_loader.cpp src/gl/gl_shaders.cpp src/gl/gl_backend.cpp
    src/gl/sidecar_pbr.cpp src/gl/urgl_config.cpp)
find_package(Threads REQUIRED)
add_library(urgl_core STATIC ${URGL_CORE_SOURCES})
set_target_properties(urgl_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(urgl_core PUBLIC Threads::Threads ${CMAKE_DL_LIBS})

if(WIN32)
    if(NOT MSVC)
        message(FATAL_ERROR "UrGLDrv.dll needs MSVC")
    endif()
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" URGL_WIN_ARCH)
    if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT URGL_WIN_ARCH MATCHES "arm")
        # OldUnreal UT2004 v3374 is x86-64: configure with "-A x64" or from an x64 tools prompt.
        add_library(UrGLDrv SHARED
            src/abi/win64_3374/UrGLRenderDevice.cpp
            src/abi/win32_3369/win32_platform.cpp
            src/abi/linux_3374/material_translate.cpp)
    elseif(CMAKE_SIZEOF_VOID_P EQUAL 4 AND NOT URGL_WIN_ARCH MATCHES "arm")
        # Retail UT2004 v3369 is x86: configure with "-A Win32" or from an x86 tools prompt.
        add_library(UrGLDrv SHARED
            src/abi/win32_3369/UrGLRenderDevice.cpp
            src/abi/win32_3369/win32_platform.cpp
            src/abi/linux_3374/material_translate.cpp)
    else()
        message(FATAL_ERROR "Unsupported Windows target (${CMAKE_SYSTEM_PROCESSOR}, ptr=${CMAKE_SIZEOF_VOID_P})")
    endif()
    set_target_properties(urgl_core UrGLDrv PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    set_target_properties(UrGLDrv PROPERTIES PREFIX "")
    target_compile_options(UrGLDrv PRIVATE /GR-)
    target_link_options(UrGLDrv PRIVATE /Brepro) # reproducible: no build timestamp
    target_link_libraries(UrGLDrv PRIVATE urgl_core opengl32 gdi32 user32)
else()
    set(UT2004_SYSTEM_DIR "$ENV{HOME}/Games/ut2004-3374/System" CACHE PATH
        "UT2004 v3374 Linux System directory (read only, used for linking)")

    file(GLOB URGL_SDL3 "${UT2004_SYSTEM_DIR}/libSDL3.so*")
    list(SORT URGL_SDL3)
    if(EXISTS "${UT2004_SYSTEM_DIR}/Core.so" AND EXISTS "${UT2004_SYSTEM_DIR}/Engine.so"
            AND URGL_SDL3)
        list(GET URGL_SDL3 0 URGL_SDL3_LIB)
        add_library(UrGLDrv SHARED
            src/abi/linux_3374/UrGLRenderDevice.cpp
            src/abi/linux_3374/material_translate.cpp)
        set_target_properties(UrGLDrv PROPERTIES
            PREFIX ""
            BUILD_WITH_INSTALL_RPATH ON
            INSTALL_RPATH "$ORIGIN")
        target_compile_options(UrGLDrv PRIVATE -fno-rtti)
        target_link_options(UrGLDrv PRIVATE
            "-L${UT2004_SYSTEM_DIR}" -Wl,--no-undefined -Wl,--allow-shlib-undefined
            # Carry the C++ runtime so older distros can load the .so, without exporting it.
            -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL
            $<$<CONFIG:Release>:-Wl,-s>)
        # -l: records plain file names, so the .so drops into any System/ folder.
        target_link_libraries(UrGLDrv PRIVATE
            urgl_core -l:Core.so -l:Engine.so "${URGL_SDL3_LIB}" ${CMAKE_DL_LIBS})
    else()
        message(WARNING
            "UT2004 libraries not found in ${UT2004_SYSTEM_DIR}; UrGLDrv.so will not be built")
    endif()

    # The same shared code for UT99 469, with the brightness curve of that game.
    add_library(urgl_core_ut99 STATIC ${URGL_CORE_SOURCES})
    set_target_properties(urgl_core_ut99 PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_compile_definitions(urgl_core_ut99 PUBLIC URGL_UT99_469)
    target_link_libraries(urgl_core_ut99 PUBLIC Threads::Threads ${CMAKE_DL_LIBS})

    set(UT99_SYSTEM_DIR "$ENV{HOME}/Games/ut99-469/System" CACHE PATH
        "UT99 v469f Linux System directory (read only, used for linking)")

    file(GLOB URGL_UT99_SDL3 "${UT99_SYSTEM_DIR}/libSDL3.so*")
    list(SORT URGL_UT99_SDL3)
    if(EXISTS "${UT99_SYSTEM_DIR}/Core.so" AND EXISTS "${UT99_SYSTEM_DIR}/Engine.so"
            AND URGL_UT99_SDL3)
        list(GET URGL_UT99_SDL3 0 URGL_UT99_SDL3_LIB)
        add_library(UrGLDrv_UT99 SHARED
            src/abi/ut99_469_linux/UrGLRenderDevice.cpp)
        set_target_properties(UrGLDrv_UT99 PROPERTIES
            OUTPUT_NAME "UrGLDrv"
            PREFIX ""
            LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/ut99"
            BUILD_WITH_INSTALL_RPATH ON
            INSTALL_RPATH "$ORIGIN")
        target_compile_options(UrGLDrv_UT99 PRIVATE -fno-rtti)
        target_link_options(UrGLDrv_UT99 PRIVATE
            "-L${UT99_SYSTEM_DIR}" -Wl,--no-undefined -Wl,--allow-shlib-undefined
            -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL
            $<$<CONFIG:Release>:-Wl,-s>)
        target_link_libraries(UrGLDrv_UT99 PRIVATE
            urgl_core_ut99 -l:Core.so -l:Engine.so "${URGL_UT99_SDL3_LIB}" ${CMAKE_DL_LIBS})
    else()
        message(WARNING
            "UT99 libraries not found in ${UT99_SYSTEM_DIR}; ut99/UrGLDrv.so will not be built")
    endif()

    # The Linux ABI and headless EGL tests use Linux ABI headers / dlopen.
    enable_testing()
    add_executable(test_abi_layout tests/test_abi_layout.cpp)
    target_link_libraries(test_abi_layout PRIVATE urgl_core)
    add_test(NAME abi_layout COMMAND test_abi_layout)

    add_executable(test_ut99_abi_layout tests/test_ut99_abi_layout.cpp)
    target_link_libraries(test_ut99_abi_layout PRIVATE urgl_core_ut99)
    add_test(NAME ut99_abi_layout COMMAND test_ut99_abi_layout)

    add_executable(test_ut99_draw tests/test_ut99_draw.cpp)
    target_compile_options(test_ut99_draw PRIVATE -fno-rtti)
    # The adapter checks the size of the engine class symbol with dladdr1.
    target_link_options(test_ut99_draw PRIVATE -rdynamic)
    target_link_libraries(test_ut99_draw PRIVATE urgl_core_ut99)
    add_test(NAME ut99_draw COMMAND test_ut99_draw)

    add_executable(test_ut2004_device tests/test_ut2004_device.cpp
        src/abi/linux_3374/material_translate.cpp)
    target_compile_options(test_ut2004_device PRIVATE -fno-rtti)
    target_link_options(test_ut2004_device PRIVATE -rdynamic) # for dladdr1, as above
    target_link_libraries(test_ut2004_device PRIVATE urgl_core)
    add_test(NAME ut2004_device COMMAND test_ut2004_device)
    if(URGL_SDL3_LIB)
        foreach(shot IN ITEMS linux_screenshot linux_screenshot_fallback linux_screenshot_stored)
            add_executable(test_${shot} tests/test_linux_screenshot.cpp)
            target_link_libraries(test_${shot} PRIVATE ${CMAKE_DL_LIBS})
            add_test(NAME ${shot} COMMAND test_${shot} "${URGL_SDL3_LIB}")
        endforeach()
        target_compile_definitions(test_linux_screenshot_fallback PRIVATE URGL_SCREENSHOT_SDL_ONLY)
        target_compile_definitions(test_linux_screenshot_stored PRIVATE
            URGL_SCREENSHOT_SDL_ONLY URGL_SCREENSHOT_STORED_ONLY)
    endif()

    add_executable(test_sidecar_pbr tests/test_sidecar_pbr.cpp)
    target_link_libraries(test_sidecar_pbr PRIVATE urgl_core)
    add_test(NAME sidecar_pbr COMMAND test_sidecar_pbr)

    add_executable(test_frame_timing tests/test_frame_timing.cpp)
    add_test(NAME frame_timing COMMAND test_frame_timing)

    add_executable(test_config tests/test_config.cpp)
    target_link_libraries(test_config PRIVATE urgl_core)
    add_test(NAME config COMMAND test_config)

    add_executable(test_material_translate tests/test_material_translate.cpp
        src/abi/linux_3374/material_translate.cpp)
    target_compile_options(test_material_translate PRIVATE -fno-rtti)
    target_link_libraries(test_material_translate PRIVATE urgl_core)
    add_test(NAME material_translate COMMAND test_material_translate)

    add_executable(test_parser_fuzz tests/test_parser_fuzz.cpp)
    target_link_libraries(test_parser_fuzz PRIVATE urgl_core)
    add_test(NAME parser_fuzz COMMAND test_parser_fuzz)

    add_executable(test_gl_backend_headless tests/test_gl_backend_headless.cpp)
    target_link_libraries(test_gl_backend_headless PRIVATE urgl_core ${CMAKE_DL_LIBS})
    # Let the loader own EGL for the lifetime of this test process. Repeatedly
    # unloading Mesa loses driver-global allocations, even with no renderer.
    # Keep the runtime-only fallback for builders without EGL at configure time.
    find_library(URGL_TEST_EGL NAMES EGL libEGL.so.1)
    if(URGL_TEST_EGL)
        target_link_libraries(test_gl_backend_headless PRIVATE "${URGL_TEST_EGL}")
        target_compile_definitions(test_gl_backend_headless PRIVATE URGL_TEST_LINK_EGL=1)
    endif()
    add_test(NAME gl_backend_headless COMMAND test_gl_backend_headless)
    set_tests_properties(gl_backend_headless PROPERTIES SKIP_RETURN_CODE 77)

    # The last step of a frame, with the shared code of either game.
    foreach(game IN ITEMS ut2004 ut99)
        add_executable(test_present_${game} tests/test_present.cpp)
        target_link_libraries(test_present_${game} PRIVATE
            $<IF:$<STREQUAL:${game},ut99>,urgl_core_ut99,urgl_core> ${CMAKE_DL_LIBS})
        if(URGL_TEST_EGL)
            target_link_libraries(test_present_${game} PRIVATE "${URGL_TEST_EGL}")
            target_compile_definitions(test_present_${game} PRIVATE URGL_TEST_LINK_EGL=1)
        endif()
        add_test(NAME present_${game} COMMAND test_present_${game})
        set_tests_properties(present_${game} PROPERTIES SKIP_RETURN_CODE 77)
    endforeach()

    # The scripts run with the python3 on PATH. FindPython3 may pick another install.
    find_program(URGL_PYTHON3 python3)
    if(URGL_PYTHON3)
        add_test(NAME script_results COMMAND "${URGL_PYTHON3}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_scripts.py")
        add_test(NAME pack_upbr COMMAND "${URGL_PYTHON3}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_pack_upbr.py")
        add_test(NAME package_release COMMAND "${URGL_PYTHON3}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_package_release.py")
        set_tests_properties(script_results pack_upbr PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endif()
