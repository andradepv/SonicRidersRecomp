// Plays a PCSX2 GS dump (.gs, decompressed) through our GS and compares local memory with PCSX2's.
//   gs_dump FRAME.gs [AFTER.gs] [-out PREFIX] [-rect FBP PSM W H] [-trace X Y] [-patch PRIM FBP PAGES]
// AFTER.gs is a dump taken while PCSX2 plays FRAME.gs: its initial state is the memory PCSX2 ended with.
// The dump may have been taken at any vblank of the loop, so eight passes are compared at each vblank and the closest kept.
// -out writes PREFIX_ours.raw and PREFIX_pcsx2.raw: the -rect buffer in linear order, 16 or 32 bits a pixel.
// -trace prints every primitive that changes pixel X,Y of its own colour target.
// -patch copies pages from AFTER.gs just before primitive PRIM, to tell an inherited difference from a new one.
// Dumps hold game data: never commit them.
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/ps2_gs_memory.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace
{
    constexpr size_t kState = 509u, kVramAt = 425u; // state version 9: registers, vertex and transfer before memory
    struct Dump
    {
        std::vector<uint8_t> data;
        const uint8_t *state = nullptr;
        size_t packets = 0;
        const uint8_t *vram() const { return state + kVramAt; }
        bool open(const char *name)
        {
            std::FILE *f = std::fopen(name, "rb");
            if (!f) { std::printf("cannot open %s\n", name); return false; }
            _fseeki64(f, 0, SEEK_END);
            data.resize(static_cast<size_t>(_ftelli64(f)));
            _fseeki64(f, 0, SEEK_SET);
            const size_t got = std::fread(data.data(), 1, data.size(), f);
            std::fclose(f);
            uint32_t h[4] = {};
            if (got != data.size() || got < 64u) return false;
            std::memcpy(h, data.data(), sizeof(h));
            if (h[0] != 0xFFFFFFFFu || h[2] != 9u || h[3] != GSMem::MEMORY_SIZE + kState)
            {
                std::printf("%s: unsupported dump (state version %u, size %u)\n", name, h[2], h[3]);
                return false;
            }
            state = data.data() + 8u + h[1];
            packets = 8u + h[1] + h[3] + 8192u;
            return packets <= data.size();
        }
    };

    class Tracer final : public GSRasterBackend
    {
        GSCpuBackend real;

    public:
        // SR_GS_GPU=SCALE draws on the graphics card.
        void Initialize(uint8_t *v, uint32_t n) override
        {
            real.Initialize(v, n);
            const char *gpu = std::getenv("SR_GS_GPU");
            std::string why;
            if (gpu && gpu[0] != '0' && !real.UseGpu(std::atoi(gpu), why)) std::printf("no GPU: %s\n", why.c_str());
        }
        void Reset() override { real.Reset(); }
        void LoadClut(const GSTex0Reg &a, const GSTexClutReg &b) override { real.LoadClut(a, b); }
        void BeginTransfer(const GSTransferCommand &c) override { real.BeginTransfer(c); }
        void UploadImage(const uint8_t *d, uint32_t n) override { real.UploadImage(d, n); }
        void Flush() override { real.Flush(); std::vector<uint8_t> all; real.SnapshotVram(all); /* brings memory back from the card */ }
        void picture(const std::string &name, uint32_t fbp, uint32_t psm, uint32_t w, uint32_t h)
        {
            std::vector<uint8_t> rgba;
            GSFrameReg frame{};
            frame.fbp = fbp;
            frame.fbw = (w + 63u) / 64u;
            frame.psm = static_cast<uint8_t>(psm);
            if (!real.GpuPicture(frame, w, h, rgba)) return;
            if (std::FILE *f = std::fopen(name.c_str(), "wb")) { std::fwrite(rgba.data(), 1, rgba.size(), f); std::fclose(f); }
            std::printf("picture %ux%u\n", w, h);
        }
        void TextureFlush() override { real.TextureFlush(); }
        void Sync(GSSyncReason r) override { real.Sync(r); }
        PresentationFrame Present(const GSPresentationRequest &r) override { return real.Present(r); }
        bool ClearFramebuffer(const GSContext &c, uint32_t rgba) override { return real.ClearFramebuffer(c, rgba); }
        uint32_t ConsumeLocalToHostBytes(uint8_t *d, uint32_t n) override { return real.ConsumeLocalToHostBytes(d, n); }
        uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t px, uint32_t py) const override { return real.ReadVram(psm, base, bw, px, py); }
        void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t px, uint32_t py, uint32_t v) override { real.WriteVram(psm, base, bw, px, py, v); }
        void SnapshotVram(std::vector<uint8_t> &o) const override { real.SnapshotVram(o); }
        GSTransferSnapshot GetTransferSnapshot() const override { return real.GetTransferSnapshot(); }

        int x = -1, y = -1;
        uint8_t *memory = nullptr;
        const uint8_t *patch = nullptr;
        uint64_t patchAt = 0, patchPage = 0, patchPages = 0;
        void Submit(const GSPrimitiveBatch &b) override
        {
            ++count;
            if (count == patchAt && patch)
            {
                Flush();
                std::memcpy(memory + patchPage * 8192u, patch + patchPage * 8192u, patchPages * 8192u);
                TextureFlush();
            }
            const auto offset = x >= 0 ? GSMem::TargetPixelOffset(b.state.context.frame.psm) : nullptr;
            if (!offset) { real.Submit(b); return; }
            Flush();
            const auto &c = b.state.context;
            const auto &p = b.state.prim;
            const uint32_t at = offset(c.frame.fbp * 32u, std::max<uint32_t>(c.frame.fbw, 1u), x, y);
            uint32_t before = 0, after = 0;
            const size_t n = (c.frame.psm & 2u) ? 2 : 4;
            std::memcpy(&before, memory + at, n);
            real.Submit(b);
            Flush();
            std::memcpy(&after, memory + at, n);
            if (after == before) return;
            auto rgb = [&](uint32_t v) { if (n == 2) std::printf("%u,%u,%u,%u", v & 31u, v >> 5 & 31u, v >> 10 & 31u, v >> 15); else std::printf("%08x", v); };
            std::printf("#%llu ", static_cast<unsigned long long>(count));
            rgb(before); std::printf(" -> "); rgb(after);
            std::printf(" prim=%d fbp=%u abe=%d fge=%d iip=%d fst=%d", int(p.type), c.frame.fbp, int(p.abe), int(p.fge), int(p.iip), int(p.fst));
            if (p.abe) std::printf(" alpha=%llx", static_cast<unsigned long long>(c.alpha));
            std::printf(" test=%llx fbmsk=%x", static_cast<unsigned long long>(c.test), c.frame.fbmsk);
            if (p.tme) std::printf(" tex=%u/%u/%u %dx%d tfx=%u tcc=%u tex1=%llx clamp=%llx", c.tex0.tbp0, c.tex0.tbw, c.tex0.psm, b.state.textureWidth, b.state.textureHeight, c.tex0.tfx, c.tex0.tcc, static_cast<unsigned long long>(c.tex1), static_cast<unsigned long long>(c.clamp));
            for (int i = 0; i < (p.type == GS_PRIM_SPRITE ? 2 : 3); ++i)
            {
                const GSVertex &v = b.vertices[i];
                std::printf(" [%.4f,%.4f rgba=%u,%u,%u,%u fog=%u", v.x - c.xyoffset.ofx / 16.0, v.y - c.xyoffset.ofy / 16.0, v.r, v.g, v.b, v.a, v.fog);
                if (p.tme && p.fst) std::printf(" uv=%.4f,%.4f", v.u / 16.0, v.v / 16.0);
                else if (p.tme) std::printf(" st=%.6g,%.6g q=%.6g", v.s, v.t, v.q);
                std::printf("]");
            }
            std::printf("\n");
        }
        uint64_t count = 0;
    };

    void loadRegisters(GS &gs, const uint8_t *state)
    {
        size_t at = 4u;
        auto reg = [&](int addr) { uint64_t v; std::memcpy(&v, state + at, 8); at += 8u; if (addr >= 0) gs.writeRegister(static_cast<uint8_t>(addr), v); };
        for (int a : {0x00, 0x1A, 0x1C, 0x22, 0x3B, 0x3D, 0x44, 0x45, 0x46, 0x49, 0x50, -1, 0x51, 0x52, -1}) reg(a);
        for (int c = 0; c < 2; ++c)
            for (int a : {0x18, 0x06, 0x14, 0x08, 0x34, 0x36, 0x40, 0x42, 0x47, 0x4A, 0x4C, 0x4E}) reg(a + c);
    }

    void writeRaw(const std::string &name, const uint8_t *vram, uint32_t fbp, uint32_t psm, int w, int h)
    {
        const auto offset = GSMem::TargetPixelOffset(psm);
        std::FILE *f = std::fopen(name.c_str(), "wb");
        if (!f || !offset) return;
        const size_t n = (psm & 2u) ? 2 : 4;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                std::fwrite(vram + offset(fbp * 32u, static_cast<uint32_t>(w + 63) / 64u, x, y), 1, n, f);
        std::fclose(f);
    }
}

