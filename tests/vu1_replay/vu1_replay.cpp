// Offline work on the VU1 executor, from the inputs recorded with SR_VU1_RECORD.
//   vu1_replay FILE [-r repeats]        time the fast executor (host cycles per VU cycle, per image)
//   SR_VU1_FAST=verify vu1_replay FILE  compare it with the reference on every recorded program
//   SR_UNPACK_VERIFY=1 vu1_replay -unpack   random UNPACKs through both VIF1 paths
//   vu1_replay -translate DIR IMAGE.bin...  rewrite the translated images in DIR
#include "runtime/ps2_memory.h"
#include "runtime/ps2_vu1.h"
#include "runtime/gs/gs_frontend.h"
#include <cfenv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <intrin.h>
#include <map>
#include <memory>
#include <string>
#include <vector>

void srVu1RetranslateImage(VU1Interpreter &vu, const uint8_t *code, uint32_t codeSize, const char *dir);
void srVu1ReplaySetup(uint64_t imageHash, bool discardPackets);
void srVu1ReplayReport();

int main(int argc, char **argv)
{
    auto vu = std::make_unique<VU1Interpreter>();
    if (argc > 3 && !std::strcmp(argv[1], "-translate"))
    {
        for (int i = 3; i < argc; ++i)
            if (std::FILE *f = std::fopen(argv[i], "rb"))
            {
                std::vector<uint8_t> code(0x4000);
                if (std::fread(code.data(), 1, code.size(), f) == code.size())
                    srVu1RetranslateImage(*vu, code.data(), 0x4000u, argv[2]);
                std::fclose(f);
            }
        return 0;
    }
    if (argc > 1 && !std::strcmp(argv[1], "-unpack"))
    {
        // Random UNPACKs of every format; SR_UNPACK_VERIFY=1 makes the VIF compare its two paths.
        auto mem = std::make_unique<PS2Memory>();
        if (!mem->initialize())
            return 1;
        uint32_t seed = 12345u;
        auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return seed >> 8; };
        std::vector<uint8_t> s(8192);
        for (int n = 0; n < 131072; ++n)
        {
            for (size_t i = 0; i < s.size(); i += 4)
            {
                const uint32_t v = rnd() ^ (rnd() << 16);
                std::memcpy(&s[i], &v, 4);
            }
            const uint32_t wl = 1u + rnd() % 4u, cl = wl + rnd() % 4u, num = 1u + rnd() % 200u;
            const uint32_t code[2] = {0x01000000u | (wl << 8) | cl,
                                      0x60000000u | ((rnd() & 15u) << 24) | (num << 16) | (rnd() & 0x4000u) | (rnd() & 0x3FFu)};
            const uint32_t vn = (code[1] >> 26) & 3u, vl = (code[1] >> 24) & 3u;
            const uint32_t bytes = vl == 3u ? 2u * (vn == 3u ? 1u : vn + 1u) : (vn + 1u) * (4u >> vl);
            std::memcpy(s.data(), code, 8);
            mem->processVIF1Data(s.data(), 8u + ((bytes * num + 3u) & ~3u));
        }
        return 0;
    }
    if (argc < 2)
        return 1;
    const int repeats = argc > 3 && !std::strcmp(argv[2], "-r") ? std::atoi(argv[3]) : 1;
    const char *mode = std::getenv("SR_VU1_FAST");
    const bool verify = mode && !std::strcmp(mode, "verify");
    std::FILE *f = std::fopen(argv[1], "rb");
    if (!f)
        return 1;
    struct Image { std::vector<uint8_t> code; uint64_t tsc = 0, cycles = 0, runs = 0; };
    std::map<uint64_t, Image> images;
    struct Run { uint64_t hash; VU1State st; std::vector<uint8_t> data; };
    std::vector<Run> runs;
    for (int k; (k = std::fgetc(f)) != EOF;)
    {
        uint64_t h = 0;
        if (std::fread(&h, 8, 1, f) != 1)
            break;
        if (k == 'I')
        {
            images[h].code.resize(0x4000);
            if (std::fread(images[h].code.data(), 1, 0x4000, f) != 0x4000)
                break;
            continue;
        }
        Run r{h, {}, std::vector<uint8_t>(0x4000)};
        if (std::fread(&r.st, sizeof(r.st), 1, f) != 1 || std::fread(r.data.data(), 1, 0x4000, f) != 0x4000)
            break;
        runs.push_back(std::move(r));
    }
    std::fclose(f);
    auto gs = std::make_unique<GS>(); // never reached: packets are captured before it
    std::vector<uint8_t> data(0x4000);
    for (int n = 0; n < repeats; ++n)
        for (const Run &r : runs)
        {
            Image &im = images[r.hash];
            data = r.data;
            vu->state() = r.st;
            srVu1ReplaySetup(r.hash, !verify);
            std::fesetround(FE_TOWARDZERO);
            _mm_setcsr(_mm_getcsr() | 0x8040u); // as the EE thread runs
            const uint64_t c0 = r.st.cycles, t0 = __rdtsc();
            vu->execute(im.code.data(), 0x4000u, data.data(), 0x4000u, *gs, nullptr, r.st.pc, r.st.top, r.st.itop);
            im.tsc += __rdtsc() - t0;
            static uint64_t last = 0;
            (void)c0;
            im.cycles += vu->state().cycles - last;
            last = vu->state().cycles;
            ++im.runs;
        }
    uint64_t t = 0, c = 0;
    for (auto &[h, im] : images)
    {
        std::printf("%016llx %6llu runs %8.0f vucycles/run %6.1f tsc/vucycle\n", (unsigned long long)h, (unsigned long long)im.runs,
                    double(im.cycles) / double(im.runs ? im.runs : 1), double(im.tsc) / double(im.cycles ? im.cycles : 1));
        t += im.tsc;
        c += im.cycles;
    }
    std::printf("total %zu programs, %.1f tsc/vucycle, %.2f Mtsc\n", runs.size(), double(t) / double(c ? c : 1), double(t) / 1e6);
    if (verify)
        srVu1ReplayReport();
    std::fflush(stdout);
    std::_Exit(0);
}
