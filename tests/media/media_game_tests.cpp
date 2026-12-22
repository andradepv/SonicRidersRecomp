// Optional validation against the user's own extracted disc (argv[1] = game folder).
// Exits 77 (CTest "skipped") when game/PLAYER.DAT or game/SLUS_213.31 is absent.
// Reads only; prints structure counts, never content.
#include "media/mapped_file.h"
#include "media/pack_dat.h"
#include "media/sr_archive.h"
#include "media/sr_lz.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

using namespace sr::media;
namespace fs = std::filesystem;

static int g_fail = 0;
#define CHECK(cond)                                                                                      \
    do                                                                                                   \
    {                                                                                                    \
        if (!(cond))                                                                                     \
        {                                                                                                \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);                                   \
            ++g_fail;                                                                                    \
        }                                                                                                \
    } while (0)

// Entries tile the file: each starts at the sector after the previous one ends.
static bool contiguous(const PackDat& pack, std::size_t fileSize)
{
    std::vector<const PackEntry*> v;
    for (const PackEntry& e : pack.entries())
        v.push_back(&e);
    std::sort(v.begin(), v.end(), [](auto* a, auto* b) { return a->offset < b->offset; });
    std::uint64_t expect = 0;
    for (const PackEntry* e : v)
    {
        if (e->offset != expect)
            return false;
        expect = detail::alignUp(e->offset + e->storedSize, kPackSector);
    }
    return expect == detail::alignUp(fileSize, kPackSector);
}

int main(int argc, char** argv)
{
    const fs::path game = argc > 1 ? fs::path(argv[1]) : fs::path("game");
    if (!fs::exists(game / "PLAYER.DAT") || !fs::exists(game / "SLUS_213.31"))
    {
        std::printf("game files not found in %s: skipped\n", game.string().c_str());
        return 77;
    }
    MappedFile elf;
    CHECK(elf.open(game / "SLUS_213.31") == Status::Ok);
    std::vector<PackToc> tocs;
    CHECK(extractPackTocs(elf.bytes(), tocs) == Status::Ok);
    std::printf("ELF pack tables: %zu\n", tocs.size());

    for (const PackToc& toc : tocs)
    {
        std::string name = toc.container.substr(1);
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(std::toupper(c)); });
        const fs::path path = game / name;
        if (!fs::exists(path))
            continue;
        MappedFile mf;
        CHECK(mf.open(path) == Status::Ok);
        PackDat pack;
        const Status s = pack.openWithToc(mf.bytes(), toc);
        CHECK(s == Status::Ok);
        if (s != Status::Ok)
            continue;
        CHECK(contiguous(pack, mf.bytes().size()));
        std::size_t lz = 0;
        for (const PackEntry& e : pack.entries())
            lz += e.compressed;
        std::printf("%-14s entries=%zu lz=%zu raw=%zu\n", name.c_str(), pack.entries().size(), lz,
                    pack.entries().size() - lz);

        if (name != "PLAYER.DAT")
            continue;
        // Decode a sample of LZ entries: exact stored length and archive layout.
        std::size_t decoded = 0;
        std::vector<std::uint8_t> out;
        for (std::size_t i = 0; i < pack.entries().size() && decoded < 24; i += 7)
        {
            const PackEntry& e = pack.entries()[i];
            if (!e.compressed)
                continue;
            ByteView stored;
            pack.storedBytes(i, stored);
            LzResult r;
            CHECK(lzDecodeBlock(stored, out, &r) == Status::Ok);
            CHECK(r.consumed == e.storedSize && r.overshoot == 0 && out.size() == e.decodedSize);
            SrArchive arc;
            CHECK(parseSrArchive(out, arc) == Status::Ok);
            ++decoded;
        }
        std::printf("PLAYER.DAT: %zu sampled LZ entries decoded and checked\n", decoded);
        CHECK(decoded > 0);
    }
    std::printf(g_fail ? "%d check(s) failed\n" : "game media tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
