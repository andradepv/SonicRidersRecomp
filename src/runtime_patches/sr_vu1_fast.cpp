// Fast VU1 executor entry points; the executor itself is in sr_vu1_fast.h.
#include "sr_vu1_fast.h"

#include <chrono>

// Called from the patched finishXgkick(): returns true when the packet must not reach the GS
// (the fast run of a verification pair).
bool srVu1CapturePacket(const uint8_t *data, uint32_t size)
{
    if (!g_capture.active)
        return false;
    if (g_capture.discard)
        return true;
    g_capture.packets.emplace_back(data, data + size);
    return g_capture.suppress;
}

// SR_VU1_RECORD=file: saves the inputs of SR_VU1_RECORD_RUNS programs (default 3000) from each second
// listed in SR_VU1_RECORD_AT, for tests/vu1_replay. The file holds game data: never commit it.
static void recordRun(VU1Interpreter &vu, const uint8_t *vuCode, uint32_t codeSize, const uint8_t *vuData, uint32_t dataSize,
                      PS2Memory *memory)
{
    static const char *path = std::getenv("SR_VU1_RECORD");
    if (!path || !memory || dataSize != 0x4000u || codeSize != 0x4000u)
        return;
    static std::FILE *file = std::fopen(path, "wb");
    static std::vector<double> at = []
    {
        std::vector<double> v;
        const char *s = std::getenv("SR_VU1_RECORD_AT");
        for (char *e = nullptr; s && *s; s = *e ? e + 1 : e)
            v.push_back(std::strtod(s, &e));
        return v;
    }();
    static const int runs = std::getenv("SR_VU1_RECORD_RUNS") ? std::atoi(std::getenv("SR_VU1_RECORD_RUNS")) : 3000;
    static const auto t0 = std::chrono::steady_clock::now();
    static size_t window = 0;
    static int left = 0;
    static uint64_t generation = ~0ull, hash = 0;
    static std::set<uint64_t> known;
    if (!file)
        return;
    if (left == 0)
    {
        if (window >= at.size() || std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < at[window])
            return;
        ++window;
        left = runs;
        std::fprintf(stderr, "[vu1fast] recording window %zu\n", window);
    }
    if (generation != memory->getVU1CodeGeneration())
    {
        generation = memory->getVU1CodeGeneration();
        hash = hashCode(vuCode, codeSize);
    }
    if (known.insert(hash).second)
    {
        std::fputc('I', file);
        std::fwrite(&hash, 8, 1, file);
        std::fwrite(vuCode, 1, codeSize, file);
    }
    std::fputc('R', file);
    std::fwrite(&hash, 8, 1, file);
    std::fwrite(&vu.state(), sizeof(VU1State), 1, file);
    std::fwrite(vuData, 1, dataSize, file);
    if (--left == 0)
        std::fflush(file);
}

// ---- entry points used by the patched ps2_vu1_core.cpp -------------------------------------

// Returns true when the fast executor handled the whole run (the caller returns immediately).
bool srVu1FastRun(VU1Interpreter &vu, uint8_t *vuCode, uint32_t codeSize, uint8_t *vuData, uint32_t dataSize,
                  PS2Memory *memory, uint32_t maxCycles, bool freshExecute)
{
    recordRun(vu, vuCode, codeSize, vuData, dataSize, memory);
    const SrVu1Fast::Mode mode = SrVu1Fast::mode();
    if (mode == SrVu1Fast::Mode::Off)
        return false;
    if (mode == SrVu1Fast::Mode::On)
    {
        SrVu1Fast::run(vu, vuCode, codeSize, vuData, dataSize, memory, maxCycles);
        return true;
    }
    // Verify: run fast on a snapshot with GS output captured and suppressed, keep its results,
    // restore, and let the reference run for real (its packets are captured for comparison).
    // Programs resumed with MSCNT count too: they do most of the work.
    (void)freshExecute;
    auto &v = SrVu1Fast::verify();
    const SrVu1Fast::Snapshot before = SrVu1Fast::take(vu, vuData, dataSize);
    v.startPc = vu.state().pc;
    g_capture = {};
    g_capture.active = true;
    g_capture.suppress = true;
    SrVu1Fast::run(vu, vuCode, codeSize, vuData, dataSize, memory, maxCycles);
    v.fast = SrVu1Fast::take(vu, vuData, dataSize);
    v.fastPackets = std::move(g_capture.packets);
    SrVu1Fast::restore(vu, before, vuData);
    g_capture = {};
    g_capture.active = true;
    g_capture.suppress = false;
    v.active = true;
    return false;
}