int main(int argc, char **argv)
{
    std::vector<const char *> files;
    std::string out;
    int rect[4] = {0, 2, 640, 448}, traceX = -1, traceY = -1, patch[3] = {};
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "-out" && i + 1 < argc) out = argv[++i];
        else if (a == "-rect" && i + 4 < argc) for (int &v : rect) v = std::atoi(argv[++i]);
        else if (a == "-trace" && i + 2 < argc) { traceX = std::atoi(argv[++i]); traceY = std::atoi(argv[++i]); }
        else if (a == "-patch" && i + 3 < argc) for (int &v : patch) v = std::atoi(argv[++i]);
        else files.push_back(argv[i]);
    }
    Dump in, after;
    if (files.empty() || !in.open(files[0]) || (files.size() > 1 && !after.open(files[1]))) return 1;
    GSMem::InitLookupTables();
    std::vector<uint8_t> vram(in.vram(), in.vram() + GSMem::MEMORY_SIZE), best;
    GS gs;
    auto owned = std::make_unique<Tracer>();
    Tracer *backend = owned.get();
    gs.init(vram.data(), static_cast<uint32_t>(vram.size()));
    gs.setRasterBackend(std::move(owned));
    backend->memory = vram.data();
    backend->x = traceX;
    backend->y = traceY;
    backend->patch = after.state ? after.vram() : nullptr;
    backend->patchAt = patch[0];
    backend->patchPage = patch[1];
    backend->patchPages = patch[2];
    loadRegisters(gs, in.state);

    // PCSX2 may split a packet between records, so path data is joined up to each vblank.
    std::vector<uint8_t> gif;
    size_t bestDiff = SIZE_MAX;
    int vblank = 0, bestAt = -1;
    // PCSX2 plays the dump in a loop without reloading memory, so each pass starts from the end of the one before;
    // motion blur remembers many frames, and eight passes are enough for it to settle.
    const int passes = after.state ? 8 : 1;
    for (int pass = 0; pass < passes; ++pass)
    for (size_t p = in.packets; p < in.data.size();)
    {
        const uint8_t tag = in.data[p++];
        if (tag == 0u)
        {
            uint32_t n;
            std::memcpy(&n, in.data.data() + p + 1u, 4);
            gif.insert(gif.end(), in.data.data() + p + 5u, in.data.data() + p + 5u + n);
            p += 5u + n;
        }
        else if (tag == 1u)
        {
            ++p;
            gs.processGIFPacket(gif.data(), static_cast<uint32_t>(gif.size()));
            gif.clear();
            backend->Flush();
            ++vblank;
            if (after.state)
            {
                size_t diff = 0;
                for (size_t i = 0; i < vram.size(); i += 2) diff += std::memcmp(vram.data() + i, after.vram() + i, 2) != 0;
                std::printf("vblank %d: %zu of %zu halfwords differ\n", vblank, diff, vram.size() / 2);
                if (diff < bestDiff) { bestDiff = diff; bestAt = vblank; best = vram; }
            }
            else best = vram;
        }
        else if (tag == 2u) p += 4u;
        else if (tag == 3u) p += 8192u;
        else { std::printf("bad record %u\n", tag); return 1; }
    }
    std::printf("%s: %llu primitives", files[0], static_cast<unsigned long long>(backend->count));
    if (after.state) std::printf(", closest at vblank %d with %zu differences", bestAt, bestDiff);
    std::printf("\n");
    if (!out.empty())
    {
        backend->picture(out + "_hi.raw", rect[0], rect[1], rect[2], rect[3]); // with SR_GS_GPU above 1
        writeRaw(out + "_last.raw", vram.data(), rect[0], rect[1], rect[2], rect[3]);
        writeRaw(out + "_ours.raw", best.data(), rect[0], rect[1], rect[2], rect[3]);
        if (after.state) writeRaw(out + "_pcsx2.raw", after.vram(), rect[0], rect[1], rect[2], rect[3]);
    }
    return 0;
}
