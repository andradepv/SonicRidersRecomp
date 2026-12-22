// See sr_gs_vulkan.h. Shader records (State, Prim) mirror shaders/gs_common.glsl.
#include "sr_gs_vulkan.h"
#include "sr_gs_fast.h"
#include "runtime/gs/ps2_gs_memory.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <stdexcept>

// Triangle set-up must round exactly as sr_gs_fast.cpp does: the denominator of a sliver nearly cancels out.
#pragma float_control(precise, on)
#pragma fp_contract(off)

namespace
{
    const uint32_t kVertSpv[] =
#include "gs.vert.inc"
        ;
    const uint32_t kFragSpv[] =
#include "gs.frag.inc"
        ;
    const uint32_t kExpandSpv[] =
#include "expand.comp.inc"
        ;
    const uint32_t kPresentSpv[] =
#include "present.comp.inc"
        ;

    constexpr uint32_t kVramSize = 4u << 20, kPage = 8192u, kBindings = 10u;

    enum : uint32_t
    {
        fTme = 1u, fIip = 2u, fFst = 4u, fFge = 8u, fAbe = 16u, fLinear = 32u, fPabe = 64u, fDither = 128u, fAem = 256u, fFba = 512u,
        fFrame16 = 1024u, fFrame24 = 2048u, fDepth16 = 4096u, fDepth24 = 8192u, fZmask = 16384u, fTcc = 32768u, fTexHi = 65536u, fFrame32 = 131072u,
        kSprite = 0x80000000u
    };
    struct LevelRec
    {
        uint32_t base, stride;
        int32_t u[4], v[4];
    };
    struct StateRec
    {
        uint32_t flags, texKind, tfx, test;
        uint32_t alpha, alphaFix, fbmsk, clut;
        uint32_t frameBase, frameStep, frameTable, depthBase;
        uint32_t depthStep, depthTable, fogColor, texa;
        uint32_t texTable, shiftX, shiftY, bitsLog2;
        uint32_t bitOffset, valueMask, mipLevels, dimx0;
        uint32_t dimx1, scissorX0, scissorY0, scissorX1;
        uint32_t scissorY1, truncation, pad[2];
        float texSize[2];
        float limit[6];
        LevelRec level[7];
    };
    static_assert(sizeof(StateRec) == 440);
#pragma pack(push, 4)
    struct PrimRecPacked // scalar layout: the doubles follow at 4 byte alignment
    {
        uint32_t state;
        float pos[6];
        float a0, b0, a1, b1, wind, inv;
        uint32_t rgba[3];
        uint32_t fog;
        double z[3];
        float stq[9];
    };
#pragma pack(pop)
    static_assert(sizeof(PrimRecPacked) == 128);

#define SR_VK_INSTANCE(X) \
    X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties2) X(vkGetPhysicalDeviceFeatures2) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) X(vkDestroyInstance)
