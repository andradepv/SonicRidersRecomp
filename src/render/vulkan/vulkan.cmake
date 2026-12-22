# Adds the Vulkan GS renderer to ps2_runtime. vulkan-1.dll is loaded at run time, so the program still starts
# on machines without it; only headers and glslc are needed to build.
set(SR_VK_DIR "${CMAKE_CURRENT_LIST_DIR}")
target_include_directories(ps2_runtime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
option(SR_VULKAN_PREBUILT "Use the committed SPIR-V and download the Vulkan headers: no Vulkan SDK needed" OFF)
if(ENABLE_VULKAN AND SR_VULKAN_PREBUILT)
    include(FetchContent)
    FetchContent_Declare(sr_vulkan_headers
        GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
        GIT_TAG vulkan-sdk-1.4.370.0
        GIT_SHALLOW TRUE
        SOURCE_SUBDIR none) # headers only
    FetchContent_MakeAvailable(sr_vulkan_headers)
elseif(ENABLE_VULKAN)
    find_program(SR_GLSLC glslc HINTS "$ENV{VULKAN_SDK}/Bin")
    find_path(SR_VULKAN_INCLUDE vulkan/vulkan.h HINTS "$ENV{VULKAN_SDK}/Include")
endif()
if(ENABLE_VULKAN AND SR_VULKAN_PREBUILT)
    target_sources(ps2_runtime PRIVATE "${SR_VK_DIR}/sr_gs_vulkan.cpp")
    set_source_files_properties("${SR_VK_DIR}/sr_gs_vulkan.cpp" TARGET_DIRECTORY ps2_runtime
        PROPERTIES INCLUDE_DIRECTORIES "${SR_VK_DIR}/shaders/prebuilt;${sr_vulkan_headers_SOURCE_DIR}/include")
    message(STATUS "Vulkan GS renderer: ON (committed SPIR-V)")
elseif(ENABLE_VULKAN AND SR_GLSLC AND SR_VULKAN_INCLUDE)
    set(SR_SPV_DIR "${CMAKE_BINARY_DIR}/shaders")
    file(MAKE_DIRECTORY "${SR_SPV_DIR}")
    set(SR_SPV)
    foreach(SR_SHADER gs.vert gs.frag expand.comp present.comp)
        add_custom_command(OUTPUT "${SR_SPV_DIR}/${SR_SHADER}.inc"
            COMMAND "${SR_GLSLC}" --target-env=vulkan1.3 -O -mfmt=c "${SR_VK_DIR}/shaders/${SR_SHADER}" -o "${SR_SPV_DIR}/${SR_SHADER}.inc"
            DEPENDS "${SR_VK_DIR}/shaders/${SR_SHADER}" "${SR_VK_DIR}/shaders/gs_common.glsl" VERBATIM)
        list(APPEND SR_SPV "${SR_SPV_DIR}/${SR_SHADER}.inc")
    endforeach()
    add_custom_target(sr_shaders DEPENDS ${SR_SPV})
    add_dependencies(ps2_runtime sr_shaders)
    target_sources(ps2_runtime PRIVATE "${SR_VK_DIR}/sr_gs_vulkan.cpp")
    set_source_files_properties("${SR_VK_DIR}/sr_gs_vulkan.cpp" TARGET_DIRECTORY ps2_runtime
        PROPERTIES INCLUDE_DIRECTORIES "${SR_SPV_DIR};${SR_VULKAN_INCLUDE}" OBJECT_DEPENDS "${SR_SPV}")
    message(STATUS "Vulkan GS renderer: ON (${SR_GLSLC})")
else()
    target_sources(ps2_runtime PRIVATE "${SR_VK_DIR}/sr_gs_vulkan_off.cpp")
    message(WARNING "Vulkan GS renderer: OFF (option off or Vulkan SDK not found); the CPU rasteriser draws everything")
endif()
