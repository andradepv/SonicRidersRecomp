# Resolves optional GPU SDKs. A requested feature whose SDK is missing is
# turned OFF with a clear warning; no dummy implementation is compiled in.

set(SR_RT_ENABLED OFF)
set(SR_DLSS_ENABLED OFF)
set(SR_FSR_ENABLED OFF)

if(ENABLE_RAYTRACING OR ENABLE_DLSS OR ENABLE_FSR)
    find_package(Vulkan 1.3 QUIET)
    if(NOT Vulkan_FOUND)
        message(WARNING "Vulkan SDK 1.3+ not found (set VULKAN_SDK). RT/DLSS/FSR forced OFF.")
        return()
    endif()
endif()

if(ENABLE_RAYTRACING)
    set(SR_RT_ENABLED ON)
endif()

if(ENABLE_DLSS)
    if(STREAMLINE_SDK_DIR AND EXISTS "${STREAMLINE_SDK_DIR}/include/sl.h")
        set(SR_DLSS_ENABLED ON)
        message(STATUS "DLSS: using Streamline at ${STREAMLINE_SDK_DIR}")
    else()
        message(WARNING "ENABLE_DLSS=ON but NVIDIA Streamline SDK not found "
                        "(set STREAMLINE_SDK_DIR). DLSS forced OFF; TAA fallback remains.")
    endif()
endif()

if(ENABLE_FSR)
    if(FIDELITYFX_SDK_DIR AND (EXISTS "${FIDELITYFX_SDK_DIR}/ffx-api/include/ffx_api/ffx_api.h"
                               OR EXISTS "${FIDELITYFX_SDK_DIR}/include/ffx_api/ffx_api.h"))
        set(SR_FSR_ENABLED ON)
        message(STATUS "FSR: using FidelityFX SDK at ${FIDELITYFX_SDK_DIR}")
    else()
        message(WARNING "ENABLE_FSR=ON but AMD FidelityFX SDK not found "
                        "(set FIDELITYFX_SDK_DIR). FSR forced OFF; TAA fallback remains.")
    endif()
endif()
