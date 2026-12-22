// VU1 translator, second generation (included by sr_vu1_fast.cpp only).
//
// The first translator emits the executor's own per-pair code: every pair still computes its stalls,
// result latencies and MAC/STATUS flags at run time (~50 host cycles per VU cycle). Here all of that is
// resolved while translating. Each basic block is translated once per *schedule state*: how many cycles
// each register, flag and Q result still has to go when the block starts. Inside a block every stall and
// every "which flag value does this FMAND see" is then a constant, registers live in C++ locals, operands
// known to be normalised skip normalisation, and MAC flags are only computed where something reads them.
//
// Same results as the reference in registers, VU memory, Q, MAC, CLIP and GIF packets. Not reproduced:
//   * STATUS (images with FS* instructions are not translated here);
//   * cycles across XGKICK waits and register jumps, where pending latencies are treated as elapsed.
// Images with anything not covered return an empty string and keep the first translator's code.
#pragma once

struct SrVu1Fast::AotGen2
{
    using V = VU1Interpreter;
    AotGen &g; // decoding, reachability and branch helpers
    VU1Interpreter &vu;

    struct State // remaining cycles at a block's start
    {
        std::array<std::array<uint8_t, 4>, 32> vf{};
        std::array<uint8_t, 16> vi{};
        std::array<uint8_t, 4> acc{};
        uint8_t fdiv = 0;
        std::vector<uint8_t> mac, clip; // pending flag results, oldest first
        uint8_t backup = 0;             // VI written by the previous pair (branches read the old value)
        auto tie() const { return std::tie(vf, vi, acc, fdiv, mac, clip, backup); }
        bool operator<(const State &o) const { return tie() < o.tie(); }
    };
    struct Block
    {
        uint32_t pc = 0;
        State in;
        std::vector<int> succ;       // block ids, in the order of `exits`
        bool leavesLive = false;     // ends the program or jumps through a register
        // MAC sources: 0 = visible at entry, 1..n = pending at entry, then the block's own producers.
        std::vector<int> macRead;    // sources read by FM* instructions
        int macCurOut = 0;           // source visible at the end
        std::vector<int> macPendOut; // sources still pending at the end
        std::set<int> live;          // sources that must be computed
        std::string code;
    };
    std::map<std::pair<uint32_t, State>, int> ids;
    std::vector<Block> blocks;
    std::set<uint32_t> leaders;
    bool failed = false;
    std::string why;

    void fail(const std::string &w)
    {
        if (!failed)
            why = w;
        failed = true;
    }
    static std::string num(long long v) { return std::to_string(v); }
    static std::string hex8(uint32_t v)
    {
        char b[16];
        std::snprintf(b, sizeof(b), "0x%08Xu", v);
        return b;
    }

    int idOf(uint32_t pc, const State &s)
    {
        const auto key = std::make_pair(pc, s);
        const auto it = ids.find(key);
        if (it != ids.end())
            return it->second;
        if (blocks.size() > 6000)
        {
            fail("too many block variants");
            return 0;
        }
        const int id = static_cast<int>(blocks.size());
        ids.emplace(key, id);
        blocks.push_back({});
        blocks.back().pc = pc;
        blocks.back().in = s;
        return id;
    }

    // ---- one block ------------------------------------------------------------------------------
    struct Reg // a VF register (or ACC) inside a block
    {
        std::string var;
        uint32_t clean = 0;    // lanes (bit 0 = x) known to be normalised
        bool dirty = false;
        std::string semi, full; // normalised copies: infinities clamped / also denormals flushed
    };
    struct Gen
    {
        AotGen2 &o;
        std::ostringstream out;
        std::array<Reg, 33> vf; // 32 = ACC
        std::array<std::string, 16> vi;
        std::array<bool, 16> viDirty{};
        std::string iVar, qVar, clipVar, workClip;
        int n = 0;
        bool workDirty = false;
        explicit Gen(AotGen2 &owner) : o(owner) {}

        std::string tmp(const char *p) { return p + std::to_string(n++); }
        static uint32_t elems(uint32_t dest) { return elemToLane(dest); }

