cmake_minimum_required(VERSION 3.21)
if(POLICY CMP0141)
    cmake_policy(SET CMP0141 NEW) # MSVC_DEBUG_INFORMATION_FORMAT
endif()
project(SonicRidersRecomp VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# ---------------------------------------------------------------------------
# Feature flags. Optional SDKs are OFF unless found: nothing is faked.
# ---------------------------------------------------------------------------
option(ENABLE_FFMPEG     "FFmpeg-backed .SFD (MPEG-1) video decoding"            ON)
option(ENABLE_VULKAN     "Draw the GS on the graphics card (needs the Vulkan SDK to build)" ON)
option(ENABLE_RAYTRACING "Vulkan KHR ray tracing path (M6)"                       OFF)
option(ENABLE_DLSS       "NVIDIA DLSS via Streamline/NGX (needs SDK, M5)"         OFF)
option(ENABLE_FSR        "AMD FidelityFX FSR 3.1+ (needs SDK, M5)"                OFF)
option(SR_BUILD_RECOMP_TOOLS "Build ps2_recomp / ps2_analyzer from PS2Recomp"     ON)
option(SR_BUILD_GAME     "Build the SonicRidersRecomp game executable"            ON)
set(SR_GENERATED_DIR "${CMAKE_CURRENT_SOURCE_DIR}/generated" CACHE PATH
    "Folder with C++ that ps2_recomp generated from YOUR SLUS_213.31 (never committed)")
set(STREAMLINE_SDK_DIR "$ENV{STREAMLINE_SDK_DIR}" CACHE PATH "NVIDIA Streamline SDK root")
set(FIDELITYFX_SDK_DIR "$ENV{FIDELITYFX_SDK_DIR}" CACHE PATH "AMD FidelityFX SDK root")

include(SROptionalSdks)

# ---------------------------------------------------------------------------
# PS2Recomp (submodule, never edited).
#  * Its recompiler/analyzer CMake assumes it is the top-level project
#    (uses CMAKE_SOURCE_DIR), so those host tools build as an ExternalProject.
#  * The runtime + IOP libraries are self-contained and are added directly.
# ---------------------------------------------------------------------------
set(SR_PS2RECOMP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/PS2Recomp")
if(NOT EXISTS "${SR_PS2RECOMP_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "external/PS2Recomp is missing. Run: git submodule update --init --recursive")
endif()

if(SR_BUILD_RECOMP_TOOLS)
    include(ExternalProject)
    # The public copy leaves ps2_analyzer out: config/recomp.toml already holds what it finds.
    set(SR_ANALYZER OFF)
    set(SR_RECOMP_TARGETS ps2_recomp)
    if(EXISTS "${SR_PS2RECOMP_DIR}/ps2xAnalyzer/CMakeLists.txt")
        set(SR_ANALYZER ON)
        list(APPEND SR_RECOMP_TARGETS ps2_analyzer)
    endif()
    ExternalProject_Add(ps2recomp_tools
        SOURCE_DIR "${SR_PS2RECOMP_DIR}"
        BINARY_DIR "${CMAKE_BINARY_DIR}/ps2recomp_tools"
        CMAKE_GENERATOR "${CMAKE_GENERATOR}"
        CMAKE_ARGS
            -DCMAKE_BUILD_TYPE=Release          # host tools: always optimised
            -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
            -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
            -DPS2X_BUILD_RECOMP=ON -DPS2X_BUILD_ANALYZER=${SR_ANALYZER}
            -DPS2X_BUILD_RUNTIME=OFF -DPS2X_BUILD_TEST=OFF -DPS2X_BUILD_STUDIO=OFF
        BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --target ${SR_RECOMP_TARGETS}
        INSTALL_COMMAND ""
        USES_TERMINAL_BUILD ON
        EXCLUDE_FROM_ALL ON
    )
endif()

if(SR_BUILD_GAME)
    set(PS2X_ENABLE_FFMPEG ${ENABLE_FFMPEG} CACHE BOOL "" FORCE)
    # The very verbose per-function tracker costs a lot of speed; keep it opt-in.
    set(PS2X_ENABLE_AGRESSIVE_LOGS OFF CACHE BOOL "")
    add_subdirectory("${SR_PS2RECOMP_DIR}/ps2xIOP" ps2xIOP)
    add_subdirectory("${SR_PS2RECOMP_DIR}/ps2xRuntime" ps2xRuntime)

    # Runtime fixes the game needs but upstream lacks live as patched copies of single runtime
    # sources under src/runtime_patches/ (each documents its change); they replace the
    # submodule's file in the ps2_runtime target, so the submodule itself is never edited.
    get_target_property(SR_RUNTIME_SOURCES ps2_runtime SOURCES)
    file(GLOB SR_RUNTIME_PATCHES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime_patches/*.cpp")
    foreach(SR_PATCH ${SR_RUNTIME_PATCHES})
        get_filename_component(SR_PATCH_NAME "${SR_PATCH}" NAME)
        list(FILTER SR_RUNTIME_SOURCES EXCLUDE REGEX "/${SR_PATCH_NAME}$")
        list(APPEND SR_RUNTIME_SOURCES "${SR_PATCH}")
        message(STATUS "ps2_runtime: using patched ${SR_PATCH_NAME}")
    endforeach()
    set_property(TARGET ps2_runtime PROPERTY SOURCES ${SR_RUNTIME_SOURCES})
    # The same for the emulated I/O processor (sound, pads): src/runtime_patches/iop/.
    get_target_property(SR_IOP_SOURCES ps2_iop SOURCES)
    file(GLOB SR_IOP_PATCHES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime_patches/iop/*.cpp")
    foreach(SR_PATCH ${SR_IOP_PATCHES})
        get_filename_component(SR_PATCH_NAME "${SR_PATCH}" NAME)
        list(FILTER SR_IOP_SOURCES EXCLUDE REGEX "/${SR_PATCH_NAME}$")
        list(APPEND SR_IOP_SOURCES "${SR_PATCH}")
        message(STATUS "ps2_iop: using patched ${SR_PATCH_NAME}")
    endforeach()
    set_property(TARGET ps2_iop PROPERTY SOURCES ${SR_IOP_SOURCES})
    target_include_directories(ps2_iop PRIVATE "${SR_PS2RECOMP_DIR}/ps2xIOP/src/emulator/core" "${SR_PS2RECOMP_DIR}/ps2xIOP/src/emulator" "${SR_PS2RECOMP_DIR}/ps2xIOP/src")
    # AVX2 rasteriser: selected at run time (cpuid), so only this file may use the wider instructions.
    # /GL- keeps the linker from inlining its code into the rest.
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/runtime_patches/sr_gs_fast.cpp" TARGET_DIRECTORY ps2_runtime
        PROPERTIES COMPILE_OPTIONS "/arch:AVX2;/GL-")
# This patched copy includes headers that sit next to the original.
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/runtime_patches/ps2_runtime.cpp" TARGET_DIRECTORY ps2_runtime
    PROPERTIES INCLUDE_DIRECTORIES "${SR_PS2RECOMP_DIR}/ps2xRuntime/src/lib")
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/runtime_patches/MemoryCard.cpp" TARGET_DIRECTORY ps2_runtime
    PROPERTIES INCLUDE_DIRECTORIES "${SR_PS2RECOMP_DIR}/ps2xRuntime/src/lib/Kernel/Stubs;${SR_PS2RECOMP_DIR}/ps2xRuntime/src/lib/Kernel;${SR_PS2RECOMP_DIR}/ps2xRuntime/src/lib")
# Graphics card renderer (M3). Without the SDK the runtime builds a stub that says so and stays on the CPU.
include("${CMAKE_CURRENT_SOURCE_DIR}/src/render/vulkan/vulkan.cmake")
# Patched runtime headers (same layout as upstream, see each file) shadow the originals for
# the runtime and everything linking it.
target_include_directories(ps2_runtime BEFORE PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime_patches/include")
# Ninja does not notice a header that newly shadows an upstream one (its recorded dependencies name
# the old path): raise this number whenever a file is added to src/runtime_patches/include.
target_compile_definitions(ps2_runtime PUBLIC SR_PATCHED_HEADERS_REV=3)
target_include_directories(ps2_runtime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime_patches")
# Line info for the runtime (profiling hot loops with SR_SAMPLE_LINES); does not change codegen.
if(MSVC)
    set_property(TARGET ps2_runtime PROPERTY MSVC_DEBUG_INFORMATION_FORMAT "ProgramDatabase")
endif()
# Ahead-of-time translated VU1 microcode: written by the game itself when run with
# SR_VU1_AOT_EMIT=generated/vu1_aot (derived from the user's disc, never committed).
file(GLOB SR_VU1_AOT_SOURCES CONFIGURE_DEPENDS "${SR_GENERATED_DIR}/vu1_aot/vu1_aot_*.cpp")
if(SR_VU1_AOT_SOURCES AND EXISTS "${SR_GENERATED_DIR}/vu1_aot/vu1_aot_registry.inc")
    list(LENGTH SR_VU1_AOT_SOURCES _sr_aot_count)
    message(STATUS "ps2_runtime: ${_sr_aot_count} translated VU1 microcode images")
    target_sources(ps2_runtime PRIVATE ${SR_VU1_AOT_SOURCES})
    # Whole-program optimisation of these big straight-line functions exhausts the linker's
    # code-generation heap (C1002): optimise them per file instead.
    set_source_files_properties(${SR_VU1_AOT_SOURCES} TARGET_DIRECTORY ps2_runtime PROPERTIES COMPILE_OPTIONS "/GL-")
    # Only this file looks at it: the rest of the runtime is not rebuilt when the translations appear.
    set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime_patches/sr_vu1_fast.cpp" TARGET_DIRECTORY ps2_runtime
        APPEND PROPERTY COMPILE_DEFINITIONS SR_HAVE_VU1_AOT=1)
    set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime_patches/sr_vu1_fast.cpp" TARGET_DIRECTORY ps2_runtime
        APPEND PROPERTY INCLUDE_DIRECTORIES "${SR_GENERATED_DIR}")
endif()
endif()

# ---------------------------------------------------------------------------
# Native core: settings, paths, logging, ISO9660, SHA-256 (no game data).
# ---------------------------------------------------------------------------
add_library(sr_core STATIC
    src/core/paths.cpp
    src/core/settings.cpp
    src/core/sha256.cpp
    src/core/iso9660.cpp
    src/core/game_data.cpp
    src/core/log.cpp
)
target_include_directories(sr_core PUBLIC src)
if(MSVC)
    target_compile_options(sr_core PRIVATE /W4 /utf-8)
    target_compile_definitions(sr_core PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
endif()
if(WIN32)
    target_link_libraries(sr_core PRIVATE shell32)
endif()

# Subsystem modules. Each src/<module>/CMakeLists.txt also builds standalone
# (cmake -S src/<module>) so modules can be developed in parallel.
foreach(SR_MODULE media input)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/${SR_MODULE}/CMakeLists.txt")
        add_subdirectory(src/${SR_MODULE})
    endif()
endforeach()

if(TARGET ps2_runtime AND WIN32)
    # Offline timing and bit-exactness check of the GS rasteriser (see the source's header).
    add_executable(gs_replay EXCLUDE_FROM_ALL tests/gs_replay/gs_replay.cpp)
    target_link_libraries(gs_replay PRIVATE ps2_runtime)
    # Plays a PCSX2 GS dump and compares local memory with PCSX2's (picture oracle).
    add_executable(gs_dump EXCLUDE_FROM_ALL tests/gs_dump/gs_dump.cpp)
    target_link_libraries(gs_dump PRIVATE ps2_runtime)
    # Offline translation, timing and bit-exactness check of the VU1 executor.
    add_executable(vu1_replay EXCLUDE_FROM_ALL tests/vu1_replay/vu1_replay.cpp)
    target_link_libraries(vu1_replay PRIVATE ps2_runtime)
endif()

add_executable(sr_core_tests tests/core_tests.cpp)
target_link_libraries(sr_core_tests PRIVATE sr_core)
target_include_directories(sr_core_tests PRIVATE src/runtime_patches/include src/runtime_patches)
enable_testing()
add_test(NAME sr_core_tests COMMAND sr_core_tests)

# ---------------------------------------------------------------------------
# Game executable.
# ---------------------------------------------------------------------------
if(SR_BUILD_GAME)
    set(SR_HAVE_RECOMP_OUTPUT OFF)
    if(EXISTS "${SR_GENERATED_DIR}/register_functions.cpp")
        set(SR_HAVE_RECOMP_OUTPUT ON)
        file(GLOB SR_GENERATED_SOURCES CONFIGURE_DEPENDS "${SR_GENERATED_DIR}/*.cpp")
        list(LENGTH SR_GENERATED_SOURCES SR_GENERATED_COUNT)
        message(STATUS "Recompiled output: ${SR_GENERATED_COUNT} files in ${SR_GENERATED_DIR}")
    else()
        message(WARNING
            "No recompiled output in ${SR_GENERATED_DIR}.\n"
            "The executable will build but can only validate/extract game data.\n"
            "Generate it with: tools/recompile.ps1 (see docs/GHIDRA_WORKFLOW.md).")
        set(SR_GENERATED_SOURCES
            "${CMAKE_CURRENT_SOURCE_DIR}/external/PS2Recomp/ps2xRuntime/src/runner/register_functions.cpp")
    endif()

    file(GLOB SR_OVERRIDE_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/overrides/*.cpp")

    add_executable(SonicRidersRecomp
        src/main.cpp
        ${SR_OVERRIDE_SOURCES}
        ${SR_GENERATED_SOURCES}
    )
    # In-game menu (Dear ImGui, which PS2Recomp fetches with its debug UI). A library of its own: a new option on the
    # game's target would recompile all the generated code.
    if(TARGET rlImGui)
        add_library(sr_menu STATIC src/ui/menu.cpp src/ui/host.cpp)
        target_link_libraries(sr_menu PRIVATE sr_core sr_input ps2_runtime rlImGui imgui shell32)
        if(MSVC)
            target_compile_options(sr_menu PRIVATE /utf-8)
            target_compile_definitions(sr_menu PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
        endif()
        target_link_libraries(SonicRidersRecomp PRIVATE $<LINK_ONLY:sr_menu>)
        set_source_files_properties(src/main.cpp PROPERTIES COMPILE_DEFINITIONS SR_HAVE_MENU=1)
    else()
        message(WARNING "PS2X_ENABLE_DEBUG_UI is OFF: no in-game menu")
    endif()
    target_include_directories(SonicRidersRecomp PRIVATE src)
    if(SR_HAVE_RECOMP_OUTPUT)
        target_include_directories(SonicRidersRecomp PRIVATE "${SR_GENERATED_DIR}")
        target_compile_definitions(SonicRidersRecomp PRIVATE SR_HAVE_RECOMP_OUTPUT=1)
        # Generated code is huge and literal: unity build + big objects.
        # Optimised builds of literal generated code need ~2-4 GB per cl.exe: cap parallel
        # heavy compiles and use smaller unity batches there (C1002 otherwise on 32 GB).
        set(SR_HEAVY_JOBS 6 CACHE STRING "Max parallel compiles of generated code")
        set_property(GLOBAL APPEND PROPERTY JOB_POOLS sr_heavy=${SR_HEAVY_JOBS})
        # Unity groups are keyed by guest address (one group per 2^SR_UNITY_GROUP_SHIFT bytes
        # of guest code), not by position in the file list: regenerating with a few new
        # functions then only rebuilds the groups those functions fall in.
        set(SR_UNITY_GROUP_SHIFT 12 CACHE STRING "log2 of guest bytes per unity group (hex digits dropped x4)")
        # Huge generated functions (giant state machines, up to ~15 MB of C++) exhaust the
        # compiler heap (C1060/C1002) when optimised or batched: build them alone, and
        # unoptimised above SR_HUGE_TU_BYTES in optimised configs.
        set(SR_STANDALONE_TU_BYTES 1048576 CACHE STRING "Generated files above this are not unity-batched")
        set(SR_HUGE_TU_BYTES 2097152 CACHE STRING "Generated files above this are built with /Od in optimised configs")
        set_target_properties(SonicRidersRecomp PROPERTIES
            UNITY_BUILD ON UNITY_BUILD_MODE GROUP JOB_POOL_COMPILE sr_heavy)
        # Full debug info for ~370 MB of generated C++ costs several GB of objects/PDB and
        # is rarely useful; function names (public symbols) still reach the PDB without it.
        option(SR_GENERATED_DEBUG_INFO "Emit full debug info for the game target (large)" OFF)
        if(MSVC AND NOT SR_GENERATED_DEBUG_INFO)
            set_target_properties(SonicRidersRecomp PROPERTIES MSVC_DEBUG_INFORMATION_FORMAT "")
            target_link_options(SonicRidersRecomp PRIVATE "/DEBUG")
        endif()
        math(EXPR _sr_drop "${SR_UNITY_GROUP_SHIFT} / 4")
        set(_sr_groups "")
        set(_sr_standalone "")
        set(_sr_huge "")
        foreach(_src IN LISTS SR_GENERATED_SOURCES)
            if(_src MATCHES "register_functions\\.cpp$")
                continue()
            endif()
            file(SIZE "${_src}" _size)
            if(_size GREATER SR_STANDALONE_TU_BYTES)
                list(APPEND _sr_standalone "${_src}")
                if(_size GREATER SR_HUGE_TU_BYTES)
                    list(APPEND _sr_huge "${_src}")
                endif()
                continue()
            endif()
            if(_src MATCHES "_0x([0-9a-fA-F]+)\\.cpp$")
                set(_hex "${CMAKE_MATCH_1}")
                string(LENGTH "${_hex}" _len)
                math(EXPR _keep "${_len} - ${_sr_drop}")
                if(_keep GREATER 0)
                    string(SUBSTRING "${_hex}" 0 ${_keep} _key)
                else()
                    set(_key "0")
                endif()
            else()
                set(_key "misc")
            endif()
            if(NOT DEFINED _sr_group_${_key})
                list(APPEND _sr_groups ${_key})
            endif()
            list(APPEND _sr_group_${_key} "${_src}")
        endforeach()
        foreach(_key IN LISTS _sr_groups)
            set_source_files_properties(${_sr_group_${_key}} PROPERTIES UNITY_GROUP "g${_key}")
        endforeach()
        list(LENGTH _sr_groups _ng)
        list(LENGTH _sr_standalone _ns)
        list(LENGTH _sr_huge _nh)
        message(STATUS "Generated code: ${_ng} unity groups, ${_ns} standalone TUs (${_nh} unoptimised)")
        if(_sr_huge)
            set_source_files_properties(${_sr_huge} PROPERTIES
                COMPILE_OPTIONS "$<$<NOT:$<CONFIG:Debug>>:/Od;/Ob0>")
        endif()
        # The function table is one huge TU: build it alone, unoptimised.
        set_source_files_properties("${SR_GENERATED_DIR}/register_functions.cpp" PROPERTIES
            COMPILE_OPTIONS "/Od;/Ob0")
    endif()
    target_link_libraries(SonicRidersRecomp PRIVATE sr_core ps2_runtime)
    if(TARGET sr_input)
        target_link_libraries(SonicRidersRecomp PRIVATE sr_input)
    endif()
    if(TARGET sr_media)
        target_link_libraries(SonicRidersRecomp PRIVATE sr_media)
    endif()
    target_compile_definitions(SonicRidersRecomp PRIVATE
        SR_VERSION="${PROJECT_VERSION}"
        $<$<BOOL:${SR_RT_ENABLED}>:SR_ENABLE_RAYTRACING=1>
        $<$<BOOL:${SR_DLSS_ENABLED}>:SR_ENABLE_DLSS=1>
        $<$<BOOL:${SR_FSR_ENABLED}>:SR_ENABLE_FSR=1>)
    if(MSVC)
        target_compile_options(SonicRidersRecomp PRIVATE /bigobj /FS /utf-8)
        target_compile_definitions(SonicRidersRecomp PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
        # Same raylib/WinAPI CloseWindow clash PS2Recomp works around.
        target_link_options(SonicRidersRecomp PRIVATE "/FORCE:MULTIPLE" "/STACK:16777216")
    endif()
    if(COMMAND ps2x_stage_ffmpeg_runtime_dlls)
        ps2x_stage_ffmpeg_runtime_dlls(SonicRidersRecomp)
    endif()
endif()

message(STATUS "---- Sonic Riders Recomp features ----")
message(STATUS "  FFmpeg (SFD video) : ${ENABLE_FFMPEG}")
message(STATUS "  Ray tracing        : ${SR_RT_ENABLED}")
message(STATUS "  DLSS               : ${SR_DLSS_ENABLED}")
message(STATUS "  FSR                : ${SR_FSR_ENABLED}")
message(STATUS "  Recompiled output  : ${SR_HAVE_RECOMP_OUTPUT}")
