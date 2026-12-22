// Draws GS primitives on the graphics card (Vulkan 1.3 + fragment shader interlock), keeping the console's
// local memory as a buffer on the GPU. Used by GSCpuBackend, which still owns command order, uploads,
// palettes and batching, and falls back to its CPU rasteriser when create() returns null.
// Single threaded (the GS thread), except waitCapture().
#pragma once
#include "runtime/gs/gs_types.h"
#include <array>
#include <bitset>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class SrGsVulkan
{
public:
    using Pages = std::bitset<512>; // 8 KB pages of local memory
    using Palette = std::array<uint32_t, 256>;
    struct Stats
    {
        uint64_t draws = 0, prims = 0, submits = 0, readbacks = 0, uploadPages = 0, snapshots = 0, expandedPages = 0, waits = 0;
        double waitMs = 0.0, gpuMs = 0.0;
    };

    // scale: samples per GS pixel in each direction (1 to 4). Null when the machine cannot run it; why says so.
    static std::unique_ptr<SrGsVulkan> create(int scale, std::string &why);
    virtual ~SrGsVulkan() = default;

    // Whether a primitive's formats are supported; others go through the CPU path.
    virtual bool supports(const GSDrawState &state, const uint32_t *clut) = 0;
    // Draws in order. written: pages the batch can change; feedback: it samples pages it also draws.
    virtual void draw(const std::vector<GSPrimitiveBatch> &prims, const std::vector<Palette> &cluts, const std::vector<int32_t> &clutIndex,
                      const Pages &written, bool feedback, const uint8_t *vram) = 0;

    // The CPU copy of local memory: pages newer on the GPU, and pages changed by the CPU since.
    virtual const Pages &gpuPages() const = 0;
    virtual void cpuWrote(const Pages &pages) = 0;
    // Brings every page the GPU changed back into vram.
    virtual void readback(uint8_t *vram) = 0;

    virtual void submit(const uint8_t *vram) = 0; // starts what was recorded
    virtual void finish(const uint8_t *vram) = 0; // and waits for it

    // Copies local memory as of now for presentation; avoid is a capture still being read (-1: none).
    // Above native resolution, shown (when its psm is a colour format) is also converted to RGBA8 rows of
    // width * scale() pixels, returned by waitPicture().
    struct Shown
    {
        uint32_t fbp = 0, fbw = 0, psm = 0, x = 0, y = 0, width = 0, height = 0; // fbp in pages
    };
    virtual int capture(const uint8_t *vram, const Shown &shown, int avoidA, int avoidB) = 0;
    virtual const uint8_t *waitCapture(int index) = 0;
    virtual const uint8_t *waitPicture(int index, uint32_t &width, uint32_t &height) = 0; // null: none

    virtual int scale() const = 0;
    virtual const std::string &deviceName() const = 0;
    virtual Stats takeStats() = 0;
};