        Reg &reg(int r)
        {
            Reg &x = vf[static_cast<size_t>(r)];
            if (x.var.empty())
            {
                x.var = tmp("v");
                if (r == 0)
                {
                    out << "    const __m128 " << x.var << " = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);\n";
                    x.clean = 15u;
                }
                else
                    out << "    const __m128 " << x.var << " = _mm_loadu_ps(" << (r == 32 ? std::string("st.acc") : "st.vf[" + num(r) + "]") << ");\n";
            }
            return x;
        }
        std::string raw(int r) { return reg(r).var; }
        std::string semi(int r, uint32_t need)
        {
            Reg &x = reg(r);
            if ((x.clean & need) == need)
                return x.var;
            if (!x.full.empty())
                return x.full;
            if (x.semi.empty())
            {
                x.semi = tmp("s");
                out << "    const __m128 " << x.semi << " = vuSemi(" << x.var << ");\n";
            }
            return x.semi;
        }
        std::string full(int r, uint32_t need)
        {
            Reg &x = reg(r);
            if ((x.clean & need) == need)
                return x.var;
            if (x.full.empty())
            {
                x.full = tmp("f");
                out << "    const __m128 " << x.full << " = normV(" << x.var << ");\n";
            }
            return x.full;
        }
        void set(int r, const std::string &value, uint32_t em, bool isClean)
        {
            if (r == 0 || em == 0u)
                return;
            std::string v = value;
            uint32_t clean = isClean ? 15u : 0u;
            if (em != 15u)
            {
                Reg &old = reg(r);
                clean = (old.clean & ~em) | (isClean ? em : 0u);
                v = "_mm_blend_ps(" + old.var + ", " + value + ", " + num(em) + ")";
            }
            Reg &x = vf[static_cast<size_t>(r)];
            const std::string name = tmp("v");
            out << "    const __m128 " << name << " = " << v << ";\n";
            x.var = name;
            x.semi.clear();
            x.full.clear();
            x.clean = clean;
            x.dirty = true;
        }
        std::string viRead(int r)
        {
            if (r == 0)
                return "0";
            std::string &v = vi[static_cast<size_t>(r)];
            if (v.empty())
            {
                v = tmp("i");
                out << "    const int32_t " << v << " = st.vi[" << r << "];\n";
            }
            return v;
        }
        void viSet(int r, const std::string &value)
        {
            if (r == 0)
                return;
            const std::string name = tmp("i");
            out << "    const int32_t " << name << " = " << value << ";\n";
            vi[static_cast<size_t>(r)] = name;
            viDirty[static_cast<size_t>(r)] = true;
        }
        std::string addr(const std::string &index) { return "((static_cast<uint32_t>(" + index + ") * 16u) & 0x3FF0u)"; }
        void flush()
        {
            for (int r = 1; r < 33; ++r)
                if (vf[static_cast<size_t>(r)].dirty)
                    out << "    _mm_storeu_ps(" << (r == 32 ? std::string("st.acc") : "st.vf[" + num(r) + "]") << ", " << vf[static_cast<size_t>(r)].var << ");\n";
            for (int r = 1; r < 16; ++r)
                if (viDirty[static_cast<size_t>(r)])
                    out << "    st.vi[" << r << "] = " << vi[static_cast<size_t>(r)] << ";\n";
            if (workDirty)
                out << "    vu.m_workingClip = " << workClip << ";\n";
        }
    };

    static bool isStore(uint32_t lower)
    {
        const uint32_t hi = lower >> 25;
        if (hi == 0x01u || hi == 0x05u)
            return true;
        if (hi != 0x40u || (lower & 0x3Fu) < 0x3Cu)
            return false;
        const uint32_t f2 = (lower & 3u) | ((lower >> 4) & 0x7Cu);
        return f2 == 0x35u || f2 == 0x37u || f2 == 0x3Fu;
    }

