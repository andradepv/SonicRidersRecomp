// Built instead of sr_gs_vulkan.cpp when the Vulkan SDK is missing: the CPU rasteriser is always used.
#include "sr_gs_vulkan.h"

std::unique_ptr<SrGsVulkan> SrGsVulkan::create(int, std::string &why)
{
    why = "this build has no Vulkan support";
    return nullptr;
}
