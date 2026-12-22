# SonicRidersBuilder.exe: takes the player's own disc image and builds the game.
#   cmake -S builder -B build/builder -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build/builder
cmake_minimum_required(VERSION 3.21)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded") # one file, no runtime to install
project(SonicRidersBuilder LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT SR_ROOT)
    get_filename_component(SR_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
endif()
add_executable(SonicRidersBuilder builder.cpp "${SR_ROOT}/src/core/iso9660.cpp" "${SR_ROOT}/src/core/sha256.cpp")
target_include_directories(SonicRidersBuilder PRIVATE "${SR_ROOT}/src")
target_compile_definitions(SonicRidersBuilder PRIVATE UNICODE _UNICODE NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_compile_options(SonicRidersBuilder PRIVATE /W4 /utf-8 /EHsc)
target_link_libraries(SonicRidersBuilder PRIVATE comdlg32 shell32 ole32)