    // Translates block `id`; when `emit` is false only the schedule, successors and MAC uses are wanted
    // (the same walk produces both, so they cannot disagree).
    void translate(int id, bool emit)
    {
        const uint32_t startPc = blocks[static_cast<size_t>(id)].pc;
        const State in = blocks[static_cast<size_t>(id)].in;
        const std::set<int> live = blocks[static_cast<size_t>(id)].live;
        std::vector<int> succ, macRead;
        bool leavesLive = false;
        Gen e(*this);
        std::ostringstream &out = e.out;

        // Absolute times relative to the block's start.
        std::array<std::array<int, 4>, 32> vfT{};
        std::array<int, 16> viT{};
        std::array<int, 4> accT{};
        for (int r = 0; r < 32; ++r)
            for (int l = 0; l < 4; ++l)
                vfT[r][l] = in.vf[r][l];
        for (int r = 0; r < 16; ++r)
            viT[r] = in.vi[r];
        for (int l = 0; l < 4; ++l)
            accT[l] = in.acc[l];
        int fdivT = in.fdiv; // 0 = nothing pending
        int maxReady = 0;    // of what this block issues (what came before is bounded by `in`)
        for (auto &r : vfT)
            for (int v : r)
                maxReady = std::max(maxReady, v);
        for (int v : viT)
            maxReady = std::max(maxReady, v);
        for (int v : accT)
            maxReady = std::max(maxReady, v);
        maxReady = std::max(maxReady, fdivT);

        struct Pend
        {
            int ready, issue, source;
            std::string var;
        };
        std::vector<Pend> macP, clipP;
        int macCur = 0, macSources = 1 + static_cast<int>(in.mac.size());
        std::string macVar = "st.mac";
        for (size_t k = 0; k < in.mac.size(); ++k)
        {
            macP.push_back({in.mac[k], -100, 1 + static_cast<int>(k), ""});
            if (live.count(1 + static_cast<int>(k)))
            {
                macP.back().var = e.tmp("m");
                out << "    const uint32_t " << macP.back().var << " = c.pendMac[" << k << "];\n";
            }
        }
        for (size_t k = 0; k < in.clip.size(); ++k)
        {
            clipP.push_back({in.clip[k], -100, 0, e.tmp("c")});
            out << "    const uint32_t " << clipP.back().var << " = c.pendClip[" << k << "];\n";
        }
        std::string qPend;
        if (fdivT)
        {
            qPend = e.tmp("q");
            out << "    const float " << qPend << " = c.pendQ;\n";
        }
        int backupReg = in.backup;
        std::string backupVar = "vu.m_viBranchBackupValue";
        std::string macCurVar = live.count(0) ? "st.mac" : "";
        bool macMoved = false, clipMoved = false, qMoved = false;
        std::string clipCur = "st.clip", qCur;

        int T = 0;
        uint32_t pc = startPc;
        int phase = 0; // 0 normal, 1 delay slot of a branch, 2 last pair after the E bit
        bool condBranch = false, regJump = false;
        std::string take, target;
        uint32_t staticTarget = 0;
        bool done = false;

        while (!done && !failed)
        {
            const auto &d = g.pair(pc);
            const auto &k = SrVu1Fast::compactFor(vu, pc / 8u, d);
            if (g.isUnsupported(pc) || k.efuPipe || k.waitP)
            {
                fail("unsupported pair at " + AotGen::hx(pc));
                break;
            }
            // -- stalls
            for (uint32_t r = 0; r < k.nRead; ++r)
                for (int l = 0; l < 4; ++l)
                    if (k.readLanes[r] & (8u >> l))
                        T = std::max(T, vfT[k.readReg[r]][l]);
            for (int r = 1; r < 16; ++r)
                if (k.viRead & (1u << r))
                    T = std::max(T, viT[r]);
            for (int l = 0; l < 4; ++l)
                if (k.accRead & (8u >> l))
                    T = std::max(T, accT[l]);
            if (k.fdivWait && fdivT)
                T = std::max(T, fdivT);
            // -- results that become visible
            while (!macP.empty() && macP.front().ready <= T)
            {
                macCur = macP.front().source;
                macCurVar = macP.front().var;
                macMoved = true;
                macP.erase(macP.begin());
            }
            while (!clipP.empty() && clipP.front().ready <= T)
            {
                clipCur = clipP.front().var;
                clipMoved = true;
                clipP.erase(clipP.begin());
            }
            if (fdivT && fdivT <= T)
            {
                qCur = qPend;
                qMoved = true;
                fdivT = 0;
            }
            out << "    // " << AotGen::hx(pc) << " +" << T << "\n";
            if (k.xgkick)
                out << "    if (vu.m_xgkick.active) cyc = kickWait(c, cyc + " << T << ") - " << T << ";\n";

            // -- upper: its result is held back until the lower has read its operands
            std::string upValue;
            int upReg = -1;
            uint32_t upElems = 0;
            bool upClean = false;
            std::string newMac, newClip;
            bool hasMac = false;
            auto qValue = [&]() -> std::string
            {
                if (qCur.empty())
                {
                    qCur = e.tmp("q");
                    out << "    const float " << qCur << " = st.q;\n";
                }
                return qCur;
            };
            const uint32_t u = d.upper;
            FmacInfo f{};
            if (fmacInfo(u, f))
            {
                const uint32_t em = Gen::elems(destOf(u));
                const int fs = fsOf(u), ft = ftOf(u), fd = fdOf(u);
                const bool outer = f.form == FOpmsub || f.form == FOpmula;
                const uint32_t need = outer ? 7u : em;
                hasMac = em != 0u;
                if (em)
                {
                    std::string left = e.semi(fs, need), right;
                    if (outer)
                    {
                        const std::string l = e.tmp("l"), r = e.tmp("r");
                        const std::string rt = e.semi(ft, 7u);
                        out << "    const __m128 " << l << " = _mm_shuffle_ps(" << left << ", " << left << ", _MM_SHUFFLE(3, 0, 2, 1)), " << r << " = _mm_shuffle_ps(" << rt << ", " << rt
                            << ", _MM_SHUFFLE(3, 1, 0, 2));\n";
                        left = l;
                        right = r;
                    }
                    else if (f.src == SBc)
                    {
                        right = e.tmp("b");
                        const std::string t = e.semi(ft, 1u << f.bc);
                        out << "    const __m128 " << right << " = _mm_permute_ps(" << t << ", " << (f.bc * 0x55) << ");\n";
                    }
                    else if (f.src == SQ)
                    {
                        right = e.tmp("b");
                        const std::string q = qValue();
                        out << "    const __m128 " << right << " = vuSemi(_mm_set1_ps(" << q << "));\n";
                    }
                    else if (f.src == SI)
                    {
                        right = e.tmp("b");
                        out << "    const __m128 " << right << " = " << (e.iVar.empty() ? "vuSemi(_mm_set1_ps(st.i))" : "_mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(" + e.iVar + ")))") << ";\n";
                    }
                    else
                        right = e.semi(ft, em);
                    const std::string acc = f.productSum ? e.semi(32, em) : "_mm_setzero_ps()";
                    upValue = e.tmp("u");
                    out << "    const __m128 " << upValue << " = ";
                    static const char *forms[] = {"FAdd", "FSub", "FMadd", "FMsub", "FMul", "FOpmsub", "FOpmula"};
                    switch (f.form)
                    {
                    case FAdd: out << "_mm_add_ps(" << left << ", " << right << ")"; break;
                    case FSub: out << "_mm_sub_ps(" << left << ", " << right << ")"; break;
                    case FMadd: out << "_mm_fmadd_ps(" << left << ", " << right << ", " << acc << ")"; break;
                    case FMsub: out << "_mm_fnmadd_ps(" << left << ", " << right << ", " << acc << ")"; break;
                    case FOpmsub: out << "_mm_blend_ps(_mm_fnmadd_ps(" << left << ", " << right << ", " << acc << "), _mm_setzero_ps(), 8)"; break;
                    case FOpmula: out << "_mm_blend_ps(_mm_mul_ps(" << left << ", " << right << "), _mm_setzero_ps(), 8)"; break;
                    default: out << "_mm_mul_ps(" << left << ", " << right << ")"; break;
                    }
                    out << ";\n";
                    if (live.count(macSources))
                    {
                        newMac = e.tmp("m");
                        out << "    const uint32_t " << newMac << " = macOf<" << forms[f.form] << ", " << em << "u>(" << upValue << ", " << left << ", " << right << ", " << acc << ");\n";
                    }
                    upReg = f.toAcc ? 32 : fd;
                    upElems = em;
                    upClean = true;
                }
            }
            else if (!AotGen::upperIsNop(u))
            {
                const uint32_t op = u & 0x3Fu;
                const uint32_t em = Gen::elems(destOf(u));
                const int fs = fsOf(u), ft = ftOf(u), fd = fdOf(u);
                const uint32_t sp = (u & 3u) | ((u >> 4) & 0x7Cu);
                auto minmax = [&](bool isMax, Src src, uint32_t bc)
                {
                    if (!em)
                        return;
                    const std::string a = e.full(fs, em);
                    std::string b;
                    if (src == SBc)
                        b = "_mm_permute_ps(" + e.full(ft, 1u << bc) + ", " + num(bc * 0x55) + ")";
                    else if (src == SI)
                        b = e.iVar.empty() ? "normV(_mm_set1_ps(st.i))" : "_mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(" + e.iVar + ")))";
                    else
                        b = e.full(ft, em);
                    upValue = e.tmp("u");
                    out << "    const __m128 " << upValue << " = " << (isMax ? "_mm_max_ps(" : "_mm_min_ps(") << a << ", " << b << ");\n";
                    upReg = fd;
                    upElems = em;
                    upClean = true;
                };
                if (op < 0x3Cu)
                {
                    if (op >= 0x10u && op <= 0x13u) minmax(true, SBc, op & 3u);
                    else if (op >= 0x14u && op <= 0x17u) minmax(false, SBc, op & 3u);
                    else if (op == 0x1Du) minmax(true, SI, 0);
                    else if (op == 0x1Fu) minmax(false, SI, 0);
                    else if (op == 0x2Bu) minmax(true, SVt, 0);
                    else if (op == 0x2Fu) minmax(false, SVt, 0);
                    else fail("upper op");
                }
                else if (sp >= 0x10u && sp <= 0x13u) // ITOF
                {
                    static const char *scale[] = {"", "1.0f / 16.0f", "1.0f / 4096.0f", "1.0f / 32768.0f"};
                    upValue = e.tmp("u");
                    const std::string cv = "_mm_cvtepi32_ps(_mm_castps_si128(" + e.raw(fs) + "))";
                    out << "    const __m128 " << upValue << " = " << (sp == 0x10u ? cv : "_mm_mul_ps(" + cv + ", _mm_set1_ps(" + scale[sp & 3u] + "))") << ";\n";
                    upReg = ft;
                    upElems = em;
                    upClean = true;
                }
                else if (sp >= 0x14u && sp <= 0x17u) // FTOI
                {
                    static const char *scale[] = {"1.0f", "16.0f", "4096.0f", "32768.0f"};
                    upValue = e.tmp("u");
                    const std::string a = e.semi(fs, em);
                    out << "    const __m128 " << upValue << " = vuFtoi(_mm_mul_ps(" << a << ", _mm_set1_ps(" << scale[sp & 3u] << ")));\n";
                    upReg = ft;
                    upElems = em;
                }
                else if (sp == 0x1Du) // ABS
                {
                    upValue = e.tmp("u");
                    const std::string a = e.full(fs, em);
                    out << "    const __m128 " << upValue << " = _mm_andnot_ps(_mm_set1_ps(-0.0f), " << a << ");\n";
                    upReg = ft;
                    upElems = em;
                    upClean = true;
                }
                else if (sp == 0x1Fu) // CLIP
                {
                    const std::string a = e.raw(fs), w = e.raw(ft);
                    if (e.workClip.empty())
                    {
                        e.workClip = e.tmp("w");
                        out << "    const uint32_t " << e.workClip << " = vu.m_workingClip;\n";
                    }
                    const std::string nw = e.tmp("w");
                    out << "    const uint32_t " << nw << " = ((" << e.workClip << " << 6) | vuClip(" << a << ", " << w << ")) & 0xFFFFFFu;\n";
                    e.workClip = nw;
                    e.workDirty = true;
                    newClip = nw;
                }
                else
                    fail("special upper op");
            }

            // -- lower
            int loReg = -1;
            std::string loValue;
            uint32_t loElems = 0;
            bool loClean = false;
            std::vector<std::pair<int, std::string>> viWrites;
            std::string newQ;
            int qLatency = 0;
            const uint32_t lo = d.lower;
            const std::string now = "cyc + " + num(T);
            auto load = [&](int ft, uint32_t dest, const std::string &index)
            {
                const uint32_t em = Gen::elems(dest);
                if (!em || !ft)
                    return;
                loValue = e.tmp("d");
                out << "    const __m128 " << loValue << " = _mm_loadu_ps(reinterpret_cast<const float *>(data + " << e.addr(index) << "));\n";
                loReg = ft;
                loElems = em;
            };
            auto store = [&](const std::string &value, uint32_t dest, const std::string &index)
            {
                const uint32_t em = Gen::elems(dest);
                if (!em)
                    return;
                out << "    if (vu.m_xgkick.active) kickBulk(c, " << now << ");\n";
                const std::string p = e.tmp("p");
                out << "    float *const " << p << " = reinterpret_cast<float *>(data + " << e.addr(index) << ");\n";
                if (em == 15u)
                    out << "    _mm_storeu_ps(" << p << ", " << value << ");\n";
                else
                    out << "    _mm_storeu_ps(" << p << ", _mm_blend_ps(_mm_loadu_ps(" << p << "), " << value << ", " << em << "));\n";
            };
            auto splatVi = [&](const std::string &v) { return "_mm_castsi128_ps(_mm_set1_epi32(static_cast<uint16_t>(" + v + ")))"; };
            auto s16 = [](const std::string &x) { return "static_cast<int16_t>(" + x + ")"; };
            auto branchVi = [&](int r) -> std::string
            {
                if (r && r == backupReg)
                    return backupVar;
                return e.viRead(r);
            };
            const bool isBr = g.isBranch(pc);
            if (isBr && phase != 0)
                fail("branch in a delay slot");
            if (d.iBit)
            {
                e.iVar = hex8(bitsOf(normOp(floatOf(lo))));
                out << "    st.i = floatOf(" << e.iVar << ");\n";
            }
            else if (lo != 0u && lo != 0x8000033Cu)
            {
                const uint32_t hi = lo >> 25;
                const uint32_t dest = destOf(lo);
                const int ft = ftOf(lo), fs = fsOf(lo), it = vitOf(lo), is = visOf(lo), idr = vidOf(lo);
                const int imm11 = imm11Of(lo);
                const std::string laneOff = num(((dest & 8u) ? 0 : (dest & 4u) ? 1 : (dest & 2u) ? 2 : 3) * 4);
                auto idx = [&](int r) { return "(" + e.viRead(r) + " + " + num(imm11) + ")"; };
                auto ilw = [&](const std::string &index)
                {
                    if (it)
                        viWrites.push_back({it, "vuLoad16(data + " + e.addr(index) + " + " + laneOff + ")"});
                };
                if (hi == 0x00u) load(ft, dest, idx(is));
                else if (hi == 0x01u) { const std::string v = e.raw(fs); store(v, dest, idx(it)); }
                else if (hi == 0x04u) ilw(idx(is));
                else if (hi == 0x05u) { const std::string v = splatVi(e.viRead(it)); store(v, dest, idx(is)); }
                else if (hi == 0x08u || hi == 0x09u)
                {
                    const int imm = static_cast<int16_t>(static_cast<int16_t>(lo & 0x7FFu) | ((lo >> 10) & 0x7800u));
                    if (it)
                        viWrites.push_back({it, s16(e.viRead(is) + (hi == 0x08u ? " + (" : " - (") + num(imm) + ")")});
                }
                else if (hi == 0x10u || hi == 0x12u || hi == 0x13u)
                {
                    const std::string im = hex8(lo & 0xFFFFFFu);
                    viWrites.push_back({1, hi == 0x10u   ? "((" + clipCur + " & 0xFFFFFFu) == " + im + ") ? 1 : 0"
                                           : hi == 0x12u ? "((" + clipCur + " & " + im + ") != 0u) ? 1 : 0"
                                                         : "((" + clipCur + " | " + im + ") == 0xFFFFFFu) ? 1 : 0"});
                }
                else if (hi == 0x1Cu)
                {
                    if (it)
                        viWrites.push_back({it, "static_cast<int32_t>(" + clipCur + " & 0x0FFFu)"});
                }
                else if (hi == 0x18u || hi == 0x1Au || hi == 0x1Bu)
                {
                    if (it)
                    {
                        macRead.push_back(macCur);
                        const std::string m = live.count(macCur) ? macCurVar : "0u";
                        const std::string s = "static_cast<uint16_t>(" + e.viRead(is) + ")";
                        viWrites.push_back({it, hi == 0x18u   ? "((" + m + " & 0xFFFFu) == " + s + ") ? 1 : 0"
                                                : hi == 0x1Au ? "static_cast<int32_t>(" + m + " & " + s + ")"
                                                              : "static_cast<int32_t>(" + m + " | " + s + ")"});
                    }
                }
                else if (isBr)
                {
                    condBranch = !g.isUncond(pc);
                    staticTarget = g.isRelBranch(pc) ? g.relTarget(pc) : 0u;
                    regJump = !g.isRelBranch(pc);
                    if (regJump)
                    {
                        target = e.tmp("t");
                        const std::string v = branchVi(is);
                        out << "    const uint32_t " << target << " = (static_cast<uint32_t>(static_cast<uint16_t>(" << v << ")) * 8u) & " << hex8(g.mask) << ";\n";
                    }
                    if ((hi == 0x21u || hi == 0x25u) && it)
                        viWrites.push_back({it, num((pc + 16u) / 8u)});
                    if (condBranch)
                    {
                        take = e.tmp("t");
                        const std::string a = s16(branchVi(is));
                        std::string cond;
                        if (hi == 0x28u || hi == 0x29u)
                            cond = a + (hi == 0x28u ? " == " : " != ") + s16(branchVi(it));
                        else
                            cond = a + (hi == 0x2Cu ? " < 0" : hi == 0x2Du ? " > 0" : hi == 0x2Eu ? " <= 0" : " >= 0");
                        out << "    const bool " << take << " = " << cond << ";\n";
                    }
                }
                else if (hi == 0x40u && (lo & 0x3Fu) < 0x3Cu)
                {
                    const uint32_t fn = lo & 0x3Fu;
                    const std::string a = e.viRead(is);
                    if (fn == 0x32u)
                    {
                        const int imm5 = static_cast<int32_t>((lo >> 6) & 0x1Fu) << 27 >> 27;
                        if (it)
                            viWrites.push_back({it, s16(a + " + (" + num(imm5) + ")")});
                    }
                    else if (fn == 0x30u || fn == 0x31u || fn == 0x34u || fn == 0x35u)
                    {
                        const std::string b = e.viRead(it);
                        const std::string x = a + (fn == 0x30u ? " + " : fn == 0x31u ? " - " : fn == 0x34u ? " & " : " | ") + b;
                        if (idr)
                            viWrites.push_back({idr, fn < 0x34u ? s16(x) : x});
                    }
                    else
                        fail("lower op");
                }
                else if (hi == 0x40u)
                {
                    const uint32_t f2 = (lo & 3u) | ((lo >> 4) & 0x7Cu);
                    const int comp = static_cast<int>((lo >> 21) & 3u);
                    auto lane = [&](const std::string &v, int l) { return "_mm_cvtss_f32(_mm_permute_ps(" + v + ", " + num(l * 0x55) + "))"; };
                    switch (f2)
                    {
                    case 0x30: // MOVE
                        if (ft)
                        {
                            loValue = e.raw(fs);
                            loReg = ft;
                            loElems = Gen::elems(dest);
                            loClean = (e.reg(fs).clean & loElems) == loElems;
                        }
                        break;
                    case 0x31: // MR32
                        if (ft)
                        {
                            const std::string a = e.raw(fs);
                            loValue = e.tmp("d");
                            out << "    const __m128 " << loValue << " = _mm_permute_ps(" << a << ", _MM_SHUFFLE(0, 3, 2, 1));\n";
                            loReg = ft;
                            loElems = Gen::elems(dest);
                            loClean = e.reg(fs).clean == 15u;
                        }
                        break;
                    case 0x34: // LQI
                        load(ft, dest, "static_cast<uint16_t>(" + e.viRead(is) + ")");
                        if (is)
                            viWrites.push_back({is, s16(e.viRead(is) + " + 1")});
                        break;
                    case 0x35: // SQI
                    {
                        const std::string v = e.raw(fs);
                        store(v, dest, "static_cast<uint16_t>(" + e.viRead(it) + ")");
                        if (it)
                            viWrites.push_back({it, s16(e.viRead(it) + " + 1")});
                        break;
                    }
                    case 0x36: // LQD
                        load(ft, dest, "static_cast<uint16_t>(" + (is ? e.viRead(is) + " - 1" : std::string("0")) + ")");
                        if (is)
                            viWrites.push_back({is, s16(e.viRead(is) + " - 1")});
                        break;
                    case 0x37: // SQD
                    {
                        const std::string v = e.raw(fs);
                        store(v, dest, "static_cast<uint16_t>(" + (it ? e.viRead(it) + " - 1" : std::string("0")) + ")");
                        if (it)
                            viWrites.push_back({it, s16(e.viRead(it) + " - 1")});
                        break;
                    }
                    case 0x38: // DIV
                    case 0x3A: // RSQRT
                    {
                        const int sl = comp, tl = static_cast<int>((lo >> 23) & 3u);
                        const std::string a = lane(e.full(fs, 1u << sl), sl), b = lane(e.full(ft, 1u << tl), tl);
                        newQ = e.tmp("q");
                        out << "    const float " << newQ << " = " << (f2 == 0x38u ? "vuDiv(" : "vuRsqrt(") << a << ", " << b << ");\n";
                        qLatency = f2 == 0x38u ? 7 : 13;
                        break;
                    }
                    case 0x39: // SQRT
                    {
                        const int tl = static_cast<int>((lo >> 23) & 3u);
                        const std::string b = lane(e.full(ft, 1u << tl), tl);
                        newQ = e.tmp("q");
                        out << "    const float " << newQ << " = vuSqrt(" << b << ");\n";
                        qLatency = 7;
                        break;
                    }
                    case 0x3B: break; // WAITQ
                    case 0x3C:        // MTIR
                        if (it)
                            viWrites.push_back({it, "static_cast<int16_t>(_mm_extract_epi32(_mm_castps_si128(" + e.raw(fs) + "), " + num(comp) + "))"});
                        break;
                    case 0x3D: // MFIR
                        if (ft)
                        {
                            const std::string a = e.viRead(is);
                            loValue = e.tmp("d");
                            out << "    const __m128 " << loValue << " = _mm_castsi128_ps(_mm_set1_epi32(static_cast<int16_t>(" << a << ")));\n";
                            loReg = ft;
                            loElems = Gen::elems(dest);
                        }
                        break;
                    case 0x3E: ilw("static_cast<uint16_t>(" + e.viRead(is) + ")"); break;
                    case 0x3F: { const std::string v = splatVi(e.viRead(it)); store(v, dest, "static_cast<uint16_t>(" + e.viRead(is) + ")"); break; }
                    case 0x68: if (it) viWrites.push_back({it, "static_cast<int32_t>(st.top & 0x3FFu)"}); break;
                    case 0x69: if (it) viWrites.push_back({it, "static_cast<int32_t>(st.itop & 0x3FFu)"}); break;
                    case 0x6C:
                    {
                        const std::string a = e.viRead(is);
                        out << "    vu.m_cycle = " << now << ";\n    vu.startXgkick(static_cast<uint16_t>(" << a << "));\n    c.p.kickCycle = " << now << ";\n";
                        break;
                    }
                    default: fail("special lower op " + AotGen::hx(f2)); break;
                    }
                }
                else
                    fail("lower op " + AotGen::hx(hi));
            }
            if (failed)
                break;

            // -- commit: lower first, the upper's register wins
            const bool record = k.writtenVi != 0u && k.delaysBranch;
            std::string oldVi;
            if (record)
                oldVi = e.viRead(k.writtenVi);
            if (loReg > 0 && !(upReg > 0 && upReg == loReg))
                e.set(loReg, loValue, loElems, loClean);
            if (upReg > 0)
                e.set(upReg, upValue, upElems, upClean);
            for (const auto &w : viWrites)
                e.viSet(w.first, w.second);
            backupReg = record ? k.writtenVi : 0;
            backupVar = oldVi;

            // -- latencies
            if (k.loReg)
                for (int l = 0; l < 4; ++l)
                    if (k.loLanes & (8u >> l))
                        vfT[k.loReg][l] = T + k.loLat;
            if (k.upReg)
                for (int l = 0; l < 4; ++l)
                    if (k.upLanes & (8u >> l))
                        vfT[k.upReg][l] = T + k.upLat;
            for (int r = 1; r < 16; ++r)
                if (k.viWrite & (1u << r))
                    viT[r] = T + k.viLat;
            for (int l = 0; l < 4; ++l)
                if (k.accWrite & (8u >> l))
                    accT[l] = T + static_cast<int>(V::kAccForwardLatency);
            maxReady = std::max(maxReady, T + k.drainLat);
            if (hasMac)
            {
                macP.push_back({T + static_cast<int>(V::kFmacLatency), T, macSources, newMac});
                ++macSources;
            }
            if (!newClip.empty())
                clipP.push_back({T + static_cast<int>(V::kFmacLatency), T, 0, newClip});
            if (!newQ.empty())
            {
                fdivT = T + qLatency;
                qPend = newQ;
            }
            if (!macP.empty())
                maxReady = std::max(maxReady, macP.back().ready);
            if (!clipP.empty())
                maxReady = std::max(maxReady, clipP.back().ready);
            maxReady = std::max(maxReady, fdivT);
            ++T;
            pc = g.next(pc);

            // -- where next
            if (phase == 2)
                done = true;
            else if (d.eBit)
            {
                if (phase == 1 || isBr)
                    fail("E bit next to a branch");
                phase = 2;
            }
            else if (phase == 1)
                done = true;
            else if (isBr)
                phase = 1;
            else if (leaders.count(pc))
                done = true;
        }
        if (failed)
            return;

        // ---- block end
        const bool ends = phase == 2;
        const bool jumps = phase == 1;
        if (ends || (jumps && regJump))
        {
            // Everything still pending becomes visible now.
            leavesLive = true;
            if (!macP.empty())
            {
                macCur = macP.back().source;
                macCurVar = macP.back().var;
                macMoved = true;
                macP.clear();
            }
            if (!clipP.empty())
            {
                clipCur = clipP.back().var;
                clipMoved = true;
                clipP.clear();
            }
            if (fdivT)
            {
                qCur = qPend;
                qMoved = true;
                fdivT = 0;
            }
        }
        e.flush();
        if (macMoved && live.count(macCur) && !macCurVar.empty())
            out << "    st.mac = " << macCurVar << ";\n";
        if (clipMoved)
            out << "    st.clip = " << clipCur << ";\n";
        if (qMoved)
            out << "    st.q = " << qCur << ";\n";
        for (size_t k = 0; k < macP.size(); ++k)
            if (live.count(macP[k].source))
                out << "    c.pendMac[" << k << "] = " << macP[k].var << ";\n";
        for (size_t k = 0; k < clipP.size(); ++k)
            out << "    c.pendClip[" << k << "] = " << clipP[k].var << ";\n";
        if (fdivT)
            out << "    c.pendQ = " << qPend << ";\n";
        out << "    cyc += " << T << ";\n";
        if (ends)
            out << "    maxWriteReady = cyc + " << std::max(0, maxReady - T) << ";\n    c.cyc = cyc;\n    st.pc = " << AotGen::hx(pc) << "u;\n    return 1;\n";
        else if (jumps && regJump)
            out << "    st.pc = " << target << ";\n    if (cyc >= budgetEnd || vu.m_stopRequested) { c.cyc = cyc; maxWriteReady = cyc + 4; return 2; }\n    goto dispatch;\n";
        else
        {
            State next;
            auto rem = [&](int t) { return static_cast<uint8_t>(std::max(0, t - T)); };
            for (int r = 1; r < 32; ++r)
                for (int l = 0; l < 4; ++l)
                    next.vf[r][l] = rem(vfT[r][l]);
            for (int r = 1; r < 16; ++r)
                next.vi[r] = rem(viT[r]);
            for (int l = 0; l < 4; ++l)
                next.acc[l] = rem(accT[l]);
            next.fdiv = rem(fdivT);
            if (fdivT && next.fdiv == 0)
                next.fdiv = 1; // ready exactly now: visible at the next pair either way
            for (const Pend &p : macP)
                next.mac.push_back(static_cast<uint8_t>(std::max(0, p.ready - T)));
            for (const Pend &p : clipP)
                next.clip.push_back(static_cast<uint8_t>(std::max(0, p.ready - T)));
            auto go = [&](uint32_t to) -> std::string
            {
                State s = next;
                if (backupReg && g.isBranch(to))
                {
                    const auto &kt = SrVu1Fast::compactFor(vu, to / 8u, g.pair(to));
                    if (kt.viRead & (1u << backupReg))
                        s.backup = static_cast<uint8_t>(backupReg);
                }
                if (s.backup)
                    out << "    vu.m_viBranchBackupValue = " << backupVar << ";\n";
                const int b = idOf(to, s);
                succ.push_back(b);
                return "goto B" + num(b) + ";";
            };
            if (jumps)
            {
                std::string other;
                if (condBranch)
                    other = go(pc);
                const std::string to = go(staticTarget);
                // Backward jumps are where a program can spin: honour the cycle budget there.
                std::string guard;
                if (staticTarget <= startPc)
                    guard = "if (cyc >= budgetEnd || vu.m_stopRequested) { c.cyc = cyc; maxWriteReady = cyc + 13; st.pc = " + AotGen::hx(staticTarget) + "u; return 2; } ";
                if (condBranch)
                    out << "    if (" << take << ") { " << guard << to << " }\n    " << other << "\n";
                else
                    out << "    " << guard << to << "\n";
            }
            else
                out << "    " << go(pc) << "\n";
        }
        Block &b = blocks[static_cast<size_t>(id)];
        b.succ = succ;
        b.leavesLive = leavesLive;
        b.macRead = macRead;
        b.macCurOut = macCur;
        b.macPendOut.clear();
        for (const Pend &p : macP)
            b.macPendOut.push_back(p.source);
        if (emit)
            b.code = out.str();
    }