// Called at the end of the reference run() when a verification pair is open.
void srVu1FastVerifyEnd(VU1Interpreter &vu, const uint8_t *vuData, uint32_t dataSize)
{
    auto &v = SrVu1Fast::verify();
    if (!v.active)
        return;
    v.active = false;
    const bool ok = SrVu1Fast::compare(vu, vuData, dataSize);
    g_capture = {};
    const uint64_t n = g_verifiedRuns.fetch_add(1) + 1;
    const uint64_t bad = ok ? g_mismatchRuns.load() : g_mismatchRuns.fetch_add(1) + 1;
    if ((n & (n - 1)) == 0 || n % 50000 == 0)
        std::fprintf(stderr, "[vu1fast] verified %llu programs, %llu with differences\n",
                     static_cast<unsigned long long>(n), static_cast<unsigned long long>(bad));
}

// ---- ahead-of-time translation ---------------------------------------------------------------
// SR_VU1_AOT_EMIT=<dir> (normally generated/vu1_aot): every VU1 microcode image the game runs
// is written there as C++ (vu1_aot_<hash>.cpp, plus vu1_aot_registry.inc). The next build
// compiles them in; at runtime an image whose hash matches runs its translated code
// (SR_VU1_AOT=0 disables it). The translation is the fast executor's own per-pair code with
// every instruction, register index and latency a constant, so it inherits its bit-exactness;
// anything it does not cover hands over to the executor loop mid-program, state intact.
// The files derive from the game's microcode: they live under generated/ and are never committed.

#if defined(SR_HAVE_VU1_AOT)
#include "vu1_aot/vu1_aot_registry.inc"
#endif

SrVu1Fast::AotFn SrVu1Fast::aotFind(uint64_t hash)
{
#if defined(SR_HAVE_VU1_AOT)
    for (const auto &e : kSrVu1AotTable)
        if (e.hash == hash)
            return e.fn;
#endif
    (void)hash;
    return nullptr;
}

#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

