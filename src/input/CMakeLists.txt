# sr_input: SDL3 gamepad/keyboard -> PS2 DualShock 2 pad layer (milestone M2).
# Works as add_subdirectory(src/input) of the root project and standalone:
#   cmake -S src/input -B build/input-standalone -G Ninja && cmake --build build/input-standalone
#   ctest --test-dir build/input-standalone
cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(sr_input LANGUAGES C CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
    if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
    endif()
    set(SR_INPUT_STANDALONE ON)
else()
    set(SR_INPUT_STANDALONE OFF)
endif()

option(SR_INPUT_BUILD_TESTS "Build sr_input_tests" ON)
option(SR_INPUT_BUILD_TOOL "Build the sr_input_test interactive tool" ON)
set(SR_SDL3_GIT_TAG "release-3.4.22" CACHE STRING "libsdl-org/SDL tag fetched for sr_input")

set(SR_INPUT_SRC_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..") # headers are included as "input/xxx.h"

function(sr_input_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endif()
endfunction()

# ---------------------------------------------------------------------------
# Core: pure logic, no SDL (unit-tested with fake devices).
# ---------------------------------------------------------------------------
add_library(sr_input_core STATIC
    pad_state.cpp
    calibration.cpp
    bindings.cpp
    json.cpp
    device.cpp
    slots.cpp
    rumble.cpp
    config.cpp
    edit.cpp
    input_system.cpp
)
target_include_directories(sr_input_core PUBLIC "${SR_INPUT_SRC_ROOT}")
target_compile_features(sr_input_core PUBLIC cxx_std_20)
sr_input_warnings(sr_input_core)

# ---------------------------------------------------------------------------
# SDL3 (static, input subsystems only). Reuses an SDL3 target if another module
# of the project already provides one.
# ---------------------------------------------------------------------------
if(NOT TARGET SDL3::SDL3-static AND NOT TARGET SDL3-static)
    include(FetchContent)
    # Directory-scoped normal variables (CMP0077): they do not leak into the parent project.
    set(SDL_SHARED OFF)
    set(SDL_STATIC ON)
    set(SDL_TEST_LIBRARY OFF)
    set(SDL_TESTS OFF)
    set(SDL_EXAMPLES OFF)
    set(SDL_INSTALL OFF)
    set(SDL_UNINSTALL OFF)
    # Needed: joystick (+gamepad), haptic, hidapi; events are always built.
    set(SDL_JOYSTICK ON)
    set(SDL_HAPTIC ON)
    set(SDL_HIDAPI ON)
    # Not needed. On Windows SDL's joystick code uses its own helper window from
    # src/core/windows, so the video subsystem is not required (verified: builds and
    # enumerates a real pad with SDL_VIDEO OFF, see docs/INPUT.md).
    set(SDL_AUDIO OFF)
    set(SDL_VIDEO OFF)
    set(SDL_RENDER OFF)
    set(SDL_GPU OFF)
    set(SDL_CAMERA OFF)
    set(SDL_POWER OFF)
    set(SDL_SENSOR OFF)
    set(SDL_DIALOG OFF)
    set(SDL_TRAY OFF)
    set(SDL_OPENGL OFF)
    set(SDL_OPENGLES OFF)
    set(SDL_VULKAN OFF)
    set(SDL_OFFSCREEN OFF)
    set(SDL_DUMMYVIDEO OFF)

    set(_sr_sdl_args)
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.28)
        list(APPEND _sr_sdl_args EXCLUDE_FROM_ALL SYSTEM)
    endif()
    FetchContent_Declare(SDL3
        GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
        GIT_TAG        ${SR_SDL3_GIT_TAG}
        GIT_SHALLOW    TRUE
        ${_sr_sdl_args}
    )
    FetchContent_MakeAvailable(SDL3)
endif()

if(TARGET SDL3::SDL3-static)
    set(SR_SDL3_TARGET SDL3::SDL3-static)
else()
    set(SR_SDL3_TARGET SDL3-static)
endif()

# ---------------------------------------------------------------------------
# sr_input: core + SDL3 gamepad backend + Win32 keyboard source.
# ---------------------------------------------------------------------------
add_library(sr_input STATIC sdl_gamepad_backend.cpp)
if(WIN32)
    target_sources(sr_input PRIVATE win32_keyboard.cpp)
endif()
target_link_libraries(sr_input PUBLIC sr_input_core PRIVATE ${SR_SDL3_TARGET})
sr_input_warnings(sr_input)

if(SR_INPUT_BUILD_TOOL)
    add_executable(sr_input_test tools/sr_input_test.cpp)
    target_link_libraries(sr_input_test PRIVATE sr_input)
    sr_input_warnings(sr_input_test)
endif()

if(SR_INPUT_BUILD_TESTS)
    enable_testing()
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../tests/input" "${CMAKE_CURRENT_BINARY_DIR}/tests")
endif()
