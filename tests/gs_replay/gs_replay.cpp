// Replays GS command streams recorded with SR_GS_RECORD through the CPU rasteriser.
//   gs_replay FILE.gsr... [-r repeats] [-hash out.txt] [-dump FRAME vram.bin] [-list FRAME] [-trace FRAME X Y]
//   -gpu SCALE draws on the graphics card; -cmp also draws on the CPU and compares every vblank.
//   -trace prints every primitive that changes pixel X,Y of its own colour target.
// Prints wall and CPU time per vblank and a VRAM hash per vblank, so a faster rasteriser can be checked
// bit for bit against the reference one (SR_GS_FAST=0).
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/ps2_gs_memory.h"
#include "sr_gs_stream.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace
{
    double cpuSeconds()
    {
        FILETIME c, e, k, u;
        GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
        auto v = [](FILETIME f) { return ((uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime) * 1e-7; };
        return v(k) + v(u);
    }
    uint64_t hashVram(const std::vector<uint8_t> &v)
    {
        uint64_t h = 1469598103934665603ull;
        for (size_t i = 0; i + 8 <= v.size(); i += 8)
        {
            uint64_t w;
            std::memcpy(&w, v.data() + i, 8);
            h = (h ^ w) * 1099511628211ull;
            h ^= h >> 29;
        }
        return h;
    }
}

// One line per sprite, and per run of triangles with the same target and texture.
static void list(const GSPrimitiveBatch &b, bool always = false)
{
    const auto &c = b.state.context;
    const auto &p = b.state.prim;
    static uint32_t run = 0, key = 0;
    const uint32_t k = c.frame.fbp * 65537u ^ c.tex0.tbp0 * 31u ^ static_cast<uint32_t>(p.type);
    const bool sprite = p.type == GS_PRIM_SPRITE;
    if (!sprite && !always && k == key) { ++run; return; }
    if (run) std::printf("   ... +%u\n", run);
    run = 0;
    key = sprite ? 0u : k;
    const GSVertex &a = b.vertices[0], &z = b.vertices[1];
    std::printf("%s fbp=%u psm=%u fbmsk=%08x sc=%d..%d,%d..%d ofs=%.4f,%.4f (%.4f,%.4f)-(%.4f,%.4f) rgba=%u,%u,%u,%u", sprite ? "SPR" : "TRI", c.frame.fbp, c.frame.psm, c.frame.fbmsk,
                int(c.scissor.x0), int(c.scissor.x1), int(c.scissor.y0), int(c.scissor.y1), c.xyoffset.ofx / 16.0, c.xyoffset.ofy / 16.0, a.x, a.y, z.x, z.y, z.r, z.g, z.b, z.a);
    if (p.tme) std::printf(" tex tbp=%u tbw=%u psm=%u %dx%d tfx=%u lin=%d clamp=%llx fst=%d uv=(%.4f,%.4f)-(%.4f,%.4f) st=(%.5f,%.5f)-(%.5f,%.5f)", c.tex0.tbp0, c.tex0.tbw, c.tex0.psm, b.state.textureWidth, b.state.textureHeight,
                           c.tex0.tfx, int(b.state.linearFilter), static_cast<unsigned long long>(c.clamp), int(p.fst), a.u / 16.0, a.v / 16.0, z.u / 16.0, z.v / 16.0, a.s, a.t, z.s, z.t);
    if (p.abe) std::printf(" alpha=%llx", static_cast<unsigned long long>(c.alpha));
    std::printf(" tex1=%llx mip=%llx,%llx q=%g dthe=%llx dimx=%llx colclamp? test=%llx\n", static_cast<unsigned long long>(c.tex1), static_cast<unsigned long long>(c.miptbp1),
                static_cast<unsigned long long>(c.miptbp2), a.q, static_cast<unsigned long long>(b.state.dthe), static_cast<unsigned long long>(b.state.dimx), static_cast<unsigned long long>(c.test));
}

// Compares two copies of local memory as 16-bit pixels.
struct Difference { uint64_t pixels = 0, differing = 0, beyond = 0; int worst = 0; };
static void compare(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b, Difference &d, int frame, bool verbose)
{
    uint32_t pages = 0, frameDiff = 0;
    for (size_t p = 0; p < a.size(); p += 8192)
    {
        if (std::memcmp(a.data() + p, b.data() + p, 8192) == 0) continue;
        ++pages;
        uint32_t here = 0; int worst = 0;
        for (size_t i = p; i < p + 8192; i += 2)
        {
            uint16_t x, y;
            std::memcpy(&x, a.data() + i, 2);
            std::memcpy(&y, b.data() + i, 2);
            if (x == y) continue;
            int m = 0;
            for (int s = 0; s < 15; s += 5) m = std::max(m, std::abs(int(x >> s & 31) - int(y >> s & 31)));
            ++here;
            worst = std::max(worst, m);
            if (m > 1) ++d.beyond;
        }
        d.differing += here;
        frameDiff += here;
        d.worst = std::max(d.worst, worst);
        if (verbose) std::printf("  vblank %d page %zu: %u pixels differ, worst %d\n", frame, p / 8192, here, worst);
    }
    d.pixels += a.size() / 2;
    if (verbose && pages) std::printf("vblank %d: %u pixels in %u pages\n", frame, frameDiff, pages);
}

int main(int argc, char **argv)
{
    std::vector<std::string> files;
    std::string hashOut, dumpOut;
    int repeats = 1, dumpFrame = -1, listFrame = -1, traceFrame = -1, traceX = 0, traceY = 0, gpuScale = 0;
    bool cmp = false, verbose = false, traceDepth = false;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "-r") repeats = std::atoi(argv[++i]);
        else if (a == "-list") listFrame = std::atoi(argv[++i]);
        else if (a == "-trace") { traceFrame = std::atoi(argv[++i]); traceX = std::atoi(argv[++i]); traceY = std::atoi(argv[++i]); }
        else if (a == "-gpu") gpuScale = std::atoi(argv[++i]);
        else if (a == "-cmp") cmp = true;
        else if (a == "-v") verbose = true;
        else if (a == "-tracez") traceDepth = true; // with -trace: depth instead of colour
        else if (a == "-find") // PSM BASEPAGE PAGE INDEX: which x,y is this 16-bit pixel (640 wide)
        {
            const uint32_t psm = std::atoi(argv[i + 1]), base = std::atoi(argv[i + 2]), at = (std::atoi(argv[i + 3]) * 4096u + std::atoi(argv[i + 4])) * 2u;
            GSMem::InitLookupTables();
            for (uint32_t y = 0; y < 448; ++y) for (uint32_t x = 0; x < 640; ++x) if (GSMem::TargetPixelOffset(psm)(base * 32u, 10u, x, y) == at) std::printf("x=%u y=%u\n", x, y);
            return 0;
        }
        else if (a == "-hash") hashOut = argv[++i];
        else if (a == "-dump") { dumpFrame = std::atoi(argv[++i]); dumpOut = argv[++i]; }
        else files.push_back(a);
    }
    GSMem::InitLookupTables();
    std::FILE *hf = hashOut.empty() ? nullptr : std::fopen(hashOut.c_str(), "w");
    for (const std::string &name : files)
    {
        std::FILE *f = std::fopen(name.c_str(), "rb");
        if (!f) { std::printf("cannot open %s\n", name.c_str()); return 1; }
        std::vector<uint8_t> data;
        _fseeki64(f, 0, SEEK_END);
        data.resize(static_cast<size_t>(_ftelli64(f)));
        _fseeki64(f, 0, SEEK_SET);
        std::fread(data.data(), 1, data.size(), f);
        std::fclose(f);
        uint32_t magic = 0;
        std::memcpy(&magic, data.data(), 4);
        if (magic != SrGsStream::kMagic) { std::printf("bad file %s\n", name.c_str()); return 1; }
        double wall = 0.0, cpu = 0.0;
        int frames = 0;
        uint64_t prims = 0;
        uint64_t last = 0;
        Difference diff;
        for (int pass = 0; pass < repeats; ++pass)
        {
            std::vector<uint8_t> vram(data.begin() + 4, data.begin() + 4 + GSMem::MEMORY_SIZE);
            auto gs = std::make_unique<GSCpuBackend>();
            gs->Initialize(vram.data(), static_cast<uint32_t>(vram.size()));
            if (gpuScale > 0)
            {
                std::string why;
                const bool ok = gs->UseGpu(gpuScale, why);
                if (pass == 0) std::printf("%s: %s\n", ok ? "GPU" : "no GPU", why.c_str());
                if (!ok) return 1;
            }
            std::vector<uint8_t> refVram(cmp ? vram.size() : 0);
            std::unique_ptr<GSCpuBackend> ref;
            if (cmp && pass == 0)
            {
                refVram.assign(data.begin() + 4, data.begin() + 4 + GSMem::MEMORY_SIZE);
                ref = std::make_unique<GSCpuBackend>();
                ref->Initialize(refVram.data(), static_cast<uint32_t>(refVram.size()));
            }
            std::vector<uint8_t> now, refNow;
            size_t pos = 4 + GSMem::MEMORY_SIZE;
            auto get = [&](void *out, size_t n) { std::memcpy(out, data.data() + pos, n); pos += n; };
            auto t = std::chrono::steady_clock::now();
            double c = cpuSeconds();
            int frame = 0;
            while (pos < data.size())
            {
                const uint8_t tag = data[pos++];
                switch (tag)
                {
                case SrGsStream::kSubmit: { SrGsStream::Submit s; get(&s, sizeof(s)); if (frame == listFrame && pass == 0) list(s.batch);
                    const auto &fr = s.batch.state.context.frame;
                    const auto &zb = s.batch.state.context.zbuf;
                    const auto offset = frame == traceFrame && pass == 0 ? GSMem::TargetPixelOffset(traceDepth ? zb.psm : fr.psm) : nullptr;
                    uint32_t before = 0, after = 0, at = 0;
                    if (offset)
                    {
                        gs->Flush();
                        at = offset((traceDepth ? zb.zbp : fr.fbp) * 32u, std::max<uint32_t>(fr.fbw, 1u), traceX, traceY);
                        std::memcpy(&before, vram.data() + at, (fr.psm & 2u) ? 2 : 4);
                    }
                    gs->Submit(s.batch); ++prims; if (ref) ref->Submit(s.batch);
                    if (offset)
                    {
                        gs->Flush();
                        std::memcpy(&after, vram.data() + at, (fr.psm & 2u) ? 2 : 4);
                        if (after != before)
                        {
                            std::printf("%u,%u,%u -> %u,%u,%u abe=%d fge=%d | ", before & 31u, before >> 5 & 31u, before >> 10 & 31u, after & 31u, after >> 5 & 31u, after >> 10 & 31u, int(s.batch.state.prim.abe), int(s.batch.state.prim.fge));
                            list(s.batch, true);
                            if (traceDepth)
                            {
                                for (int k = 0; k < 3; ++k) std::printf("    v%d x=%.4f y=%.4f z=%.10g\n", k, s.batch.vertices[k].x - s.batch.state.context.xyoffset.ofx / 16.0, s.batch.vertices[k].y - s.batch.state.context.xyoffset.ofy / 16.0, s.batch.vertices[k].z);
                                std::printf("    depth %u -> %u\n", before, after);
                            }
                        }
                    }
                    break; }
                case SrGsStream::kClut: { SrGsStream::Clut s; get(&s, sizeof(s)); gs->LoadClut(s.tex0, s.texclut); if (ref) ref->LoadClut(s.tex0, s.texclut); break; }
                case SrGsStream::kTransfer: { GSTransferCommand s; get(&s, sizeof(s)); gs->BeginTransfer(s); if (ref) ref->BeginTransfer(s); break; }
                case SrGsStream::kUpload: { uint32_t n; get(&n, 4); gs->UploadImage(data.data() + pos, n); if (ref) ref->UploadImage(data.data() + pos, n); pos += n; break; }
                case SrGsStream::kTexFlush: gs->TextureFlush(); if (ref) ref->TextureFlush(); break;
                case SrGsStream::kClear: { SrGsStream::Clear s; get(&s, sizeof(s)); (void)gs->ClearFramebuffer(s.context, s.rgba); if (ref) (void)ref->ClearFramebuffer(s.context, s.rgba); break; }
                case SrGsStream::kWrite: { uint32_t a[6]; get(a, sizeof(a)); gs->WriteVram(a[0], a[1], a[2], a[3], a[4], a[5]); if (ref) ref->WriteVram(a[0], a[1], a[2], a[3], a[4], a[5]); break; }
                case SrGsStream::kFrame:
                {
                    gs->FinishDrawing();
                    wall += std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
                    cpu += cpuSeconds() - c;
                    ++frames;
                    if (pass == 0)
                    {
                        gs->SnapshotVram(now);
                        last = hashVram(now);
                        if (ref)
                        {
                            ref->SnapshotVram(refNow);
                            compare(now, refNow, diff, frame, verbose);
                        }
                        if (hf) std::fprintf(hf, "%s %d %016llx\n", name.c_str(), frame, static_cast<unsigned long long>(last));
                        if (frame == dumpFrame)
                            if (std::FILE *d = std::fopen(dumpOut.c_str(), "wb")) { std::fwrite(now.data(), 1, now.size(), d); std::fclose(d); }
                    }
                    ++frame;
                    t = std::chrono::steady_clock::now();
                    c = cpuSeconds();
                    break;
                }
                default: std::printf("bad tag %u at %zu\n", tag, pos - 1); return 1;
                }
            }
            gs->Flush();
            if (gpuScale > 0 && pass == repeats - 1) std::printf("  %s\n", gs->GpuReport(frame).c_str());
        }
        std::printf("%s: %d vblanks, %.0f prims/vb, wall %.2f ms/vb, cpu %.2f ms/vb, hash %016llx\n", name.c_str(), frames, double(prims) / frames,
                    wall / frames * 1e3, cpu / frames * 1e3, static_cast<unsigned long long>(last));
        if (cmp) std::printf("  against the CPU: %.4f%% identical, %llu of %llu differ, %llu by more than 1 level, worst %d of 31\n", 100.0 * double(diff.pixels - diff.differing) / double(diff.pixels),
                             static_cast<unsigned long long>(diff.differing), static_cast<unsigned long long>(diff.pixels), static_cast<unsigned long long>(diff.beyond), diff.worst);
    }
    if (hf) std::fclose(hf);
    return 0;
}