struct SrVu1Fast::AotGen
    {
        using V = VU1Interpreter;
        V &vu;
        uint32_t codeSize;
        uint32_t mask;
        std::vector<uint8_t> emitted, unsupported, isBranchV;

        static std::string hx(uint32_t v)
        {
            char b[16];
            std::snprintf(b, sizeof(b), "0x%04X", v);
            return b;
        }
        const V::DecodedInstructionPair &pair(uint32_t pc) const { return vu.m_decodedCodeCache[pc / 8u]; }
        uint32_t next(uint32_t pc) const { return pc + 8u >= codeSize ? 0u : pc + 8u; }
        uint32_t prev(uint32_t pc) const { return pc == 0u ? codeSize - 8u : pc - 8u; }
        static uint32_t opHi(uint32_t lower) { return (lower >> 25) & 0x7Fu; }
        bool isBranch(uint32_t pc) const
        {
            const auto &d = pair(pc);
            if (d.iBit)
                return false;
            switch (opHi(d.lower))
            {
            case 0x20: case 0x21: case 0x24: case 0x25: case 0x28: case 0x29:
            case 0x2C: case 0x2D: case 0x2E: case 0x2F:
                return true;
            default:
                return false;
            }
        }
        bool isRelBranch(uint32_t pc) const { return isBranch(pc) && opHi(pair(pc).lower) != 0x24u && opHi(pair(pc).lower) != 0x25u; }
        bool isUncond(uint32_t pc) const
        {
            const uint32_t o = opHi(pair(pc).lower);
            return o == 0x20u || o == 0x21u || o == 0x24u || o == 0x25u;
        }
        bool linksReturn(uint32_t pc) const
        {
            const uint32_t o = opHi(pair(pc).lower);
            return o == 0x21u || o == 0x25u;
        }
        uint32_t relTarget(uint32_t pc) const
        {
            const int32_t imm = static_cast<int32_t>(pair(pc).lower << 21) >> 21;
            return (pc + 8u + static_cast<uint32_t>(imm * 8)) & mask;
        }
        bool isUnsupported(uint32_t pc) const
        {
            const auto &d = pair(pc);
            if (d.upperUsage.reserved || d.lowerUsage.reserved || d.dBit || d.tBit)
                return true;
            const bool prevBranch = isBranch(prev(pc));
            if (isBranch(pc) && prevBranch)
                return true; // branch in a delay slot
            if (d.eBit && (prevBranch || isBranch(pc)))
                return true;
            return false;
        }
        static bool upperIsNop(uint32_t u)
        {
            if ((u & 0x3Fu) < 0x3Cu)
                return false;
            const uint32_t sp = (u & 0x3u) | ((u >> 4) & 0x7Cu);
            return sp == 0x2Fu || sp == 0x30u;
        }

        void reach(const std::set<uint32_t> &entries)
        {
            const uint32_t n = codeSize / 8u;
            emitted.assign(n, 0);
            unsupported.assign(n, 0);
            std::vector<uint32_t> work(entries.begin(), entries.end());
            while (!work.empty())
            {
                const uint32_t pc = work.back() & mask & ~7u;
                work.pop_back();
                if (pc >= codeSize || emitted[pc / 8u])
                    continue;
                emitted[pc / 8u] = 1;
                if (isUnsupported(pc))
                {
                    unsupported[pc / 8u] = 1;
                    continue;
                }
                const auto &d = pair(pc);
                if (d.eBit)
                    continue; // the pair after it is emitted inline as the program's last pair
                if (isBranch(pc))
                {
                    work.push_back(next(pc));
                    if (isRelBranch(pc))
                        work.push_back(relTarget(pc));
                    if (!isUncond(pc) || linksReturn(pc))
                        work.push_back(next(next(pc)));
                    continue;
                }
                const uint32_t p = prev(pc);
                if (isBranch(p) && isUncond(p))
                    continue; // delay slot of an unconditional jump
                work.push_back(next(pc));
            }
        }

        static std::string upperCall(uint32_t u)
        {
            static const char *forms[] = {"FAdd", "FSub", "FMadd", "FMsub", "FMul", "FOpmsub", "FOpmula"};
            static const char *srcs[] = {"SBc", "SQ", "SI", "SVt"};
            char b[160];
            FmacInfo f{};
            if (fmacInfo(u, f))
                std::snprintf(b, sizeof(b), "fmacK<0x%08Xu, %s, %s, %u, %s, %s>(c);", u, forms[f.form], srcs[f.src], f.bc,
                              f.toAcc ? "true" : "false", f.productSum ? "true" : "false");
            else
                std::snprintf(b, sizeof(b), "execUpper(c, 0x%08Xu);", u);
            return b;
        }

        // Pairs that read committed flags / Q / P, or queue a new Q / P result: the only places
        // (with the run's end) where pending results must be committed. commitDue() applies them
        // in ready-cycle order whenever it runs, so deferring it changes nothing observable.
        static bool needsCommit(const V::DecodedInstructionPair &d)
        {
            FmacInfo f{};
            if (fmacInfo(d.upper, f) && f.src == SQ)
                return true;
            if (d.iBit)
                return false;
            const uint32_t hi = (d.lower >> 25) & 0x7Fu;
            if (hi >= 0x10u && hi <= 0x1Cu)
                return true; // FC*, FS*, FM*, FCGET
            if (hi != 0x40u || (d.lower & 0x3Fu) < 0x3Cu)
                return false;
            const uint32_t f2 = (d.lower & 0x3u) | ((d.lower >> 4) & 0x7Cu);
            return f2 == 0x38u || f2 == 0x39u || f2 == 0x3Au || f2 == 0x64u || (f2 >= 0x70u && f2 <= 0x7Eu);
        }

        // One pair, as the executor loop runs it (without the pc / branch bookkeeping).
        std::string body(uint32_t pc)
        {
            const auto &d = pair(pc);
            const auto &k = SrVu1Fast::compactFor(vu, pc / 8u, d);
            std::ostringstream o;
            std::set<std::pair<int, int>> vfSeen;
            std::string stall;
            for (uint32_t n = 0; n < k.nRead; ++n)
                for (int lane = 0; lane < 4; ++lane)
                    if ((k.readLanes[n] & (0x8u >> lane)) && vfSeen.insert({k.readReg[n], lane}).second)
                        stall += "        if (vu.m_vfReady[" + std::to_string(k.readReg[n]) + "][" + std::to_string(lane) + "] > r) r = vu.m_vfReady[" +
                                 std::to_string(k.readReg[n]) + "][" + std::to_string(lane) + "];\n";
            for (uint32_t m = k.viRead; m; m &= m - 1u)
            {
                unsigned long reg;
                _BitScanForward(&reg, m);
                stall += "        if (vu.m_viReady[" + std::to_string(reg) + "] > r) r = vu.m_viReady[" + std::to_string(reg) + "];\n";
            }
            for (int lane = 0; lane < 4; ++lane)
                if (k.accRead & laneBit(static_cast<uint32_t>(lane)))
                    stall += "        if (vu.m_accReady[" + std::to_string(lane) + "] > r) r = vu.m_accReady[" + std::to_string(lane) + "];\n";
            if (k.fdivWait)
                stall += "        if (c.p.fdivValid && c.p.fdivReady > r) r = c.p.fdivReady;\n";
            if (k.efuPipe)
                stall += "        if (vu.m_efuResourceReady > r) r = vu.m_efuResourceReady;\n";
            if (k.waitP)
                stall += "        for (int e = 0; e < 2; ++e) if (c.p.efuValid[e] && c.p.efuReady[e] > r) r = c.p.efuReady[e];\n";
            if (!stall.empty())
                o << "    {\n        uint64_t r = c.cyc;\n" << stall << "        c.cyc = r;\n    }\n";
            if (needsCommit(d))
                o << "    if (c.p.nextDue <= c.cyc) commitDue(c, c.cyc);\n";
            if (!d.iBit && d.lowerUsage.pipeline == V::PipelineXgkick)
                o << "    if (vu.m_xgkick.active) { kickCatchUp(c, c.cyc); while (vu.m_xgkick.active) { ++c.cyc; kickCatchUp(c, c.cyc); } }\n"
                     "    vu.m_cycle = c.cyc;\n";
            const bool record = k.writtenVi != 0u && k.delaysBranch;
            if (record)
                o << "    const int32_t oldVi = st.vi[" << int(k.writtenVi) << "];\n";
            const bool upNop = upperIsNop(d.upper);
            const bool loNop = d.lower == 0u || d.lower == 0x8000033Cu;
            if (d.iBit)
            {
                if (!upNop)
                    o << "    " << upperCall(d.upper) << "\n";
                o << "    { const uint32_t ib = 0x" << std::hex << bitsOf(normOp(floatOf(d.lower))) << std::dec << "u; std::memcpy(&st.i, &ib, 4); }\n";
            }
            else if (d.upperVfShadowReg != 0u)
            {
                const std::string s = std::to_string(d.upperVfShadowReg);
                o << "    { float oldVf[4], upperVf[4]; std::memcpy(oldVf, st.vf[" << s << "], 16);\n"
                  << "      " << upperCall(d.upper) << "\n"
                  << "      std::memcpy(upperVf, st.vf[" << s << "], 16); std::memcpy(st.vf[" << s << "], oldVf, 16);\n";
                if (isBranch(pc))
                    o << "      st.pc = " << hx(pc) << "u;\n";
                o << "      lowerK<0x" << std::hex << d.lower << std::dec << "u>(c);\n"
                  << "      std::memcpy(st.vf[" << s << "], upperVf, 16); }\n";
            }
            else
            {
                if (!upNop)
                    o << "    " << upperCall(d.upper) << "\n    resetVf0(st);\n";
                if (!loNop)
                {
                    if (isBranch(pc))
                        o << "    st.pc = " << hx(pc) << "u;\n";
                    o << "    lowerK<0x" << std::hex << d.lower << std::dec << "u>(c);\n";
                }
            }
            o << "    vu.m_viBranchBackupValid = false;\n";
            auto vfMark = [&](uint8_t reg, uint8_t lanes, uint8_t lat)
            {
                for (int lane = 0; lane < 4; ++lane)
                    if (lanes & (0x8u >> lane))
                        o << "    vu.m_vfReady[" << int(reg) << "][" << lane << "] = c.cyc + " << int(lat) << ";\n";
            };
            if (k.loReg)
                vfMark(k.loReg, k.loLanes, k.loLat);
            if (k.upReg)
                vfMark(k.upReg, k.upLanes, k.upLat);
            for (uint32_t m = k.viWrite; m; m &= m - 1u)
            {
                unsigned long reg;
                _BitScanForward(&reg, m);
                o << "    vu.m_viReady[" << reg << "] = c.cyc + " << int(k.viLat) << ";\n";
            }
            for (int lane = 0; lane < 4; ++lane)
                if (k.accWrite & laneBit(static_cast<uint32_t>(lane)))
                    o << "    vu.m_accReady[" << lane << "] = c.cyc + " << V::kAccForwardLatency << ";\n";
            if (k.drainLat)
                o << "    if (c.cyc + " << int(k.drainLat) << " > maxWriteReady) maxWriteReady = c.cyc + " << int(k.drainLat) << ";\n";
            if (record)
                o << "    vu.recordViWriteForBranch(" << int(k.writtenVi) << ", oldVi);\n";
            o << "    resetVf0(st);\n    st.vi[0] = 0;\n    ++c.cyc;\n";
            return o.str();
        }

        std::string gotoPc(uint32_t pc) const
        {
            if (emitted[pc / 8u] && !unsupported[pc / 8u])
                return "goto L_" + hx(pc) + ";";
            return "{ st.pc = " + hx(pc) + "u; return 2; }";
        }

        std::string image(uint64_t hash, const std::set<uint32_t> &entries)
        {
            reach(entries);
            char hs[32];
            std::snprintf(hs, sizeof(hs), "0x%016llXull", static_cast<unsigned long long>(hash));
            std::ostringstream o;
            o << "// entries:";
            for (uint32_t e : entries)
                o << ' ' << e;
            o << "\n// VU1 microcode image " << hs << " translated by sr_vu1_fast.cpp (SR_VU1_AOT_EMIT).\n"
                 "// Derived from the game's own microcode: never commit.\n"
                 "#include \"sr_vu1_fast.h\"\n\n";
            const std::string header = o.str();
            // Each pair is its own small function: as one big function MSVC gives it a stack
            // frame of hundreds of KB (inlined locals do not share slots), probed on every run.
            std::set<uint32_t> pairFns;
            auto callPair = [&](uint32_t pc)
            {
                pairFns.insert(pc);
                return std::string("    pairK<") + hs + ", " + hx(pc) + "u>(c, maxWriteReady);\n";
            };
            o.str("");
            o << "template <>\nint SrVu1Fast::aot<"
              << hs << ">(Ctx &c, uint64_t budgetEnd, uint64_t &maxWriteReady)\n{\n"
                       "    V &vu = c.vu;\n    VU1State &st = c.st;\n    (void)maxWriteReady;\n    (void)budgetEnd;\ndispatch:\n    switch (st.pc)\n    {\n";
            const uint32_t n = codeSize / 8u;
            for (uint32_t i = 0; i < n; ++i)
                if (emitted[i] && !unsupported[i])
                    o << "    case " << hx(i * 8u) << ": goto L_" << hx(i * 8u) << ";\n";
            o << "    default: return 2;\n    }\n";
            uint32_t pairs = 0;
            for (uint32_t i = 0; i < n; ++i)
            {
                if (!emitted[i] || unsupported[i])
                    continue;
                ++pairs;
                const uint32_t pc = i * 8u;
                const auto &d = pair(pc);
                o << "L_" << hx(pc) << ":\n{\n" << callPair(pc);
                const uint32_t p = prev(pc);
                if (isBranch(pc))
                    o << "    if (st.branchPending) st.branchDelay = 0;\n";
                else if (isBranch(p))
                {
                    o << "    if (st.branchPending)\n    {\n        st.branchPending = false;\n";
                    if (isRelBranch(p))
                    {
                        const uint32_t t = relTarget(p);
                        o << "        if (c.cyc >= budgetEnd || vu.m_stopRequested) { st.pc = " << hx(t) << "u; return 2; }\n        " << gotoPc(t) << "\n";
                    }
                    else
                        o << "        st.pc = st.branchTarget & " << hx(mask) << "u;\n        if (c.cyc >= budgetEnd || vu.m_stopRequested) return 2;\n        goto dispatch;\n";
                    o << "    }\n";
                }
                if (d.eBit)
                {
                    const uint32_t t = next(pc);
                    if (isBranch(t) || isUnsupported(t))
                        o << "    st.ebit = true;\n    st.pc = " << hx(t) << "u;\n    return 2;\n";
                    else
                        o << "    // last pair (after the E bit)\n" << callPair(t) << "    st.pc = "<< hx(next(t)) << "u;\n    return 1;\n";
                    o << "}\n";
                    continue;
                }
                const uint32_t nx = next(pc);
                const bool followsInFile = nx == pc + 8u && nx / 8u < n && emitted[nx / 8u] && !unsupported[nx / 8u];
                if (!followsInFile)
                    o << "    " << gotoPc(nx) << "\n";
                o << "}\n";
            }
            o << "}\n// " << pairs << " pairs\n";
            std::ostringstream f;
            for (uint32_t pc : pairFns)
                f << "template <>\n__declspec(noinline) void SrVu1Fast::pairK<" << hs << ", " << hx(pc)
                  << "u>(Ctx &c, uint64_t &maxWriteReady)\n{\n    V &vu = c.vu;\n    VU1State &st = c.st;\n    (void)vu;\n    (void)st;\n    (void)maxWriteReady;\n"
                  << body(pc) << "}\n";
            return header + f.str() + "\n" + o.str();
        }
    };

