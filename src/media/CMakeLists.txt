# sr_media: probe / unpack / decode Sonic Riders (PS2) media formats from the user's disc.
# Works as add_subdirectory() of the root project and standalone:
#   cmake -S src/media -B build/media-standalone -G Ninja && cmake --build build/media-standalone
cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(sr_media LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
    if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
    endif()
endif()

option(SR_MEDIA_BUILD_TESTS "Build sr_media unit tests (tests/media)" ON)

get_filename_component(SR_MEDIA_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

add_library(sr_media STATIC
    adx.cpp
    dtpk.cpp
    mapped_file.cpp
    pack_dat.cpp
    probe.cpp
    sr_archive.cpp
    sr_lz.cpp
)
# Headers are included as "media/xxx.h" (same convention as "core/xxx.h").
target_include_directories(sr_media PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_features(sr_media PUBLIC cxx_std_20)

function(sr_media_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()
sr_media_warnings(sr_media)

add_executable(sr_media_probe tools/sr_media_probe.cpp)
target_link_libraries(sr_media_probe PRIVATE sr_media)
sr_media_warnings(sr_media_probe)

if(SR_MEDIA_BUILD_TESTS AND EXISTS "${SR_MEDIA_REPO_ROOT}/tests/media/CMakeLists.txt")
    # The root project calls enable_testing() after adding modules; enable it here too so the
    # tests in this subtree are registered in both build modes.
    enable_testing()
    add_subdirectory("${SR_MEDIA_REPO_ROOT}/tests/media" "${CMAKE_CURRENT_BINARY_DIR}/tests")
endif()