    // Returns the image's source, or an empty string when something is not covered.
    std::string image(uint64_t hash, const std::set<uint32_t> &entries)
    {
        g.reach(entries);
        const uint32_t n = g.codeSize / 8u;
        std::set<uint32_t> starts(entries.begin(), entries.end());
        for (uint32_t i = 0; i < n; ++i)
        {
            if (!g.emitted[i])
                continue;
            const uint32_t pc = i * 8u;
            if (g.unsupported[i])
            {
                fail("unsupported pair at " + AotGen::hx(pc));
                return {};
            }
            if (!g.isBranch(pc))
                continue;
            if (g.isRelBranch(pc))
                leaders.insert(g.relTarget(pc));
            leaders.insert(g.next(g.next(pc)));
            if (g.linksReturn(pc))
                starts.insert(g.next(g.next(pc)));
        }
        leaders.insert(starts.begin(), starts.end());
        std::vector<std::pair<uint32_t, int>> table;
        for (uint32_t pc : starts)
            if (pc / 8u < n && g.emitted[pc / 8u])
                table.push_back({pc, idOf(pc, State{})});
        for (size_t i = 0; i < blocks.size() && !failed; ++i)
            translate(static_cast<int>(i), false);
        if (failed)
            return {};
        // Which MAC results does anything read? Backwards over the block graph until nothing changes.
        for (bool changed = true; changed;)
        {
            changed = false;
            for (size_t i = blocks.size(); i-- > 0;)
            {
                Block &b = blocks[i];
                std::set<int> live(b.macRead.begin(), b.macRead.end());
                if (b.leavesLive)
                    live.insert(b.macCurOut);
                for (int s : b.succ)
                    for (int src : blocks[static_cast<size_t>(s)].live)
                    {
                        if (src == 0)
                            live.insert(b.macCurOut);
                        else if (src <= static_cast<int>(blocks[static_cast<size_t>(s)].in.mac.size()))
                            live.insert(b.macPendOut[static_cast<size_t>(src - 1)]);
                    }
                if (live != b.live)
                {
                    b.live = std::move(live);
                    changed = true;
                }
            }
        }
        const size_t total = blocks.size();
        for (size_t i = 0; i < total && !failed; ++i)
            translate(static_cast<int>(i), true);
        if (failed || blocks.size() != total)
            return {};

        char hs[32];
        std::snprintf(hs, sizeof(hs), "0x%016llXull", static_cast<unsigned long long>(hash));
        std::ostringstream o;
        o << "// entries:";
        for (uint32_t e : entries)
            o << ' ' << e;
        o << "\n// VU1 microcode image " << hs << " translated by sr_vu1_gen2.h (SR_VU1_AOT_EMIT).\n"
             "// Derived from the game's own microcode: never commit.\n"
             "#include \"sr_vu1_fast.h\"\n#include \"sr_vu1_ops2.h\"\n\n"
             "template <>\nint SrVu1Fast::aot<"
          << hs << ">(Ctx &c, uint64_t budgetEnd, uint64_t &maxWriteReady)\n{\n"
                   "    V &vu = c.vu;\n    VU1State &st = c.st;\n    uint8_t *const data = c.data;\n    uint64_t cyc = c.cyc;\n    resetVf0(st);\n    vu.m_viBranchBackupValid = false;\n    c.relaxed = true;\n    (void)data;\ndispatch:\n    switch (st.pc)\n    {\n";
        for (const auto &t : table)
            o << "    case " << AotGen::hx(t.first) << ": goto B" << t.second << ";\n";
        o << "    default: c.cyc = cyc; maxWriteReady = cyc + 4; return 2;\n    }\n";
        for (size_t i = 0; i < blocks.size(); ++i)
            o << "B" << i << ": // " << AotGen::hx(blocks[i].pc) << "\n{\n" << blocks[i].code << "}\n";
        o << "}\n// " << blocks.size() << " blocks\n";
        return o.str();
    }
};
