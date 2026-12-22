// GS command dump for rendering bring-up (no window interaction needed).
//   SR_GS_DUMP_TRIGGER=file  -> captures each time that file is created (tools/menu_probe.py step gsd).
//   SR_GS_DUMP_AT="45,60.5"  -> around each listed time (seconds after start) logs ~0.5 s of
//   GS draws/transfers/CLUT loads to build/gsdump_<seconds>.txt (dir: SR_GS_DUMP_DIR).
//
// The runtime's GS debug history API is never fed, so this wraps the raster backend
// instead: GS::setRasterBackend supports hot replacement (VRAM is handed over through
// the GS-owned local memory), and the decorator forwards every call to a regular
// GSCpuBackend configured like PS2Runtime::run() does. Only enabled by the env var.

#include "core/log.h"
#include "ps2_runtime.h"
#include "runtime/ps2_memory.h"
#include "runtime/gs/gs_backend.h"
#include "runtime/gs/gs_cpu_backend.h"
#include "runtime/gs/gs_frontend.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace
{
    uint8_t *g_rdram = nullptr;

    class LoggingBackend final : public GSRasterBackend
    {
    public:
        explicit LoggingBackend(std::unique_ptr<GSRasterBackend> inner) : m_inner(std::move(inner)) {}

        std::vector<uint8_t> m_vramAtDraw;
        std::atomic<uint64_t> submits{0}, presents{0}, transfers{0};

        void startCapture()
        {
            std::lock_guard lock(m_mutex);
            m_lines.clear();
            m_lastState.clear();
            m_run = 0;
            m_capturing.store(true);
        }

        std::vector<std::string> stopCapture()
        {
            m_capturing.store(false);
            std::lock_guard lock(m_mutex);
            flushRunUnlocked();
            return std::move(m_lines);
        }

        void Initialize(uint8_t *vram, uint32_t vramSize) override { m_inner->Initialize(vram, vramSize); }
        void Reset() override { m_inner->Reset(); }

        void Submit(const GSPrimitiveBatch &b) override
        {
            submits.fetch_add(1, std::memory_order_relaxed);
            if (m_capturing.load(std::memory_order_relaxed))
            {
                // SR_GS_VRAM_TBP=n: VRAM as the first draw that samples texture n sees it
                static const char *want = std::getenv("SR_GS_VRAM_TBP");
                if (want && m_vramAtDraw.empty() && b.state.prim.tme && b.state.context.tex0.tbp0 == std::strtoul(want, nullptr, 10))
                    m_inner->SnapshotVram(m_vramAtDraw);
                logDraw(b);
            }
            m_inner->Submit(b);
        }
        void LoadClut(const GSTex0Reg &tex0, const GSTexClutReg &texclut) override
        {
            if (m_capturing.load(std::memory_order_relaxed))
            {
                char buf[160];
                std::snprintf(buf, sizeof(buf), "CLUT cbp=%u cpsm=%02x csm=%u csa=%u cld=%u (tpsm=%02x)", tex0.cbp, tex0.cpsm,
                              tex0.csm, tex0.csa, tex0.cld, tex0.psm);
                add(buf);
            }
            m_inner->LoadClut(tex0, texclut);
        }
        void BeginTransfer(const GSTransferCommand &c) override
        {
            transfers.fetch_add(1, std::memory_order_relaxed);
            if (m_capturing.load(std::memory_order_relaxed))
            {
                char buf[220];
                std::snprintf(buf, sizeof(buf),
                              "XFER dir=%u sbp=%u sbw=%u spsm=%02x -> dbp=%u dbw=%u dpsm=%02x ss=(%u,%u) ds=(%u,%u) %ux%u",
                              c.direction, c.bitbltbuf.sbp, c.bitbltbuf.sbw, c.bitbltbuf.spsm, c.bitbltbuf.dbp,
                              c.bitbltbuf.dbw, c.bitbltbuf.dpsm, c.trxpos.ssax, c.trxpos.ssay, c.trxpos.dsax, c.trxpos.dsay,
                              c.trxreg.rrw, c.trxreg.rrh);
                add(buf);
            }
            m_inner->BeginTransfer(c);
        }
        void UploadImage(const uint8_t *data, uint32_t sizeBytes) override
        {
            if (m_capturing.load(std::memory_order_relaxed) && g_rdram)
            {
                char buf[120];
                const uintptr_t d = reinterpret_cast<uintptr_t>(data), r = reinterpret_cast<uintptr_t>(g_rdram);
                if (d >= r && d < r + 0x02000000u)
                    std::snprintf(buf, sizeof(buf), "  IMAGE %u bytes from EE 0x%08X", sizeBytes, static_cast<uint32_t>(d - r));
                else
                    std::snprintf(buf, sizeof(buf), "  IMAGE %u bytes from host buffer", sizeBytes);
                add(buf);
            }
            m_inner->UploadImage(data, sizeBytes);
        }
        void Flush() override { m_inner->Flush(); }
        void TextureFlush() override { m_inner->TextureFlush(); }
        void Sync(GSSyncReason reason) override { m_inner->Sync(reason); }
        PresentationFrame Present(const GSPresentationRequest &r) override
        {
            presents.fetch_add(1, std::memory_order_relaxed);
            if (m_capturing.load(std::memory_order_relaxed)) add("---- present ----");
            return m_inner->Present(r);
        }
        bool ClearFramebuffer(const GSContext &c, uint32_t rgba) override { return m_inner->ClearFramebuffer(c, rgba); }
        uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override
        {
            return m_inner->ConsumeLocalToHostBytes(dst, maxBytes);
        }
        uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override
        {
            return m_inner->ReadVram(psm, base, bw, x, y);
        }
        void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override
        {
            m_inner->WriteVram(psm, base, bw, x, y, value);
        }
        void SnapshotVram(std::vector<uint8_t> &out) const override { m_inner->SnapshotVram(out); }
        GSTransferSnapshot GetTransferSnapshot() const override { return m_inner->GetTransferSnapshot(); }

    private:
        void add(const char *line)
        {
            std::lock_guard lock(m_mutex);
            flushRunUnlocked();
            if (m_lines.size() < 20000) m_lines.emplace_back(line);
        }

        void flushRunUnlocked()
        {
            if (m_run == 0) return;
            char buf[200];
            std::snprintf(buf, sizeof(buf), "  x%u prims  bbox x=[%.0f..%.0f] y=[%.0f..%.0f] rgba0=%02x%02x%02x%02x", m_run,
                          m_minX, m_maxX, m_minY, m_maxY, m_c[0], m_c[1], m_c[2], m_c[3]);
            if (m_lines.size() < 20000) m_lines.emplace_back(buf);
            m_run = 0;
        }

        void logDraw(const GSPrimitiveBatch &b)
        {
            const GSDrawState &s = b.state;
            const GSContext &c = s.context;
            char st[420];
            std::snprintf(st, sizeof(st),
                          "DRAW prim=%d tme=%d abe=%d fst=%d ctx=%d fbp=%u fbw=%u fpsm=%02x fbmsk=%08x zbp=%u zpsm=%02x"
                          " | tbp=%u tbw=%u tpsm=%02x %ux%u tcc=%u tfx=%u cbp=%u cpsm=%02x csm=%u csa=%u"
                          " | test=%llx alpha=%llx fba=%llx clamp=%llx tex1=%llx pabe=%d texa=%02x/%d/%02x",
                          static_cast<int>(s.prim.type), s.prim.tme, s.prim.abe, s.prim.fst, s.prim.ctxt, c.frame.fbp,
                          c.frame.fbw, c.frame.psm, c.frame.fbmsk, c.zbuf.zbp, c.zbuf.psm, c.tex0.tbp0, c.tex0.tbw,
                          c.tex0.psm, 1u << c.tex0.tw, 1u << c.tex0.th, c.tex0.tcc, c.tex0.tfx, c.tex0.cbp, c.tex0.cpsm,
                          c.tex0.csm, c.tex0.csa, static_cast<unsigned long long>(c.test),
                          static_cast<unsigned long long>(c.alpha), static_cast<unsigned long long>(c.fba),
                          static_cast<unsigned long long>(c.clamp), static_cast<unsigned long long>(c.tex1), s.pabe,
                          s.texa.ta0, s.texa.aem ? 1 : 0, s.texa.ta1);
            std::lock_guard lock(m_mutex);
            if (m_lastState != st)
            {
                flushRunUnlocked();
                if (m_lines.size() < 20000) m_lines.emplace_back(st);
                m_lastState = st;
            }
            for (uint8_t i = 0; i < b.vertexCount; ++i)
            {
                const GSVertex &v = b.vertices[i];
                if (m_run == 0 && i == 0)
                {
                    m_minX = m_maxX = v.x;
                    m_minY = m_maxY = v.y;
                    m_c[0] = v.r; m_c[1] = v.g; m_c[2] = v.b; m_c[3] = v.a;
                }
                m_minX = std::min(m_minX, v.x); m_maxX = std::max(m_maxX, v.x);
                m_minY = std::min(m_minY, v.y); m_maxY = std::max(m_maxY, v.y);
            }
            ++m_run;
        }

        std::unique_ptr<GSRasterBackend> m_inner;
        std::atomic<bool> m_capturing{false};
        std::mutex m_mutex;
        std::vector<std::string> m_lines;
        std::string m_lastState;
        uint32_t m_run = 0;
        float m_minX = 0, m_maxX = 0, m_minY = 0, m_maxY = 0;
        uint8_t m_c[4] = {};
    };
}