#define SR_VK_DEVICE(X) \
    X(vkGetDeviceQueue) X(vkDestroyDevice) X(vkDeviceWaitIdle) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) \
    X(vkBindBufferMemory) X(vkMapMemory) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) \
    X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreateGraphicsPipelines) X(vkCreateComputePipelines) X(vkDestroyPipeline) X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkWaitSemaphores) X(vkQueueSubmit2) X(vkCmdPipelineBarrier2) \
    X(vkCmdBeginRendering) X(vkCmdEndRendering) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdSetViewport) X(vkCmdSetScissor) \
    X(vkCmdDraw) X(vkCmdDispatch) X(vkCmdCopyBuffer) X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp2) X(vkGetQueryPoolResults)

    void check(VkResult r, const char *what)
    {
        if (r != VK_SUCCESS)
            throw std::runtime_error(std::string(what) + " failed (VkResult " + std::to_string(r) + ")");
    }

    class Renderer final : public SrGsVulkan
    {
    public:
        explicit Renderer(int scale) : m_scale(std::clamp(scale, 1, 4))
        {
            try
            {
                init();
            }
            catch (...)
            {
                destroy();
                throw;
            }
        }
        ~Renderer() override { destroy(); }

        bool supports(const GSDrawState &state, const uint32_t *clut) override
        {
            if (state.prim.type == GS_PRIM_LINE || state.prim.type == GS_PRIM_LINESTRIP || state.prim.type == GS_PRIM_POINT)
                clut = kNoPalette;
            return SrGsFast::prepare(m_probe, state, clut);
        }

        const Pages &gpuPages() const override { return m_gpuPages; }
        void cpuWrote(const Pages &pages) override { m_cpuPages |= pages; m_gpuPages &= ~pages; }
        int scale() const override { return m_scale; }
        const std::string &deviceName() const override { return m_deviceName; }
        Stats takeStats() override
        {
            Stats s = m_stats;
            m_stats = {};
            return s;
        }

        void draw(const std::vector<GSPrimitiveBatch> &prims, const std::vector<Palette> &cluts, const std::vector<int32_t> &clutIndex,
                  const Pages &written, bool feedback, const uint8_t *vram) override
        {
            if (prims.empty())
                return;
            reserve(static_cast<uint32_t>(std::min<size_t>(prims.size(), kMaxPrims / 2u)), 1u, vram);
            upload(vram);
            prepareTargets(prims, vram);
            m_paletteAt.assign(cluts.size(), UINT32_MAX);
            startRun();
            m_state = UINT32_MAX;
            const GSDrawState *previous = nullptr;
            int32_t previousClut = -2;
            for (size_t i = 0; i < prims.size(); ++i)
            {
                const GSPrimitiveBatch &b = prims[i];
                const int32_t ci = clutIndex[i];
                // Lines need one record per pixel; leave room for the longest and for a new state.
                if (m_slot->prims + 4200u > kMaxPrims || m_slot->states + 1u > kMaxStates || m_slot->palettes + 1u > kMaxPalettes)
                {
                    endRun(feedback);
                    submitSlot();
                    beginSlot();
                    startRun();
                    std::fill(m_paletteAt.begin(), m_paletteAt.end(), UINT32_MAX);
                    m_state = UINT32_MAX;
                }
                if (m_state == UINT32_MAX || ci != previousClut || std::memcmp(previous, &b.state, sizeof(GSDrawState)) != 0)
                {
                    addState(b.state, ci >= 0 ? &cluts[static_cast<size_t>(ci)] : nullptr, ci);
                    previous = &b.state;
                    previousClut = ci;
                }
                addPrimitive(b);
            }
            endRun(feedback);
            m_gpuPages |= written;
            m_stats.prims += prims.size();
        }

        void readback(uint8_t *vram) override
        {
            if (m_gpuPages.none())
                return;
            beginIfNeeded();
            barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
            copyPages(m_vram.buffer, 0u, m_readback.buffer, m_gpuPages);
            barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
            const uint64_t value = submitSlot();
            wait(value);
            for (uint32_t p = 0; p < 512u; ++p)
                if (m_gpuPages.test(p))
                    std::memcpy(vram + p * kPage, m_readback.mapped + p * kPage, kPage);
            m_gpuPages.reset();
            ++m_stats.readbacks;
        }

        void submit(const uint8_t *vram) override
        {
            (void)vram;
            if (m_slot && m_slot->recording && m_slot->used)
                submitSlot();
        }
        void finish(const uint8_t *vram) override
        {
            submit(vram);
            wait(m_value);
        }

        int capture(const uint8_t *vram, const Shown &shown, int avoidA, int avoidB) override
        {
            int k = 0;
            while (k == avoidA || k == avoidB)
                ++k;
            upload(vram);
            beginIfNeeded();
            barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
            const VkBufferCopy all{0, 0, kVramSize};
            vk.vkCmdCopyBuffer(m_slot->cmd, m_vram.buffer, m_captures[k].buffer, 1, &all);
            m_pictureSize[k][0] = m_pictureSize[k][1] = 0u;
            if (m_scale > 1 && shown.width != 0u && shown.height != 0u && shown.width <= kPictureWidth && shown.height <= kPictureHeight)
                convert(shown, k);
            barrier(VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
            m_slot->used = true;
            m_captureValue[k] = submitSlot();
            return k;
        }
        const uint8_t *waitCapture(int index) override
        {
            waitValue(m_captureValue[index]);
            return m_captures[index].mapped;
        }
        const uint8_t *waitPicture(int index, uint32_t &width, uint32_t &height) override
        {
            waitValue(m_captureValue[index]);
            width = m_pictureSize[index][0];
            height = m_pictureSize[index][1];
            return width ? m_pictures[index].mapped : nullptr;
        }

    private:
        static constexpr uint32_t kSlots = 4u, kMaxPrims = 65536u, kMaxStates = 8192u, kMaxPalettes = 4096u, kUploadBytes = 8u << 20;
        static constexpr uint32_t kCaptures = 3u, kPictureWidth = 720u, kPictureHeight = 576u;
        static inline const uint32_t kNoPalette[1] = {0u};

        struct Buffer
        {
            VkBuffer buffer = VK_NULL_HANDLE;
            VkDeviceMemory memory = VK_NULL_HANDLE;
            uint8_t *mapped = nullptr;
        };
        struct Slot // everything one submission uses
        {
            VkCommandBuffer cmd = VK_NULL_HANDLE;
            Buffer ring;
            VkDescriptorSet sets[2]{}; // textures from live memory, or from the snapshot
            uint32_t prims = 0, states = 0, palettes = 0, uploads = 0;
            uint64_t value = 0;
            bool recording = false, used = false, timed = false;
        };
        struct
        {
#define X(name) PFN_##name name = nullptr;
            SR_VK_INSTANCE(X) SR_VK_DEVICE(X)
#undef X
        } vk;

        // ---- set-up -------------------------------------------------------------------------------
        void init()
        {
            if (!SrGsFast::available())
                throw std::runtime_error("the processor lacks AVX2");
            m_library = LoadLibraryA("vulkan-1.dll");
            if (!m_library)
                throw std::runtime_error("vulkan-1.dll not found (no Vulkan driver)");
            const auto getInstance = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(m_library, "vkGetInstanceProcAddr"));
            const auto createInstance = reinterpret_cast<PFN_vkCreateInstance>(getInstance(nullptr, "vkCreateInstance"));
            VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
            app.pApplicationName = "GS renderer";
            app.apiVersion = VK_API_VERSION_1_3;
            VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
            ici.pApplicationInfo = &app;
            const char *layer = "VK_LAYER_KHRONOS_validation";
            if (std::getenv("SR_VK_VALIDATE")) // messages go to stdout
            {
                ici.enabledLayerCount = 1;
                ici.ppEnabledLayerNames = &layer;
            }
            check(createInstance(&ici, nullptr, &m_instance), "vkCreateInstance");
#define X(name) vk.name = reinterpret_cast<PFN_##name>(getInstance(m_instance, #name));
            SR_VK_INSTANCE(X)
#undef X
            pickDevice();
#define X(name) \
    vk.name = reinterpret_cast<PFN_##name>(vk.vkGetDeviceProcAddr(m_device, #name)); \
    if (!vk.name) \
        throw std::runtime_error("missing " #name);
            SR_VK_DEVICE(X)
#undef X
            vk.vkGetDeviceQueue(m_device, m_family, 0, &m_queue);

            VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
            type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
            VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
            check(vk.vkCreateSemaphore(m_device, &sci, nullptr, &m_timeline), "vkCreateSemaphore");
            VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qci.queryType = VK_QUERY_TYPE_TIMESTAMP;
            qci.queryCount = kSlots * 2u;
            check(vk.vkCreateQueryPool(m_device, &qci, nullptr, &m_queries), "vkCreateQueryPool");

            const VkBufferUsageFlags storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, both = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            const VkMemoryPropertyFlags local = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            m_hiSize = m_scale > 1 ? VkDeviceSize(kVramSize) * 2u * m_scale * m_scale : 256u;
            m_vram = createBuffer(kVramSize, storage | both, local, 0);
            m_snapshot = createBuffer(kVramSize, storage | both, local, 0);
            m_hi = createBuffer(m_hiSize, storage | both, local, 0);
            m_hiSnapshot = createBuffer(m_hiSize, storage | both, local, 0);
            m_readback = createBuffer(kVramSize, both, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
            for (Buffer &b : m_captures)
                b = createBuffer(kVramSize, both, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
            for (Buffer &b : m_pictures)
                b = createBuffer(m_scale > 1 ? VkDeviceSize(kPictureWidth) * kPictureHeight * 4u * m_scale * m_scale : 256u, storage, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
            SrGsFast::exportTables(m_tableWords, m_tableOffsets);
            m_tables = createBuffer(m_tableWords.size() * 4u, storage, host, local);
            std::memcpy(m_tables.mapped, m_tableWords.data(), m_tableWords.size() * 4u);

            createPipelines();
            createSlots(storage, host, local);
            m_cpuPages.set();
        }

        void pickDevice()
        {
            uint32_t count = 0;
            vk.vkEnumeratePhysicalDevices(m_instance, &count, nullptr);
            std::vector<VkPhysicalDevice> devices(count);
            vk.vkEnumeratePhysicalDevices(m_instance, &count, devices.data());
            std::string reason = "no Vulkan device";
            bool found = false, foundDiscrete = false;
            for (VkPhysicalDevice d : devices)
            {
                VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
                vk.vkGetPhysicalDeviceProperties2(d, &props);
                const std::string name = props.properties.deviceName;
                uint32_t n = 0;
                vk.vkEnumerateDeviceExtensionProperties(d, nullptr, &n, nullptr);
                std::vector<VkExtensionProperties> ext(n);
                vk.vkEnumerateDeviceExtensionProperties(d, nullptr, &n, ext.data());
                const bool interlock = std::any_of(ext.begin(), ext.end(), [](const VkExtensionProperties &e) { return std::strcmp(e.extensionName, VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME) == 0; });
                VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT il{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT};
                VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &il};
                VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
                VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
                VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
                if (props.properties.apiVersion < VK_API_VERSION_1_3 || !interlock)
                {
                    reason = name + " lacks " + (interlock ? "Vulkan 1.3" : "VK_EXT_fragment_shader_interlock");
                    continue;
                }
                vk.vkGetPhysicalDeviceFeatures2(d, &f);
                if (!il.fragmentShaderPixelInterlock || !f13.dynamicRendering || !f13.synchronization2 || !f12.scalarBlockLayout || !f12.timelineSemaphore ||
                    !f11.storageBuffer16BitAccess || !f.features.shaderInt16 || !f.features.shaderFloat64 || !f.features.fragmentStoresAndAtomics)
                {
                    reason = name + " lacks a required feature";
                    continue;
                }
                const bool discrete = props.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
                if (found && (foundDiscrete || !discrete))
                    continue;
                found = true;
                foundDiscrete = discrete;
                m_physical = d;
                m_deviceName = name;
                m_timestampNs = props.properties.limits.timestampPeriod;
            }
            if (!found)
                throw std::runtime_error(reason);

            uint32_t n = 0;
            vk.vkGetPhysicalDeviceQueueFamilyProperties(m_physical, &n, nullptr);
            std::vector<VkQueueFamilyProperties> families(n);
            vk.vkGetPhysicalDeviceQueueFamilyProperties(m_physical, &n, families.data());
            m_family = UINT32_MAX;
            for (uint32_t i = 0; i < n && m_family == UINT32_MAX; ++i)
                if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT))
                    m_family = i;
            if (m_family == UINT32_MAX)
                throw std::runtime_error("no graphics queue");
            vk.vkGetPhysicalDeviceMemoryProperties(m_physical, &m_memory);

            VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT il{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT};
            il.fragmentShaderPixelInterlock = VK_TRUE;
            VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &il};
            f13.dynamicRendering = f13.synchronization2 = f13.maintenance4 = VK_TRUE;
            f13.shaderDemoteToHelperInvocation = VK_TRUE;
            VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
            f12.scalarBlockLayout = f12.timelineSemaphore = VK_TRUE;
            VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
            f11.storageBuffer16BitAccess = VK_TRUE;
            VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
            f.features.shaderInt16 = f.features.shaderFloat64 = f.features.fragmentStoresAndAtomics = VK_TRUE;
            const float priority = 1.0f;
            VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
            q.queueFamilyIndex = m_family;
            q.queueCount = 1;
            q.pQueuePriorities = &priority;
            const char *extension = VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME;
            VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f};
            dci.queueCreateInfoCount = 1;
            dci.pQueueCreateInfos = &q;
            dci.enabledExtensionCount = 1;
            dci.ppEnabledExtensionNames = &extension;
            check(vk.vkCreateDevice(m_physical, &dci, nullptr, &m_device), "vkCreateDevice");
        }

        Buffer createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags need, VkMemoryPropertyFlags want)
        {
            Buffer b;
            VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bci.size = size;
            bci.usage = usage;
            check(vk.vkCreateBuffer(m_device, &bci, nullptr, &b.buffer), "vkCreateBuffer");
            m_buffers.push_back(b.buffer);
            VkMemoryRequirements req{};
            vk.vkGetBufferMemoryRequirements(m_device, b.buffer, &req);
            for (VkMemoryPropertyFlags flags : {need | want, need})
                for (uint32_t i = 0; i < m_memory.memoryTypeCount; ++i)
                {
                    if (!(req.memoryTypeBits & (1u << i)) || (m_memory.memoryTypes[i].propertyFlags & flags) != flags)
                        continue;
                    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                    mai.allocationSize = req.size;
                    mai.memoryTypeIndex = i;
                    if (vk.vkAllocateMemory(m_device, &mai, nullptr, &b.memory) != VK_SUCCESS)
                        continue;
                    m_allocations.push_back(b.memory);
                    check(vk.vkBindBufferMemory(m_device, b.buffer, b.memory, 0), "vkBindBufferMemory");
                    if (need & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
                        check(vk.vkMapMemory(m_device, b.memory, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void **>(&b.mapped)), "vkMapMemory");
                    return b;
                }
            throw std::runtime_error("out of graphics memory");
        }

        // SR_VK_FRAG=file.spv replaces the fragment shader, to try changes without a rebuild (diagnostic).
        VkShaderModule fragmentModule()
        {
            if (const char *path = std::getenv("SR_VK_FRAG"))
                if (std::FILE *f = std::fopen(path, "rb"))
                {
                    std::vector<uint32_t> code(1u << 18);
                    const size_t n = std::fread(code.data(), 4, code.size(), f);
                    std::fclose(f);
                    return module(code.data(), n * 4u);
                }
            return module(kFragSpv, sizeof(kFragSpv));
        }
        VkShaderModule module(const uint32_t *code, size_t bytes)
        {
            VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            ci.codeSize = bytes;
            ci.pCode = code;
            VkShaderModule m = VK_NULL_HANDLE;
            check(vk.vkCreateShaderModule(m_device, &ci, nullptr, &m), "vkCreateShaderModule");
            return m;
        }

        void createPipelines()
        {
            VkDescriptorSetLayoutBinding bindings[kBindings]{};
            for (uint32_t i = 0; i < kBindings; ++i)
                bindings[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
            VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            lci.bindingCount = kBindings;
            lci.pBindings = bindings;
            check(vk.vkCreateDescriptorSetLayout(m_device, &lci, nullptr, &m_setLayout), "vkCreateDescriptorSetLayout");
            const VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT, 0, 32};
            VkPipelineLayoutCreateInfo pci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            pci.setLayoutCount = 1;
            pci.pSetLayouts = &m_setLayout;
            pci.pushConstantRangeCount = 1;
            pci.pPushConstantRanges = &push;
            check(vk.vkCreatePipelineLayout(m_device, &pci, nullptr, &m_layout), "vkCreatePipelineLayout");

            const VkSpecializationMapEntry entry{0, 0, 4};
            const int32_t s = m_scale;
            const VkSpecializationInfo spec{1, &entry, 4, &s};
            const VkShaderModule vert = module(kVertSpv, sizeof(kVertSpv)), frag = fragmentModule(), expand = module(kExpandSpv, sizeof(kExpandSpv)), present = module(kPresentSpv, sizeof(kPresentSpv));
            VkPipelineShaderStageCreateInfo stages[2]{{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = vert;
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = frag;
            stages[0].pName = stages[1].pName = "main";
            stages[0].pSpecializationInfo = stages[1].pSpecializationInfo = &spec;
            VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            vp.viewportCount = vp.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            rs.cullMode = VK_CULL_MODE_NONE;
            rs.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            const VkDynamicState dynamic[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            dy.dynamicStateCount = 2;
            dy.pDynamicStates = dynamic;
            VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
            VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rendering};
            gp.stageCount = 2;
            gp.pStages = stages;
            gp.pVertexInputState = &vi;
            gp.pInputAssemblyState = &ia;
            gp.pViewportState = &vp;
            gp.pRasterizationState = &rs;
            gp.pMultisampleState = &ms;
            gp.pColorBlendState = &cb;
            gp.pDynamicState = &dy;
            gp.layout = m_layout;
            const VkResult drawn = vk.vkCreateGraphicsPipelines(m_device, VK_NULL_HANDLE, 1, &gp, nullptr, &m_drawPipeline);
            VkComputePipelineCreateInfo cp{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            cp.stage = stages[0];
            cp.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            cp.stage.module = expand;
            cp.layout = m_layout;
            const VkResult expanded = vk.vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &cp, nullptr, &m_expandPipeline);
            cp.stage.module = present;
            const VkResult presented = vk.vkCreateComputePipelines(m_device, VK_NULL_HANDLE, 1, &cp, nullptr, &m_presentPipeline);
            for (VkShaderModule m : {vert, frag, expand, present})
                vk.vkDestroyShaderModule(m_device, m, nullptr);
            check(drawn, "vkCreateGraphicsPipelines");
            check(expanded, "vkCreateComputePipelines");
            check(presented, "vkCreateComputePipelines");
        }

        void createSlots(VkBufferUsageFlags storage, VkMemoryPropertyFlags host, VkMemoryPropertyFlags local)
        {
            VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            cpi.queueFamilyIndex = m_family;
            check(vk.vkCreateCommandPool(m_device, &cpi, nullptr, &m_commandPool), "vkCreateCommandPool");
            const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, (kSlots * 2u + kCaptures) * kBindings};
            VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            dpi.maxSets = kSlots * 2u + kCaptures;
            dpi.poolSizeCount = 1;
            dpi.pPoolSizes = &size;
            check(vk.vkCreateDescriptorPool(m_device, &dpi, nullptr, &m_descriptorPool), "vkCreateDescriptorPool");
            for (Slot &s : m_slots)
            {
                VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                cai.commandPool = m_commandPool;
                cai.commandBufferCount = 1;
                check(vk.vkAllocateCommandBuffers(m_device, &cai, &s.cmd), "vkAllocateCommandBuffers");
                s.ring = createBuffer(kRingBytes, storage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, host, local);
                for (int k = 0; k < 2; ++k)
                    s.sets[k] = descriptors(s, k ? m_snapshot.buffer : m_vram.buffer, k ? m_hiSnapshot.buffer : m_hi.buffer, m_pictures[0].buffer);
            }
            for (uint32_t k = 0; k < kCaptures; ++k)
                m_presentSets[k] = descriptors(m_slots[0], m_vram.buffer, m_hi.buffer, m_pictures[k].buffer);
        }
        VkDescriptorSet descriptors(const Slot &s, VkBuffer tex, VkBuffer hiTex, VkBuffer picture)
        {
            VkDescriptorSet set = VK_NULL_HANDLE;
            VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
            dai.descriptorPool = m_descriptorPool;
            dai.descriptorSetCount = 1;
            dai.pSetLayouts = &m_setLayout;
            check(vk.vkAllocateDescriptorSets(m_device, &dai, &set), "vkAllocateDescriptorSets");
            const VkDescriptorBufferInfo info[kBindings] = {
                {m_vram.buffer, 0, VK_WHOLE_SIZE}, {m_vram.buffer, 0, VK_WHOLE_SIZE},
                {s.ring.buffer, kPrimsAt, kMaxPrims * sizeof(PrimRecPacked)}, {s.ring.buffer, kStatesAt, kMaxStates * sizeof(StateRec)},
                {s.ring.buffer, kPalettesAt, kMaxPalettes * 1024u}, {m_tables.buffer, 0, VK_WHOLE_SIZE}, {tex, 0, VK_WHOLE_SIZE},
                {m_hi.buffer, 0, VK_WHOLE_SIZE}, {hiTex, 0, VK_WHOLE_SIZE}, {picture, 0, VK_WHOLE_SIZE}};
            VkWriteDescriptorSet w[kBindings];
            for (uint32_t i = 0; i < kBindings; ++i)
            {
                w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                w[i].dstSet = set;
                w[i].dstBinding = i;
                w[i].descriptorCount = 1;
                w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                w[i].pBufferInfo = &info[i];
            }
            vk.vkUpdateDescriptorSets(m_device, kBindings, w, 0, nullptr);
            return set;
        }

        void destroy()
        {
            if (m_device)
            {
                if (vk.vkDeviceWaitIdle)
                    vk.vkDeviceWaitIdle(m_device);
                for (VkBuffer b : m_buffers)
                    vk.vkDestroyBuffer(m_device, b, nullptr);
                for (VkDeviceMemory m : m_allocations)
                    vk.vkFreeMemory(m_device, m, nullptr);
                if (vk.vkDestroyPipeline) // resolved together with the rest
                {
                    vk.vkDestroyPipeline(m_device, m_drawPipeline, nullptr);
                    vk.vkDestroyPipeline(m_device, m_expandPipeline, nullptr);
                    vk.vkDestroyPipeline(m_device, m_presentPipeline, nullptr);
                    vk.vkDestroyPipelineLayout(m_device, m_layout, nullptr);
                    vk.vkDestroyDescriptorPool(m_device, m_descriptorPool, nullptr);
                    vk.vkDestroyDescriptorSetLayout(m_device, m_setLayout, nullptr);
                    vk.vkDestroyCommandPool(m_device, m_commandPool, nullptr);
                    vk.vkDestroySemaphore(m_device, m_timeline, nullptr);
                    vk.vkDestroyQueryPool(m_device, m_queries, nullptr);
                }
                if (vk.vkDestroyDevice)
                    vk.vkDestroyDevice(m_device, nullptr);
            }
            if (m_instance && vk.vkDestroyInstance)
                vk.vkDestroyInstance(m_instance, nullptr);
            if (m_library)
                FreeLibrary(m_library);
            m_device = VK_NULL_HANDLE;
            m_instance = VK_NULL_HANDLE;
            m_library = nullptr;
        }

        // ---- submissions --------------------------------------------------------------------------
        void barrier(VkPipelineStageFlags2 from, VkAccessFlags2 wrote, VkPipelineStageFlags2 to, VkAccessFlags2 next)
        {
            VkMemoryBarrier2 m{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            m.srcStageMask = from;
            m.srcAccessMask = wrote;
            m.dstStageMask = to;
            m.dstAccessMask = next;
            VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            d.memoryBarrierCount = 1;
            d.pMemoryBarriers = &m;
            vk.vkCmdPipelineBarrier2(m_slot->cmd, &d);
        }
        static constexpr VkPipelineStageFlags2 kShaders = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        static constexpr VkAccessFlags2 kShaderAccess = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;

        void waitValue(uint64_t value)
        {
            VkSemaphoreWaitInfo w{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
            w.semaphoreCount = 1;
            w.pSemaphores = &m_timeline;
            w.pValues = &value;
            check(vk.vkWaitSemaphores(m_device, &w, UINT64_MAX), "vkWaitSemaphores");
        }
        void wait(uint64_t value)
        {
            const auto t = std::chrono::steady_clock::now();
            waitValue(value);
            ++m_stats.waits;
            m_stats.waitMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
        }
        void beginSlot()
        {
            m_slotIndex = (m_slotIndex + 1u) % kSlots;
            m_slot = &m_slots[m_slotIndex];
            if (m_slot->value)
                wait(m_slot->value);
            if (m_slot->timed)
            {
                uint64_t t[2] = {};
                if (vk.vkGetQueryPoolResults(m_device, m_queries, m_slotIndex * 2u, 2, sizeof(t), t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
                    m_stats.gpuMs += double(t[1] - t[0]) * m_timestampNs * 1e-6;
            }
            m_slot->prims = m_slot->states = m_slot->palettes = m_slot->uploads = 0u;
            m_slot->used = false;
            m_slot->recording = true;
            VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            b.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            check(vk.vkBeginCommandBuffer(m_slot->cmd, &b), "vkBeginCommandBuffer");
            vk.vkCmdResetQueryPool(m_slot->cmd, m_queries, m_slotIndex * 2u, 2);
            vk.vkCmdWriteTimestamp2(m_slot->cmd, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, m_queries, m_slotIndex * 2u);
            barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
        }
        void beginIfNeeded()
        {
            if (!m_slot || !m_slot->recording)
                beginSlot();
        }
        uint64_t submitSlot()
        {
            vk.vkCmdWriteTimestamp2(m_slot->cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, m_queries, m_slotIndex * 2u + 1u);
            check(vk.vkEndCommandBuffer(m_slot->cmd), "vkEndCommandBuffer");
            VkCommandBufferSubmitInfo c{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
            c.commandBuffer = m_slot->cmd;
            VkSemaphoreSubmitInfo s{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
            s.semaphore = m_timeline;
            s.value = ++m_value;
            s.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
            si.commandBufferInfoCount = 1;
            si.pCommandBufferInfos = &c;
            si.signalSemaphoreInfoCount = 1;
            si.pSignalSemaphoreInfos = &s;
            check(vk.vkQueueSubmit2(m_queue, 1, &si, VK_NULL_HANDLE), "vkQueueSubmit2");
            m_slot->value = m_value;
            m_slot->recording = false;
            m_slot->timed = true;
            ++m_stats.submits;
            return m_value;
        }
        void reserve(uint32_t prims, uint32_t states, const uint8_t *)
        {
            beginIfNeeded();
            if (m_slot->prims + prims + 4200u > kMaxPrims || m_slot->states + states > kMaxStates || m_slot->palettes >= kMaxPalettes)
            {
                submitSlot();
                beginSlot();
            }
        }

        void copyPages(VkBuffer from, VkDeviceSize fromBase, VkBuffer to, const Pages &pages)
        {
            std::vector<VkBufferCopy> &r = m_regions;
            r.clear();
            for (uint32_t p = 0; p < 512u; ++p)
            {
                if (!pages.test(p))
                    continue;
                const uint32_t first = p;
                while (p + 1u < 512u && pages.test(p + 1u))
                    ++p;
                r.push_back({fromBase + first * kPage, first * kPage, (p - first + 1u) * VkDeviceSize(kPage)});
            }
            if (!r.empty())
                vk.vkCmdCopyBuffer(m_slot->cmd, from, to, static_cast<uint32_t>(r.size()), r.data());
        }

        // Sends the pages the CPU changed.
        void upload(const uint8_t *vram)
        {
            if (m_cpuPages.none())
                return;
            beginIfNeeded();
            const uint32_t bytes = static_cast<uint32_t>(m_cpuPages.count()) * kPage;
            if (m_slot->uploads + bytes > kUploadBytes)
            {
                submitSlot();
                beginSlot();
            }
            std::vector<VkBufferCopy> &r = m_regions;
            r.clear();
            for (uint32_t p = 0; p < 512u; ++p)
            {
                if (!m_cpuPages.test(p))
                    continue;
                std::memcpy(m_slot->ring.mapped + kUploadsAt + m_slot->uploads, vram + p * kPage, kPage);
                r.push_back({kUploadsAt + m_slot->uploads, p * VkDeviceSize(kPage), kPage});
                m_slot->uploads += kPage;
                m_hiFormat[p] = 0u;
            }
            barrier(kShaders, kShaderAccess, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
            vk.vkCmdCopyBuffer(m_slot->cmd, m_slot->ring.buffer, m_vram.buffer, static_cast<uint32_t>(r.size()), r.data());
            barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, kShaders, kShaderAccess);
            m_slot->used = true;
            m_stats.uploadPages += r.size();
            m_cpuPages.reset();
        }

        // ---- drawing ------------------------------------------------------------------------------
        static void spanPages(uint32_t base, uint32_t bw, uint32_t shiftX, uint32_t shiftY, uint32_t blocksPerPage, uint32_t maxX, uint32_t maxY, uint32_t &first, uint32_t &count)
        {
            const uint32_t stride = std::max((bw * 64u) >> shiftX, 1u);
            first = base / blocksPerPage;
            count = std::min(512u, (maxY >> shiftY) * stride + (maxX >> shiftX) + 1u + (base % blocksPerPage ? 1u : 0u));
        }
        static bool half(uint32_t psm) { return psm == GS_PSM_CT16 || psm == GS_PSM_CT16S || psm == GS_PSM_Z16 || psm == GS_PSM_Z16S; }

        // Above native resolution, pages about to be drawn or shown need every sample filled in first.
        void fillPages(uint32_t pageBase, uint32_t fbw, uint32_t psm, uint32_t maxX, uint32_t maxY, bool &any)
        {
            uint32_t first = 0, count = 0;
            const uint8_t want = psm == GS_PSM_Z16 || psm == GS_PSM_Z16S ? 17u : half(psm) ? 16u : 32u;
            spanPages(pageBase * 32u, fbw, 6u, want != 32u ? 6u : 5u, 32u, maxX, maxY, first, count);
            for (uint32_t i = 0; i < count; ++i)
            {
                const uint32_t p = (first + i) % 512u;
                if (m_hiFormat[p] == want)
                    continue;
                m_hiFormat[p] = want;
                if (!any)
                {
                    barrier(kShaders, kShaderAccess, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, kShaderAccess);
                    vk.vkCmdBindPipeline(m_slot->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_expandPipeline);
                    vk.vkCmdBindDescriptorSets(m_slot->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_layout, 0, 1, &m_slot->sets[0], 0, nullptr);
                    any = true;
                }
                const uint32_t push[2] = {p, want};
                vk.vkCmdPushConstants(m_slot->cmd, m_layout, VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, push);
                vk.vkCmdDispatch(m_slot->cmd, 32, 1, 1);
                ++m_stats.expandedPages;
            }
        }
        void prepareTargets(const std::vector<GSPrimitiveBatch> &prims, const uint8_t *)
        {
            if (m_scale == 1)
                return;
            const GSDrawState *previous = nullptr;
            bool any = false;
            for (const GSPrimitiveBatch &b : prims)
            {
                const GSContext &c = b.state.context;
                if (previous && std::memcmp(&previous->context.frame, &c.frame, sizeof(c.frame)) == 0 && std::memcmp(&previous->context.zbuf, &c.zbuf, sizeof(c.zbuf)) == 0 &&
                    std::memcmp(&previous->context.scissor, &c.scissor, sizeof(c.scissor)) == 0 && previous->context.test == c.test)
                    continue;
                previous = &b.state;
                const uint32_t fbw = std::max<uint32_t>(c.frame.fbw, 1u);
                fillPages(c.frame.fbp, fbw, c.frame.psm, c.scissor.x1, c.scissor.y1, any);
                if (((c.test >> 17) & 3u) > 1u || !c.zbuf.zmask)
                    fillPages(c.zbuf.zbp, fbw, c.zbuf.psm, c.scissor.x1, c.scissor.y1, any);
            }
            if (any)
                barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, kShaderAccess, kShaders, kShaderAccess);
        }
        void convert(const Shown &f, int k)
        {
            if (f.psm != GS_PSM_CT16 && f.psm != GS_PSM_CT16S && f.psm != GS_PSM_CT32 && f.psm != GS_PSM_CT24)
                return;
            const uint32_t fbw = std::max(f.fbw, 1u), pagePixels = half(f.psm) ? 4096u : 2048u;
            bool any = false;
            fillPages(f.fbp, fbw, f.psm, f.x + f.width - 1u, f.y + f.height - 1u, any);
            barrier(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, kShaderAccess);
            vk.vkCmdBindPipeline(m_slot->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_presentPipeline);
            vk.vkCmdBindDescriptorSets(m_slot->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m_layout, 0, 1, &m_presentSets[k], 0, nullptr);
            const uint32_t push[8] = {f.fbp * pagePixels, fbw * pagePixels, m_tableOffsets.target(f.psm), half(f.psm) ? 1u : 0u, f.x, f.y, f.width, f.height};
            vk.vkCmdPushConstants(m_slot->cmd, m_layout, VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), push);
            const uint32_t s = static_cast<uint32_t>(m_scale);
            vk.vkCmdDispatch(m_slot->cmd, (f.width * s + 7u) / 8u, (f.height * s + 7u) / 8u, 1);
            m_pictureSize[k][0] = f.width * s;
            m_pictureSize[k][1] = f.height * s;
        }

        bool textureIsHi(const GSDrawState &state)
        {
            if (m_scale == 1 || !state.prim.tme || m_setup.mip.levels != 0)
                return false;
            const GSTex0Reg &t = state.context.tex0;
            const bool h = half(t.psm);
            if (!h && t.psm != GS_PSM_CT32 && t.psm != GS_PSM_CT24)
                return false;
            uint32_t first = 0, count = 0;
            spanPages(t.tbp0, std::max<uint32_t>(t.tbw, 1u), 6u, h ? 6u : 5u, 32u, std::max<int>(state.textureWidth, 1) - 1, std::max<int>(state.textureHeight, 1) - 1, first, count);
            // Textures are often declared taller than the frame they show: the first page decides.
            return m_hiFormat[first % 512u] == (h ? 16u : 32u);
        }

        void startRun()
        {
            m_runFirst = m_slot->prims;
            m_earlyDepth = true;
            m_clip[0] = m_clip[1] = INT32_MAX;
            m_clip[2] = m_clip[3] = -1;
        }
        void endRun(bool feedback)
        {
            const uint32_t n = m_slot->prims - m_runFirst;
            if (n == 0u || m_clip[2] < m_clip[0] || m_clip[3] < m_clip[1])
                return;
            const VkCommandBuffer cmd = m_slot->cmd;
            if (feedback)
            {
                const VkBufferCopy all{0, 0, kVramSize}, allHi{0, 0, m_hiSize};
                barrier(kShaders, kShaderAccess, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
                vk.vkCmdCopyBuffer(cmd, m_vram.buffer, m_snapshot.buffer, 1, &all);
                if (m_scale > 1)
                    vk.vkCmdCopyBuffer(cmd, m_hi.buffer, m_hiSnapshot.buffer, 1, &allHi);
                barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, kShaders, kShaderAccess);
                ++m_stats.snapshots;
            }
            else
                barrier(kShaders, kShaderAccess, kShaders, kShaderAccess);
            const int32_t s = m_scale;
            VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
            r.renderArea = {{m_clip[0] * s, m_clip[1] * s}, {static_cast<uint32_t>((m_clip[2] - m_clip[0] + 1) * s), static_cast<uint32_t>((m_clip[3] - m_clip[1] + 1) * s)}};
            r.layerCount = 1;
            vk.vkCmdBeginRendering(cmd, &r);
            const VkViewport vp{0.0f, 0.0f, 8192.0f, 8192.0f, 0.0f, 1.0f};
            vk.vkCmdSetViewport(cmd, 0, 1, &vp);
            vk.vkCmdSetScissor(cmd, 0, 1, &r.renderArea);
            vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_drawPipeline);
            vk.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, 1, &m_slot->sets[feedback ? 1 : 0], 0, nullptr);
            const uint32_t push[2] = {m_earlyDepth ? 1u : 0u, 0u};
            vk.vkCmdPushConstants(cmd, m_layout, VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, push);
            vk.vkCmdDraw(cmd, n * 6u, 1, m_runFirst * 6u, 0);
            vk.vkCmdEndRendering(cmd);
            m_slot->used = true;
            ++m_stats.draws;
        }

        void addState(const GSDrawState &source, const Palette *palette, int32_t paletteIndex)
        {
            GSDrawState state;
            std::memcpy(static_cast<void *>(&state), &source, sizeof(state));
            const uint32_t type = state.prim.type;
            if (type == GS_PRIM_LINE || type == GS_PRIM_LINESTRIP || type == GS_PRIM_POINT)
                state.prim.tme = false; // as in the reference path
            const uint32_t *clut = palette && state.prim.tme ? palette->data() : kNoPalette;
            m_setup.valid = false;
            SrGsFast::prepare(m_setup, state, clut);
            const SrGsFast::Setup &p = m_setup;
            const GSContext &c = state.context;
            StateRec s{};
            auto flag = [&](bool on, uint32_t f) { s.flags |= on ? f : 0u; };
            flag(state.prim.tme, fTme);
            flag(state.prim.iip, fIip);
            flag(state.prim.fst, fFst);
            flag(state.prim.fge, fFge);
            flag(state.prim.abe, fAbe);
            flag(state.linearFilter, fLinear);
            flag(state.pabe, fPabe);
            flag(p.dither, fDither);
            flag(state.texa.aem, fAem);
            flag((c.fba & 1u) != 0u, fFba);
            flag(p.frame16, fFrame16);
            flag(p.frame24, fFrame24);
            flag(c.frame.psm == GS_PSM_CT32, fFrame32);
            flag(p.depth16, fDepth16);
            flag(p.depth24, fDepth24);
            flag(c.zbuf.zmask, fZmask);
            flag(c.tex0.tcc != 0u, fTcc);
            flag(textureIsHi(state), fTexHi);
            s.texKind = static_cast<uint32_t>(p.texKind);
            s.tfx = c.tex0.tfx;
            s.test = static_cast<uint32_t>(c.test);
            s.alpha = static_cast<uint32_t>(c.alpha & 0xFFu);
            s.alphaFix = static_cast<uint32_t>((c.alpha >> 32) & 0xFFu);
            s.fbmsk = c.frame.fbmsk;
            s.frameBase = p.frameBase;
            s.frameStep = p.frameStep;
            s.frameTable = m_tableOffsets.target(c.frame.psm);
            s.depthBase = p.depthBase;
            s.depthStep = p.depthStep;
            s.depthTable = m_tableOffsets.target(c.zbuf.psm);
            s.fogColor = state.fogR | (uint32_t(state.fogG) << 8) | (uint32_t(state.fogB) << 16);
            s.texa = state.texa.ta0 | (uint32_t(state.texa.ta1) << 8);
            s.dimx0 = static_cast<uint32_t>(state.dimx);
            s.dimx1 = static_cast<uint32_t>(state.dimx >> 32);
            if (p.dither)
            {
                int sum = 0;
                for (int i = 0; i < 16; ++i)
                    sum += SrGsFast::ditherAt(state.dimx, i & 3, i >> 2);
                s.truncation = static_cast<uint32_t>(std::max(static_cast<int>(std::lround(3.5 - sum / 16.0)), 0));
            }
            s.scissorX0 = c.scissor.x0;
            s.scissorX1 = c.scissor.x1;
            s.scissorY0 = c.scissor.y0;
            s.scissorY1 = c.scissor.y1;
            if (state.prim.tme)
            {
                s.texTable = m_tableOffsets.texture(c.tex0.psm);
                s.shiftX = p.tex.shiftX;
                s.shiftY = p.tex.shiftY;
                s.bitsLog2 = p.tex.bitsLog2;
                s.bitOffset = p.tex.bitOffset;
                s.valueMask = p.tex.valueMask;
                s.mipLevels = static_cast<uint32_t>(p.mip.levels);
                s.texSize[0] = static_cast<float>(state.textureWidth);
                s.texSize[1] = static_cast<float>(state.textureHeight);
                for (int i = 0; i < 6; ++i)
                    // More samples per pixel deserve sharper levels, as if the picture were that much larger.
                    s.limit[i] = p.mip.limit[i + 1] * ((c.tex1 & 1u) ? 1.0f : std::exp2(-std::log2(static_cast<float>(m_scale)) / static_cast<float>(1u << ((c.tex1 >> 19) & 3u))));
                for (int i = 0; i <= p.mip.levels; ++i)
                {
                    const SrGsFast::Setup::Level &l = p.level[i];
                    s.level[i] = {l.texBase, l.texPageStride, {l.andU, l.orU, l.loU, l.hiU}, {l.andV, l.orV, l.loV, l.hiV}};
                }
                if (palette && p.texKind == 0)
                {
                    uint32_t &at = m_paletteAt[static_cast<size_t>(paletteIndex)];
                    if (at == UINT32_MAX)
                    {
                        at = m_slot->palettes++;
                        std::memcpy(m_slot->ring.mapped + kPalettesAt + at * 1024u, palette->data(), 1024u);
                    }
                    s.clut = at * 256u;
                }
            }
            m_state = m_slot->states++;
            std::memcpy(m_slot->ring.mapped + kStatesAt + m_state * sizeof(StateRec), &s, sizeof(s));
            m_clip[0] = std::min<int32_t>(m_clip[0], c.scissor.x0);
            m_clip[1] = std::min<int32_t>(m_clip[1], c.scissor.y0);
            m_clip[2] = std::max<int32_t>(m_clip[2], std::min<int32_t>(c.scissor.x1, 2047));
            m_clip[3] = std::max<int32_t>(m_clip[3], std::min<int32_t>(c.scissor.y1, 2047));
            // An "always" depth write can lower the depth, which rules out testing before the interlock.
            if (!c.zbuf.zmask && ((c.test >> 17) & 3u) == 1u)
                m_earlyDepth = false;
        }

        void push(const PrimRecPacked &p) { std::memcpy(m_slot->ring.mapped + kPrimsAt + m_slot->prims++ * sizeof(p), &p, sizeof(p)); }
        static uint32_t rgba(const GSVertex &v) { return v.r | (uint32_t(v.g) << 8) | (uint32_t(v.b) << 16) | (uint32_t(v.a) << 24); }

        void addPrimitive(const GSPrimitiveBatch &b)
        {
            const GSDrawState &state = b.state;
            const GSContext &c = state.context;
            const GSVertex &v0 = b.vertices[0], &v1 = b.vertices[1], &v2 = b.vertices[2];
            const float ofx = static_cast<float>(c.xyoffset.ofx) / 16.0f, ofy = static_cast<float>(c.xyoffset.ofy) / 16.0f;
            PrimRecPacked p{};
            switch (state.prim.type)
            {
            case GS_PRIM_TRIANGLE:
            case GS_PRIM_TRISTRIP:
            case GS_PRIM_TRIFAN:
            {
                const SrGsFast::TriangleEdges edges(b.vertices.data(), state);
                if (!edges.any || edges.maxX < c.scissor.x0 || edges.minX > c.scissor.x1 || edges.maxY < c.scissor.y0 || edges.minY > c.scissor.y1)
                {
                    if (m_scale == 1 || edges.maxX + 1 < c.scissor.x0 || edges.minX - 1 > c.scissor.x1 || edges.maxY + 1 < c.scissor.y0 || edges.minY - 1 > c.scissor.y1)
                        return;
                }
                const float fx0 = v0.x - ofx, fy0 = v0.y - ofy, fx1 = v1.x - ofx, fy1 = v1.y - ofy, fx2 = v2.x - ofx, fy2 = v2.y - ofy;
                const float denom = (fy1 - fy2) * (fx0 - fx2) + (fx2 - fx1) * (fy0 - fy2);
                if (denom == 0.0f)
                    return;
                p.state = m_state;
                const float pos[6] = {fx0, fy0, fx1, fy1, fx2, fy2};
                std::memcpy(p.pos, pos, sizeof(pos));
                p.a0 = fy1 - fy2;
                p.b0 = fx2 - fx1;
                p.a1 = fy2 - fy0;
                p.b1 = fx0 - fx2;
                p.wind = denom < 0.0f ? -1.0f : 1.0f;
                p.inv = 1.0f / std::fabs(denom);
                for (int i = 0; i < 3; ++i)
                {
                    const GSVertex &v = b.vertices[static_cast<size_t>(i)];
                    p.rgba[i] = rgba(v);
                    p.fog |= uint32_t(v.fog) << (8 * i);
                    p.z[i] = v.z;
                    p.stq[i * 3] = state.prim.fst ? static_cast<float>(v.u) : v.s;
                    p.stq[i * 3 + 1] = state.prim.fst ? static_cast<float>(v.v) : v.t;
                    p.stq[i * 3 + 2] = v.q;
                }
                push(p);
                break;
            }
            case GS_PRIM_SPRITE:
            {
                int x0 = SrGsFast::raw16(v0.x, c.xyoffset.ofx), x1 = SrGsFast::raw16(v1.x, c.xyoffset.ofx);
                int y0 = SrGsFast::raw16(v0.y, c.xyoffset.ofy), y1 = SrGsFast::raw16(v1.y, c.xyoffset.ofy);
                const bool flipX = x0 > x1, flipY = y0 > y1;
                if (flipX)
                    std::swap(x0, x1);
                if (flipY)
                    std::swap(y0, y1);
                if (x0 == x1 || y0 == y1)
                    return;
                p.state = m_state | kSprite;
                p.pos[0] = static_cast<float>(x0) / 16.0f;
                p.pos[1] = static_cast<float>(y0) / 16.0f;
                p.pos[2] = static_cast<float>(x1) / 16.0f;
                p.pos[3] = static_cast<float>(y1) / 16.0f;
                p.rgba[0] = rgba(v1);
                p.fog = v1.fog;
                p.z[0] = v1.z;
                if (state.prim.tme)
                {
                    float s0, t0, s1, t1;
                    if (state.prim.fst)
                    {
                        s0 = static_cast<float>(v0.u) / 16.0f;
                        t0 = static_cast<float>(v0.v) / 16.0f;
                        s1 = static_cast<float>(v1.u) / 16.0f;
                        t1 = static_cast<float>(v1.v) / 16.0f;
                    }
                    else
                    {
                        auto safe = [](float q) { return std::fabs(q) > 1.0e-8f ? q : 1.0f; };
                        const float q0 = safe(v0.q), q1 = safe(v1.q), w = static_cast<float>(state.textureWidth), h = static_cast<float>(state.textureHeight);
                        s0 = (v0.s / q0) * w;
                        t0 = (v0.t / q0) * h;
                        s1 = (v1.s / q1) * w;
                        t1 = (v1.t / q1) * h;
                    }
                    if (flipX)
                        std::swap(s0, s1);
                    if (flipY)
                        std::swap(t0, t1);
                    const int level = m_setup.mip.level(state.prim.fst ? 1.0f : v1.q);
                    p.stq[0] = s0;
                    p.stq[1] = t0;
                    p.stq[2] = 1.0f / static_cast<float>(1 << level);
                    p.stq[3] = (s1 - s0) / static_cast<float>(x1 - x0);
                    p.stq[4] = (t1 - t0) / static_cast<float>(y1 - y0);
                    p.stq[5] = static_cast<float>(level);
                }
                push(p);
                break;
            }
            case GS_PRIM_LINE:
            case GS_PRIM_LINESTRIP:
                addLine(b);
                break;
            case GS_PRIM_POINT:
                addDot(static_cast<int>(v0.x) - (c.xyoffset.ofx >> 4), static_cast<int>(v0.y) - (c.xyoffset.ofy >> 4), v0.z, rgba(v0), v0.fog, c);
                break;
            default:
                break;
            }
        }
        void addDot(int x, int y, double z, uint32_t color, uint32_t fog, const GSContext &c)
        {
            if (x < c.scissor.x0 || x > c.scissor.x1 || y < c.scissor.y0 || y > c.scissor.y1)
                return;
            PrimRecPacked p{};
            p.state = m_state | kSprite;
            p.pos[0] = static_cast<float>(x);
            p.pos[1] = static_cast<float>(y);
            p.pos[2] = static_cast<float>(x + 1);
            p.pos[3] = static_cast<float>(y + 1);
            p.rgba[0] = color;
            p.fog = fog;
            p.z[0] = z;
            push(p);
        }
        // The same walk as GSCpuBackend::DrawLine, one pixel-sized sprite per step.
        void addLine(const GSPrimitiveBatch &b)
        {
            const GSContext &c = b.state.context;
            const GSVertex &v0 = b.vertices[0], &v1 = b.vertices[1];
            const int ofx = c.xyoffset.ofx >> 4, ofy = c.xyoffset.ofy >> 4;
            int x0 = static_cast<int>(v0.x) - ofx, y0 = static_cast<int>(v0.y) - ofy;
            const int x1 = static_cast<int>(v1.x) - ofx, y1 = static_cast<int>(v1.y) - ofy;
            const int dx = std::abs(x1 - x0), dy = -std::abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1;
            int err = dx + dy;
            const int total = std::max(std::max(dx, -dy), 1);
            for (int step = 0;; ++step)
            {
                const float t = static_cast<float>(step) / static_cast<float>(total);
                auto mix = [&](uint8_t a, uint8_t e) { return static_cast<uint32_t>(std::clamp(static_cast<int>(a + (e - a) * t), 0, 255)); };
                const uint32_t color = b.state.prim.iip ? mix(v0.r, v1.r) | (mix(v0.g, v1.g) << 8) | (mix(v0.b, v1.b) << 16) | (mix(v0.a, v1.a) << 24) : rgba(v1);
                addDot(x0, y0, v0.z + (v1.z - v0.z) * t, color, mix(v0.fog, v1.fog), c);
                if ((x0 == x1 && y0 == y1) || step > 4096)
                    break;
                const int e2 = 2 * err;
                if (e2 >= dy) { err += dy; x0 += sx; }
                if (e2 <= dx) { err += dx; y0 += sy; }
            }
        }

        static constexpr uint32_t kPrimsAt = 0u, kStatesAt = kPrimsAt + kMaxPrims * 128u, kPalettesAt = (kStatesAt + kMaxStates * 440u + 1023u) & ~1023u;
        static constexpr uint32_t kUploadsAt = kPalettesAt + kMaxPalettes * 1024u, kRingBytes = kUploadsAt + kUploadBytes;

        const int m_scale;
        HMODULE m_library = nullptr;
        VkInstance m_instance = VK_NULL_HANDLE;
        VkPhysicalDevice m_physical = VK_NULL_HANDLE;
        VkDevice m_device = VK_NULL_HANDLE;
        VkQueue m_queue = VK_NULL_HANDLE;
        uint32_t m_family = 0;
        VkPhysicalDeviceMemoryProperties m_memory{};
        std::string m_deviceName;
        double m_timestampNs = 1.0;
        std::vector<VkBuffer> m_buffers;
        std::vector<VkDeviceMemory> m_allocations;
        VkSemaphore m_timeline = VK_NULL_HANDLE;
        VkQueryPool m_queries = VK_NULL_HANDLE;
        VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
        VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
        VkPipelineLayout m_layout = VK_NULL_HANDLE;
        VkPipeline m_drawPipeline = VK_NULL_HANDLE, m_expandPipeline = VK_NULL_HANDLE, m_presentPipeline = VK_NULL_HANDLE;
        VkCommandPool m_commandPool = VK_NULL_HANDLE;
        VkDeviceSize m_hiSize = 0;
        Buffer m_vram, m_snapshot, m_hi, m_hiSnapshot, m_readback, m_tables, m_captures[kCaptures], m_pictures[kCaptures];
        uint32_t m_pictureSize[kCaptures][2] = {};
        VkDescriptorSet m_presentSets[kCaptures] = {};
        uint64_t m_captureValue[kCaptures] = {};
        std::vector<uint32_t> m_tableWords;
        SrGsFast::TableOffsets m_tableOffsets{};
        Slot m_slots[kSlots];
        Slot *m_slot = nullptr;
        uint32_t m_slotIndex = 0;
        uint64_t m_value = 0;
        Pages m_gpuPages, m_cpuPages;
        uint8_t m_hiFormat[512] = {}; // 0: only native memory is current; else the layout of its samples, see expand.comp
        std::vector<VkBufferCopy> m_regions;
        std::vector<uint32_t> m_paletteAt;
        SrGsFast::Setup m_setup, m_probe;
        uint32_t m_state = UINT32_MAX, m_runFirst = 0;
        bool m_earlyDepth = true;
        int32_t m_clip[4] = {};
        Stats m_stats;
    };
}

std::unique_ptr<SrGsVulkan> SrGsVulkan::create(int scale, std::string &why)
{
    try
    {
        return std::make_unique<Renderer>(scale);
    }
    catch (const std::exception &e)
    {
        why = e.what();
        return nullptr;
    }
}
