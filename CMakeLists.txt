cmake_minimum_required(VERSION 3.20)
project(UrGLDrv LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()
add_compile_options(-Wall -Wextra -Wno-unused-parameter)

set(UT2004_SYSTEM_DIR "$ENV{HOME}/Games/ut2004-3374/System" CACHE PATH
    "UT2004 v3374 Linux System directory (read only, used for linking)")

add_library(urgl_core STATIC src/gl/gl_loader.cpp src/gl/gl_shaders.cpp src/gl/gl_backend.cpp
    src/gl/sidecar_pbr.cpp)
set_target_properties(urgl_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

file(GLOB URGL_SDL3 "${UT2004_SYSTEM_DIR}/libSDL3.so*")
if(EXISTS "${UT2004_SYSTEM_DIR}/Core.so" AND EXISTS "${UT2004_SYSTEM_DIR}/Engine.so" AND URGL_SDL3)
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
        "-L${UT2004_SYSTEM_DIR}" -Wl,--no-undefined -Wl,--allow-shlib-undefined)
    # -l: records plain file names, so the .so drops into any System/ folder.
    target_link_libraries(UrGLDrv PRIVATE
        urgl_core -l:Core.so -l:Engine.so "${URGL_SDL3_LIB}" ${CMAKE_DL_LIBS})
else()
    message(WARNING "UT2004 libraries not found in ${UT2004_SYSTEM_DIR}; UrGLDrv.so will not be built")
endif()

enable_testing()
add_executable(test_abi_layout tests/test_abi_layout.cpp)
target_link_libraries(test_abi_layout PRIVATE urgl_core)
add_test(NAME abi_layout COMMAND test_abi_layout)

add_executable(test_sidecar_pbr tests/test_sidecar_pbr.cpp)
target_link_libraries(test_sidecar_pbr PRIVATE urgl_core)
add_test(NAME sidecar_pbr COMMAND test_sidecar_pbr)