namespace sr::bringup
{
    void installGsDumpIfRequested(PS2Runtime &rt)
    {
        const char *v = std::getenv("SR_GS_DUMP_AT");
        const char *trigger = std::getenv("SR_GS_DUMP_TRIGGER"); // file: capture when it appears, then delete it
        if ((!v || !*v) && (!trigger || !*trigger)) return;
        if (!v) v = "";
        std::vector<double> times;
        for (const char *p = v; *p;)
        {
            char *end = nullptr;
            const double t = std::strtod(p, &end);
            if (end == p) break;
            times.push_back(t);
            p = (*end == ',') ? end + 1 : end;
        }
        const std::string triggerPath = trigger ? trigger : "";
        if (!triggerPath.empty()) times.assign(64, -1.0);
        PS2Runtime *prt = &rt;
        g_rdram = rt.memory().getRDRAM();
        std::thread([prt, times, triggerPath] {
            const auto start = std::chrono::steady_clock::now();
            LoggingBackend *logger = nullptr;
            for (double t : times)
            {
                if (!triggerPath.empty())
                {
                    std::error_code ec;
                    while (!std::filesystem::exists(triggerPath, ec)) std::this_thread::sleep_for(std::chrono::milliseconds(20));
                    std::filesystem::remove(triggerPath, ec);
                    t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() + 0.5;
                }
                std::this_thread::sleep_until(start + std::chrono::duration<double>(t - 0.5));
                if (!logger)
                {
                    // same configuration PS2Runtime::run() gives its backend
                    auto inner = std::make_unique<GSCpuBackend>();
                    inner->SetAsync(true);
                    inner->SetDisplayRegisters(&prt->memory().gs());
                    auto wrapper = std::make_unique<LoggingBackend>(std::move(inner));
                    logger = wrapper.get();
                    prt->gs().setRasterBackend(std::move(wrapper));
                }
                const uint64_t s0 = logger->submits.load(), p0 = logger->presents.load(), x0 = logger->transfers.load();
                logger->startCapture();
                std::this_thread::sleep_until(start + std::chrono::duration<double>(t));
                const std::vector<std::string> lines = logger->stopCapture();

                const char *dir = std::getenv("SR_GS_DUMP_DIR");
                char name[64];
                std::snprintf(name, sizeof(name), "gsdump_%.1f.txt", t);
                const std::string path = std::string(dir && *dir ? dir : "build") + "/" + name;
                if (FILE *f = std::fopen(path.c_str(), "w"))
                {
                    for (const auto &l : lines) std::fprintf(f, "%s\n", l.c_str());
                    std::fclose(f);
                }
                {
                    std::vector<uint8_t> vram; // raw 4 MB, view with tools/vram_view.py
                    vram.swap(logger->m_vramAtDraw);
                    if (vram.empty()) logger->SnapshotVram(vram);
                    if (FILE *f = std::fopen((path + ".vram").c_str(), "wb"))
                    {
                        std::fwrite(vram.data(), 1, vram.size(), f);
                        std::fclose(f);
                    }
                }
                if (const char *ft = std::getenv("SR_GS_FIND_TBP"); ft && *ft && g_rdram)
                {
                    // locate TEX0 qwords (tbp0 + cbp match) in RDRAM to find the game objects that own them
                    const uint32_t tbp = static_cast<uint32_t>(std::strtoul(ft, nullptr, 10));
                    int found = 0;
                    for (uint32_t a = 0; a < 0x02000000u && found < 64; a += 8)
                    {
                        uint64_t q;
                        std::memcpy(&q, g_rdram + a, 8);
                        if ((q & 0x3FFFu) == tbp && ((q >> 37) & 0x3FFFu) + 4u >= tbp && ((q >> 37) & 0x3FFFu) < tbp)
                        {
                            std::fprintf(stderr, "[gsdump] TEX0 tbp=%u at EE 0x%08X = %016llX\n", tbp, a,
                                         static_cast<unsigned long long>(q));
                            ++found;
                        }
                    }
                }
                if (const char *md = std::getenv("SR_GS_DUMP_MEM"); md && *md && g_rdram)
                {
                    // "addr:len[,addr:len]" hex, logged as words
                    for (const char *q = md; *q;)
                    {
                        char *e = nullptr;
                        const uint32_t addr = static_cast<uint32_t>(std::strtoul(q, &e, 16)) & ~3u;
                        uint32_t len = 0x40;
                        if (*e == ':') len = static_cast<uint32_t>(std::strtoul(e + 1, &e, 16));
                        for (uint32_t o = 0; o < len && addr + o + 16 <= 0x02000000u; o += 16)
                        {
                            uint32_t w[4];
                            std::memcpy(w, g_rdram + addr + o, 16);
                            std::fprintf(stderr, "[gsdump] mem %08X: %08X %08X %08X %08X\n", addr + o, w[0], w[1], w[2], w[3]);
                        }
                        q = (*e == ',') ? e + 1 : e;
                        if (e == q && *e != ',') break;
                    }
                }
                {
                    PS2Memory &m = prt->memory();
                    std::fprintf(stderr,
                                 "[gsdump] D_CTRL=%08X D_STADR=%08X VIF1 chcr=%08X tadr=%08X | GIF chcr=%08X tadr=%08X | "
                                 "fromSPR chcr=%08X madr=%08X | toSPR chcr=%08X sadr=%08X\n",
                                 m.readIORegister(0x1000E000u), m.readIORegister(0x1000E020u), m.readIORegister(0x10009000u),
                                 m.readIORegister(0x10009030u), m.readIORegister(0x1000A000u), m.readIORegister(0x1000A030u),
                                 m.readIORegister(0x1000D000u), m.readIORegister(0x1000D010u), m.readIORegister(0x1000D400u),
                                 m.readIORegister(0x1000D480u));
                }
                std::fprintf(stderr, "[gsdump] %zu lines -> %s (window: %llu submits, %llu presents, %llu transfers)\n",
                             lines.size(), path.c_str(), static_cast<unsigned long long>(logger->submits.load() - s0),
                             static_cast<unsigned long long>(logger->presents.load() - p0),
                             static_cast<unsigned long long>(logger->transfers.load() - x0));
            }
        }).detach();
    }
}