#include "sr_vu1_gen2.h"

// Second-generation code when it covers the whole image, otherwise the executor's per-pair code.
std::string SrVu1Fast::translate(V &vu, uint64_t hash, uint32_t codeSize, const std::set<uint32_t> &entries, std::string &note)
{
    AotGen g{vu, codeSize, vu.microAddressMask(), {}, {}, {}};
    static const bool old = std::getenv("SR_VU1_AOT_GEN1") != nullptr;
    if (!old)
    {
        AotGen2 g2{g, vu};
        std::string text = g2.image(hash, entries);
        note = text.empty() ? "per pair: " + g2.why : std::to_string(g2.blocks.size()) + " blocks";
        if (!text.empty())
            return text;
    }
    return g.image(hash, entries);
}

namespace
{
    std::set<uint32_t> readEntries(const std::filesystem::path &file)
    {
        std::set<uint32_t> s;
        std::ifstream in(file);
        std::string line;
        if (std::getline(in, line) && line.rfind("// entries:", 0) == 0)
        {
            std::istringstream is(line.substr(11));
            uint32_t v;
            while (is >> v)
                s.insert(v);
        }
        return s;
    }

    void writeRegistry(const std::filesystem::path &dir)
    {
        std::vector<std::string> hashes;
        for (const auto &e : std::filesystem::directory_iterator(dir))
        {
            const std::string name = e.path().filename().string();
            if (name.rfind("vu1_aot_", 0) == 0 && e.path().extension() == ".cpp" && name.size() == 8 + 16 + 4)
                hashes.push_back(name.substr(8, 16));
        }
        std::ofstream o(dir / "vu1_aot_registry.inc.tmp");
        o << "// Generated by sr_vu1_fast.cpp (SR_VU1_AOT_EMIT): translated VU1 images. Never commit.\n";
        for (const auto &h : hashes)
            o << "template <> int SrVu1Fast::aot<0x" << h << "ull>(SrVu1Fast::Ctx &, uint64_t, uint64_t &);\n";
        o << "static const struct { uint64_t hash; SrVu1Fast::AotFn fn; } kSrVu1AotTable[] = {\n";
        for (const auto &h : hashes)
            o << "    {0x" << h << "ull, &SrVu1Fast::aot<0x" << h << "ull>},\n";
        if (hashes.empty())
            o << "    {0ull, nullptr},\n";
        o << "};\n";
        o.close();
        std::filesystem::rename(dir / "vu1_aot_registry.inc.tmp", dir / "vu1_aot_registry.inc");
    }
}

void SrVu1Fast::aotNote(V &vu, uint64_t hash, const uint8_t *code, uint32_t codeSize, uint32_t pc)
{
    (void)code;
    static std::map<uint64_t, std::set<uint32_t>> known;
    auto it = known.find(hash);
    const std::filesystem::path dir = aotEmitDir();
    char name[64];
    std::snprintf(name, sizeof(name), "vu1_aot_%016llx.cpp", static_cast<unsigned long long>(hash));
    const std::filesystem::path file = dir / name;
    if (it == known.end())
    {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        it = known.emplace(hash, readEntries(file)).first;
        // SR_VU1_AOT_REGEN=1: rewrite every image seen with the current translator, keeping
        // the entry points recorded by earlier runs.
        static const bool regen = std::getenv("SR_VU1_AOT_REGEN") != nullptr;
        if (regen && !it->second.empty())
            it->second.erase(pc), it->second.size(); // force the insert below to emit
        if (!regen && it->second.count(pc))
        {
            if (!std::filesystem::exists(dir / "vu1_aot_registry.inc"))
                writeRegistry(dir);
            return; // already translated by an earlier run
        }
    }
    if (!it->second.insert(pc).second)
        return;
    if (!vu.m_decodedCodeCacheValid || codeSize > V::kMaxDecodedPairs * 8u)
        return;
    std::string note;
    const std::string text = translate(vu, hash, codeSize, it->second, note);
    {
        std::ofstream o(file.string() + ".tmp");
        o << text;
    }
    std::filesystem::rename(file.string() + ".tmp", file);
    writeRegistry(dir);
    std::fprintf(stderr, "[vu1aot] wrote %s (entries %zu)\n", file.string().c_str(), it->second.size());
}

// Offline translation (vu1_replay -translate): every dumped image that already has a file in `dir`
// is written again with the current translator, keeping its recorded entry points.
void srVu1RetranslateImage(VU1Interpreter &vu, const uint8_t *code, uint32_t codeSize, const char *dir) { SrVu1Fast::retranslate(vu, code, codeSize, dir); }

void SrVu1Fast::retranslate(V &vu, const uint8_t *code, uint32_t codeSize, const char *dir)
{
    const uint64_t hash = hashCode(code, codeSize);
    char name[64];
    std::snprintf(name, sizeof(name), "vu1_aot_%016llx.cpp", static_cast<unsigned long long>(hash));
    const std::filesystem::path file = std::filesystem::path(dir) / name;
    const std::set<uint32_t> entries = readEntries(file);
    if (entries.empty())
        return;
    vu.rebuildDecodedCodeCache(code, codeSize, nullptr, 1);
    std::memset(table().built, 0, sizeof(table().built));
    table().generation = ~0ull;
    std::string note;
    const std::string text = translate(vu, hash, codeSize, entries, note);
    std::ofstream(file) << text;
    writeRegistry(dir);
    std::printf("%s: %s, %zu KB\n", name, note.c_str(), text.size() / 1024);
}

// ---- tests/vu1_replay ------------------------------------------------------------------------
void srVu1ReplaySetup(uint64_t imageHash, bool discardPackets)
{
    g_replayImage = imageHash;
    if (discardPackets)
        g_capture.active = g_capture.suppress = g_capture.discard = true;
}
void srVu1ReplayReport()
{
    const auto &v = SrVu1Fast::verify();
    std::printf("verified %llu programs, %llu with differences; %llu with another cycle count (sum %lld)\n",
                static_cast<unsigned long long>(g_verifiedRuns.load()), static_cast<unsigned long long>(g_mismatchRuns.load()),
                static_cast<unsigned long long>(v.cycleDiffs), static_cast<long long>(v.cycleDelta));
}
