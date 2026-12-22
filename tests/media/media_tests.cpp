// sr_media unit tests. All inputs are synthetic and built here; no game files are needed.
#include "media/adx.h"
#include "media/dtpk.h"
#include "media/pack_dat.h"
#include "media/probe.h"
#include "media/sr_archive.h"
#include "media/sr_lz.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace sr::media;
using Bytes = std::vector<std::uint8_t>;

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

// ---------------------------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------------------------
static void put32le(Bytes& b, std::size_t at, std::uint32_t v)
{
    if (b.size() < at + 4)
        b.resize(at + 4);
    for (int i = 0; i < 4; ++i)
        b[at + i] = std::uint8_t(v >> (8 * i));
}
static void put16le(Bytes& b, std::size_t at, std::uint16_t v)
{
    if (b.size() < at + 2)
        b.resize(at + 2);
    b[at] = std::uint8_t(v);
    b[at + 1] = std::uint8_t(v >> 8);
}
static void put32be(Bytes& b, std::size_t at, std::uint32_t v)
{
    if (b.size() < at + 4)
        b.resize(at + 4);
    for (int i = 0; i < 4; ++i)
        b[at + i] = std::uint8_t(v >> (24 - 8 * i));
}
static void put16be(Bytes& b, std::size_t at, std::uint16_t v)
{
    if (b.size() < at + 2)
        b.resize(at + 2);
    b[at] = std::uint8_t(v >> 8);
    b[at + 1] = std::uint8_t(v);
}
static void putStr(Bytes& b, std::size_t at, const char* s)
{
    const std::size_t n = std::strlen(s);
    if (b.size() < at + n)
        b.resize(at + n);
    std::memcpy(b.data() + at, s, n);
}

struct BitWriter
{
    Bytes out;
    unsigned used = 0; // bits used in the last byte
    void put(std::uint32_t v, unsigned bits)
    {
        for (unsigned i = bits; i-- > 0;)
        {
            if (used == 0)
                out.push_back(0);
            if ((v >> i) & 1)
                out.back() |= std::uint8_t(0x80 >> used);
            used = (used + 1) & 7;
        }
    }
};

static Bytes lzHeader(unsigned n, std::uint32_t size)
{
    Bytes h(kLzHeaderSize, 0);
    put32le(h, 0, 0x80000000u | n);
    put32le(h, 4, size);
    return h;
}

// Test-only greedy encoder for the .DAT LZ format (literal = N bytes, match = N-byte offset/length).
static Bytes lzEncode(const Bytes& src, unsigned n)
{
    const std::size_t maxField = n == 1 ? 0xFF : 0xFFFF;
    const std::size_t maxWindow = n == 1 ? 0xFF : 0x400; // keeps the test fast, still > 8-bit range
    BitWriter bw;
    std::size_t i = 0;
    while (i < src.size())
    {
        std::size_t bestLen = 0, bestOff = 0;
        const std::size_t window = std::min(i, maxWindow);
        for (std::size_t off = 1; off <= window; ++off)
        {
            std::size_t len = 0;
            while (i + len < src.size() && len < maxField && src[i + len] == src[i + len - off])
                ++len;
            if (len > bestLen)
            {
                bestLen = len;
                bestOff = off;
            }
        }
        bestLen -= bestLen % n; // keep the output count a multiple of N (no literal overshoot)
        const bool tailNeedsMatch = src.size() - i < n;
        if (bestLen >= 2 * n + 1 || (tailNeedsMatch && bestLen >= src.size() - i))
        {
            bw.put(1, 1);
            for (unsigned k = 0; k < n; ++k)
                bw.put(std::uint32_t(bestOff >> (8 * k)) & 0xFF, 8);
            for (unsigned k = 0; k < n; ++k)
                bw.put(std::uint32_t(bestLen >> (8 * k)) & 0xFF, 8);
            i += bestLen;
        }
        else
        {
            bw.put(0, 1);
            for (unsigned k = 0; k < n; ++k)
                bw.put(i + k < src.size() ? src[i + k] : 0, 8);
            i += n;
        }
    }
    Bytes block = lzHeader(n, std::uint32_t(src.size()));
    block.insert(block.end(), bw.out.begin(), bw.out.end());
    return block;
}

static Bytes sampleData(std::size_t size, std::uint32_t seed)
{
    Bytes b(size);
    std::uint32_t x = seed;
    for (std::size_t i = 0; i < size; ++i)
    {
        x = x * 1103515245u + 12345u;
        // Mix of runs and noise so both token kinds occur.
        b[i] = (i / 37) % 3 == 0 ? std::uint8_t(i / 37) : std::uint8_t(x >> 24);
    }
    return b;
}

// ---------------------------------------------------------------------------------------------
// LZ block
// ---------------------------------------------------------------------------------------------
static void testLzHandStream()
{
    // 0 'A' | 0 'B' | 1 off=2 len=4  -> "ABABAB" (bit layout worked out by hand in the docs).
    Bytes block = lzHeader(1, 6);
    const std::uint8_t stream[] = {0x20, 0x90, 0xA0, 0x40, 0x80};
    block.insert(block.end(), std::begin(stream), std::end(stream));
    block.insert(block.end(), {0xEE, 0xEE}); // trailing padding must not be consumed
    Bytes out;
    LzResult r;
    CHECK(lzDecodeBlock(block, out, &r) == Status::Ok);
    CHECK(std::string(out.begin(), out.end()) == "ABABAB");
    CHECK(r.consumed == kLzHeaderSize + 5);
    CHECK(r.overshoot == 0);

    // Same stream with a declared size of 3: the match overshoots and is clipped.
    put32le(block, 4, 3);
    CHECK(lzDecodeBlock(block, out, &r) == Status::Ok);
    CHECK(std::string(out.begin(), out.end()) == "ABA");
    CHECK(r.overshoot == 3);

    // BitWriter agrees with the hand-assembled bytes.
    BitWriter bw;
    bw.put(0, 1); bw.put('A', 8); bw.put(0, 1); bw.put('B', 8); bw.put(1, 1); bw.put(2, 8); bw.put(4, 8);
    CHECK(bw.out == Bytes(std::begin(stream), std::end(stream)));
}

static void testLzRoundTrip()
{
    for (unsigned n : {1u, 2u})
    {
        const Bytes src = sampleData(n == 1 ? 3001 : 4000, 7 + n);
        const Bytes block = lzEncode(src, n);
        CHECK(block.size() < src.size() + kLzHeaderSize); // runs must compress
        Bytes out;
        LzResult r;
        CHECK(lzDecodeBlock(block, out, &r) == Status::Ok);
        CHECK(out == src);
        CHECK(r.consumed == block.size());
        CHECK(r.overshoot == 0);
        // Every truncation point fails cleanly.
        for (std::size_t cut = kLzHeaderSize; cut < block.size(); cut += 97)
            CHECK(lzDecodeBlock(ByteView(block.data(), cut), out, &r) == Status::Truncated);
    }
}

static void testLzMalformed()
{
    Bytes out;
    LzBlockHeader h;
    Bytes block = lzHeader(1, 4);
    BitWriter bw;
    bw.put(1, 1); bw.put(5, 8); bw.put(1, 8); // match before any output
    block.insert(block.end(), bw.out.begin(), bw.out.end());
    CHECK(lzDecodeBlock(block, out) == Status::Corrupt);

    CHECK(parseLzHeader(lzHeader(3, 4), h) == Status::Unsupported);
    CHECK(parseLzHeader(lzHeader(0, 4), h) == Status::Unsupported);
    CHECK(parseLzHeader(lzHeader(1, 0), h) == Status::Corrupt);
    CHECK(parseLzHeader(lzHeader(1, std::uint32_t(kMaxDecodedSize + 1)), h) == Status::TooLarge);
    Bytes reserved = lzHeader(1, 4);
    reserved[0x20] = 1;
    CHECK(parseLzHeader(reserved, h) == Status::BadMagic);
    Bytes raw = lzHeader(1, 4);
    raw[3] = 0x00; // bit31 clear -> not an LZ block
    CHECK(parseLzHeader(raw, h) == Status::BadMagic);
    CHECK(parseLzHeader(ByteView(), h) == Status::Truncated);
    CHECK(lzDecodeBlock(lzHeader(1, 4), out) == Status::Truncated); // header only
}

// ---------------------------------------------------------------------------------------------
// Probe
// ---------------------------------------------------------------------------------------------
static Bytes makeAdx(std::uint8_t encoding, std::uint8_t channels, std::uint32_t rate, std::uint32_t samples,
                     std::uint16_t copyrightOffset = 0x20, std::uint8_t version = 4, std::uint8_t flags = 0)
{
    Bytes b(copyrightOffset + 4, 0);
    put16be(b, 0, 0x8000);
    put16be(b, 2, copyrightOffset);
    b[4] = encoding;
    b[5] = 18;
    b[6] = 4;
    b[7] = channels;
    put32be(b, 8, rate);
    put32be(b, 0x0C, samples);
    put16be(b, 0x10, 500);
    b[0x12] = version;
    b[0x13] = flags;
    putStr(b, copyrightOffset - 2u, "(c)CRI");
    return b;
}

static void testProbe()
{
    CHECK(probe(lzHeader(1, 16)) == Format::PackDat);
    CHECK(probeEntry(lzHeader(1, 16)) == Format::LzBlock);
    Bytes dtpk(0x100, 0);
    putStr(dtpk, 0, "ps2_DTPK");
    CHECK(probe(dtpk) == Format::DtpkBank);
    Bytes ps = {0x00, 0x00, 0x01, 0xBA, 0x44};
    ps.resize(0x800, 0);
    CHECK(probe(ps) == Format::MpegPs);
    putStr(ps, 0x40, "SofdecStream");
    CHECK(probe(ps) == Format::Sfd);
    CHECK(probe(makeAdx(3, 2, 48000, 100)) == Format::Adx);
    CHECK(probe(makeAdx(0x11, 1, 48000, 100)) == Format::Adx); // AHX: recognised, unsupported
    Bytes notAdx = makeAdx(3, 2, 48000, 100);
    notAdx[0x1E] = 'X';
    CHECK(probe(notAdx) == Format::Unknown);
    CHECK(probe(Bytes{'A', 'F', 'S', 0, 1, 0, 0, 0}) == Format::Afs);
    CHECK(probe(Bytes{0x0B, 0x77, 0x12, 0x34, 0x1C, 0x00}) == Format::Ac3);
    CHECK(probe(Bytes{}) == Format::Unknown);
    CHECK(probe(Bytes{1, 2, 3}) == Format::Unknown);
}

// ---------------------------------------------------------------------------------------------
// Nested archive
// ---------------------------------------------------------------------------------------------
static Bytes makeArchive()
{
    // 3 groups with 2, 0, 1 files -> counts at 4..6, pad to 8, ids+unknown 8..19, offsets 20..31.
    Bytes a(32, 0);
    put32le(a, 0, 3);
    a[4] = 2;
    a[5] = 0;
    a[6] = 1;
    put16le(a, 8, 10);
    put16le(a, 10, 11);
    put16le(a, 12, 12);
    put16le(a, 14, 0xAAAA);
    put16le(a, 16, 0xBBBB);
    put16le(a, 18, 0xCCCC);
    put32le(a, 20, 32);
    put32le(a, 24, 0); // empty slot
    put32le(a, 28, 40);
    a.resize(50, 0x5A);
    return a;
}

static void testArchive()
{
    SrArchive arc;
    Bytes a = makeArchive();
    CHECK(parseSrArchive(a, arc) == Status::Ok);
    CHECK(arc.groups.size() == 3 && arc.files.size() == 3);
    CHECK(arc.groups[1].id == 11 && arc.groups[2].unknown == 0xCCCC);
    CHECK(arc.files[0].offset == 32 && arc.files[0].size == 8);
    CHECK(arc.files[1].offset == 0 && arc.files[1].size == 0);
    CHECK(arc.files[2].group == 2 && arc.files[2].size == 10);
    put32le(a, 28, 16); // points into the table
    CHECK(parseSrArchive(a, arc) == Status::Corrupt);
    CHECK(parseSrArchive(ByteView(a.data(), 10), arc) == Status::Truncated);
    Bytes zero(8, 0);
    CHECK(parseSrArchive(zero, arc) == Status::BadMagic);
}

// ---------------------------------------------------------------------------------------------
// Pack + ELF TOC
// ---------------------------------------------------------------------------------------------
struct TestPack
{
    Bytes file;
    PackToc toc;
    std::vector<Bytes> payloads; // decoded contents
};

static TestPack makePack()
{
    TestPack p;
    p.toc.container = "\\Test.dat";
    const Bytes a = sampleData(5000, 1);
    const Bytes b = makeArchive();
    const Bytes c = sampleData(9000, 2);
    const Bytes stored[3] = {lzEncode(a, 1), b, lzEncode(c, 1)};
    p.payloads = {a, b, c};
    const char* names[3] = {"AAA", "BBB", "CCC"};
    for (int i = 0; i < 3; ++i)
    {
        const std::size_t at = p.file.size();
        p.file.insert(p.file.end(), stored[i].begin(), stored[i].end());
        p.file.resize(std::size_t(sr::media::detail::alignUp(p.file.size(), kPackSector)), 0xCD);
        p.toc.entries.push_back({names[i], std::uint32_t(at / kPackSector), std::uint32_t(stored[i].size()),
                                 std::uint32_t((stored[i].size() + 3) & ~std::size_t(3))});
    }
    return p;
}

static void testPackWithToc()
{
    TestPack p = makePack();
    PackDat pack;
    CHECK(pack.openWithToc(p.file, p.toc) == Status::Ok);
    CHECK(pack.entries().size() == 3);
    CHECK(pack.entries()[0].compressed && !pack.entries()[1].compressed && pack.entries()[2].compressed);
    CHECK(pack.entries()[0].format == Format::LzBlock);
    CHECK(pack.entries()[1].name == "BBB");
    for (std::size_t i = 0; i < 3; ++i)
    {
        Bytes out;
        CHECK(pack.readDecoded(i, out) == Status::Ok);
        CHECK(out == p.payloads[i]);
    }
    ByteView v;
    CHECK(pack.storedBytes(3, v) == Status::OutOfRange);
    Bytes out;
    CHECK(pack.readDecoded(99, out) == Status::OutOfRange);

    PackToc bad = p.toc;
    bad.entries[2].storedSize = std::uint32_t(p.file.size()); // runs past the end
    CHECK(pack.openWithToc(p.file, bad) == Status::Corrupt);
    bad = p.toc;
    bad.entries[1].sector = 0; // overlaps entry 0
    CHECK(pack.openWithToc(p.file, bad) == Status::Corrupt);
    bad = p.toc;
    bad.entries[0].storedSize = 0;
    CHECK(pack.openWithToc(p.file, bad) == Status::Corrupt);
}

static void testPackScan()
{
    TestPack p = makePack();
    PackDat pack;
    CHECK(pack.scan(p.file) == Status::Ok);
    CHECK(pack.entries().size() == 3);
    if (pack.entries().size() == 3)
    {
        CHECK(pack.entries()[0].sizeExact && pack.entries()[0].storedSize == p.toc.entries[0].storedSize);
        CHECK(!pack.entries()[1].sizeExact && !pack.entries()[1].compressed);
        CHECK(pack.entries()[1].offset == std::uint64_t(p.toc.entries[1].sector) * kPackSector);
        CHECK(pack.entries()[1].storedSize ==
              std::uint64_t(p.toc.entries[2].sector - p.toc.entries[1].sector) * kPackSector);
        CHECK(pack.entries()[2].sizeExact && pack.entries()[2].compressed);
        Bytes out;
        CHECK(pack.readDecoded(2, out) == Status::Ok && out == p.payloads[2]);
    }
    // AFS entry: extent from its table (members + name table), then an LZ entry.
    Bytes afs(0x800, 0);
    putStr(afs, 0, "AFS");
    put32le(afs, 4, 2);
    put32le(afs, 8, 0x800);
    put32le(afs, 12, 0x10);
    put32le(afs, 16, 0x1000);
    put32le(afs, 20, 0x20);
    put32le(afs, 24, 0x1800); // name table
    put32le(afs, 28, 0x60);
    afs.resize(0x2000, 0);
    const Bytes lz = lzEncode(sampleData(700, 3), 1);
    afs.insert(afs.end(), lz.begin(), lz.end());
    CHECK(pack.scan(afs) == Status::Ok);
    CHECK(pack.entries().size() == 2);
    if (pack.entries().size() == 2)
    {
        CHECK(pack.entries()[0].format == Format::Afs && pack.entries()[0].sizeExact);
        CHECK(pack.entries()[0].storedSize == 0x1860);
        CHECK(pack.entries()[1].offset == 0x2000 && pack.entries()[1].compressed);
    }
    // Garbage input: no crash, everything reported as raw.
    Bytes junk(0x2000, 0x77);
    CHECK(pack.scan(junk) == Status::Ok);
    CHECK(pack.entries().size() == 1 && !pack.entries()[0].sizeExact);
    CHECK(pack.scan(ByteView()) == Status::Ok && pack.entries().empty());
}

static Bytes makeElf(const TestPack& p)
{
    const std::uint32_t segOff = 0x80, vaddr = 0x100000;
    Bytes e(0x80, 0);
    e[0] = 0x7F; e[1] = 'E'; e[2] = 'L'; e[3] = 'F'; e[4] = 1; e[5] = 1; e[6] = 1;
    put32le(e, 0x1C, 0x34);   // e_phoff
    put16le(e, 0x2A, 0x20);   // e_phentsize
    put16le(e, 0x2C, 1);      // e_phnum
    // Segment contents: strings then the table, then a stray pointer to the container name.
    Bytes seg;
    auto addStr = [&](const std::string& s) {
        const std::uint32_t at = std::uint32_t(seg.size());
        seg.insert(seg.end(), s.begin(), s.end());
        seg.push_back(0);
        while (seg.size() % 8)
            seg.push_back(0);
        return vaddr + at;
    };
    const std::uint32_t contVa = addStr(p.toc.container);
    std::vector<std::uint32_t> nameVa;
    for (const auto& t : p.toc.entries)
        nameVa.push_back(addStr(t.name));
    while (seg.size() % 16)
        seg.push_back(0);
    auto addRec = [&](std::uint32_t va, const PackTocEntry& t) {
        const std::size_t at = seg.size();
        put32le(seg, at, va);
        put32le(seg, at + 4, t.storedSize << 4);
        put32le(seg, at + 8, t.sector);
        put32le(seg, at + 12, t.sizeRounded);
    };
    addRec(contVa, p.toc.entries[0]);
    for (std::size_t i = 0; i < p.toc.entries.size(); ++i)
        addRec(nameVa[i], p.toc.entries[i]);
    seg.resize(seg.size() + 16, 0); // terminator
    put32le(seg, seg.size(), contVa); // stray pointer, not a table
    put32le(seg, seg.size(), 0x1234);
    seg.resize(seg.size() + 16, 0);
    // Program header.
    put32le(e, 0x34, 1);
    put32le(e, 0x38, segOff);
    put32le(e, 0x3C, vaddr);
    put32le(e, 0x40, vaddr);
    put32le(e, 0x44, std::uint32_t(seg.size()));
    put32le(e, 0x48, std::uint32_t(seg.size()));
    e.insert(e.end(), seg.begin(), seg.end());
    return e;
}

static void testElfToc()
{
    TestPack p = makePack();
    const Bytes elf = makeElf(p);
    std::vector<PackToc> tocs;
    CHECK(extractPackTocs(elf, tocs) == Status::Ok);
    CHECK(tocs.size() == 1);
    if (tocs.size() == 1)
    {
        CHECK(tocs[0].container == "\\Test.dat");
        CHECK(tocs[0].entries.size() == 3);
        for (std::size_t i = 0; i < 3 && i < tocs[0].entries.size(); ++i)
        {
            CHECK(tocs[0].entries[i].name == p.toc.entries[i].name);
            CHECK(tocs[0].entries[i].sector == p.toc.entries[i].sector);
            CHECK(tocs[0].entries[i].storedSize == p.toc.entries[i].storedSize);
        }
        CHECK(findPackToc(tocs, "some/dir/TEST.DAT") == &tocs[0]);
        CHECK(findPackToc(tocs, "OTHER.DAT") == nullptr);
        PackDat pack;
        CHECK(pack.openWithToc(p.file, tocs[0]) == Status::Ok);
    }
    CHECK(extractPackTocs(p.file, tocs) == Status::BadMagic);
    Bytes cut(elf.begin(), elf.begin() + 0x40); // program header table missing
    CHECK(extractPackTocs(cut, tocs) == Status::BadMagic);
}

// ---------------------------------------------------------------------------------------------
// ADX
// ---------------------------------------------------------------------------------------------
static void addFrame(Bytes& b, std::uint16_t scale, const std::vector<int>& nibbles)
{
    const std::size_t at = b.size();
    b.resize(at + 18, 0);
    put16be(b, at, scale);
    for (std::size_t i = 0; i < nibbles.size() && i < 32; ++i)
    {
        const std::uint8_t v = std::uint8_t(nibbles[i] & 0xF);
        b[at + 2 + i / 2] |= (i & 1) ? v : std::uint8_t(v << 4);
    }
}

// Straight re-statement of the decoding formula, used to cross-check longer runs.
static std::vector<std::int16_t> refDecode(const std::vector<std::pair<int, std::vector<int>>>& frames, int c1,
                                           int c2)
{
    std::vector<std::int16_t> out;
    int h1 = 0, h2 = 0;
    for (const auto& [scale, nib] : frames)
        for (int i = 0; i < 32; ++i)
        {
            const int n = i < int(nib.size()) ? nib[i] : 0;
            int s = n * scale + ((c1 * h1 + c2 * h2) >> 12);
            s = s < -32768 ? -32768 : (s > 32767 ? 32767 : s);
            h2 = h1;
            h1 = s;
            out.push_back(std::int16_t(s));
        }
    return out;
}

static void testAdxCoefficients()
{
    std::int16_t c1, c2;
    adxCoefficients(500, 44100, c1, c2);
    CHECK(c1 == 7334 && c2 == -3283);
    adxCoefficients(500, 48000, c1, c2);
    CHECK(c1 == 7400 && c2 == -3342);
    adxCoefficients(500, 22050, c1, c2);
    CHECK(c1 == 6569 && c2 == -2634);
    adxCoefficients(500, 0, c1, c2);
    CHECK(c1 == 0 && c2 == 0);
}

static void testAdxStandard()
{
    Bytes adx = makeAdx(3, 1, 44100, 64);
    // Frame 1: scale 0x0FFF -> step 4096, a single +1 impulse; frame 2: mixed nibbles.
    std::vector<int> f1(32, 0);
    f1[0] = 1;
    std::vector<int> f2 = {7, -8, 3, -1, 0, 2, -5, 6};
    addFrame(adx, 0x0FFF, f1);
    addFrame(adx, 0x00FF, f2);
    std::vector<std::int16_t> pcm;
    AdxHeader h;
    AdxDecodeInfo info;
    CHECK(decodeAdx(adx, pcm, &h, &info) == Status::Ok);
    CHECK(h.coef1 == 7334 && h.coef2 == -3283 && h.dataOffset == 0x24 && !h.loop.present);
    CHECK(pcm.size() == 64 && info.framesDecoded == 2);
    // Worked by hand: s0 = 1*4096; s1 = 7334*4096>>12 = 7334; s2 = (7334*7334 - 3283*4096) >> 12.
    CHECK(pcm.size() > 2 && pcm[0] == 4096 && pcm[1] == 7334 && pcm[2] == 9848);
    const auto ref = refDecode({{0x1000, f1}, {0x100, f2}}, 7334, -3283);
    CHECK(pcm == ref);

    // Partial frame at the end: total 40 samples -> 40 outputs.
    put32be(adx, 0x0C, 40);
    CHECK(decodeAdx(adx, pcm) == Status::Ok && pcm.size() == 40);
    // Data shorter than total samples: Truncated, partial PCM kept.
    put32be(adx, 0x0C, 96);
    CHECK(decodeAdx(adx, pcm) == Status::Truncated && pcm.size() == 64);
    // End-of-stream marker frame before the declared total.
    addFrame(adx, 0x8001, {});
    CHECK(decodeAdx(adx, pcm) == Status::Truncated && pcm.size() == 64);
}

static void testAdxClampAndStereo()
{
    Bytes adx = makeAdx(3, 2, 22050, 32);
    addFrame(adx, 0x7FFF, std::vector<int>(32, 7));  // left: saturates
    addFrame(adx, 0x0000, std::vector<int>(32, -1)); // right: step 1
    std::vector<std::int16_t> pcm;
    CHECK(decodeAdx(adx, pcm) == Status::Ok);
    CHECK(pcm.size() == 64);
    CHECK(pcm.size() == 64 && pcm[0] == 32767 && pcm[62] == 32767);
    const auto right = refDecode({{1, std::vector<int>(32, -1)}}, 6569, -2634);
    bool rightOk = pcm.size() == 64;
    for (std::size_t i = 0; rightOk && i < 32; ++i)
        rightOk = pcm[2 * i + 1] == right[i];
    CHECK(rightOk);
}

static void testAdxExponential()
{
    Bytes adx = makeAdx(4, 1, 48000, 32);
    std::vector<int> f(32, 0);
    f[0] = -1;
    addFrame(adx, 2, f); // step = 1 << (12 - 2) = 1024
    std::vector<std::int16_t> pcm;
    CHECK(decodeAdx(adx, pcm) == Status::Ok);
    CHECK(pcm.size() == 32 && pcm[0] == -1024);
    const auto ref = refDecode({{1024, f}}, 7400, -3342);
    CHECK(pcm == ref);
}

static void testAdxHeaderVariants()
{
    AdxHeader h;
    // v3 loop info needs copyright offset >= 0x2E.
    Bytes v3 = makeAdx(3, 1, 44100, 1000, 0x32, 3);
    put32be(v3, 0x18, 1);
    put32be(v3, 0x1C, 100);
    put32be(v3, 0x20, 0x100);
    put32be(v3, 0x24, 900);
    put32be(v3, 0x28, 0x800);
    CHECK(parseAdxHeader(v3, h) == Status::Ok);
    CHECK(h.loop.present && h.loop.enabled && h.loop.startSample == 100 && h.loop.endSample == 900 &&
          h.loop.startByte == 0x100 && h.loop.endByte == 0x800);
    // v4 loop info at 0x24.., needs copyright offset >= 0x3A.
    Bytes v4 = makeAdx(3, 2, 48000, 1000, 0x3C, 4);
    put32be(v4, 0x24, 1);
    put32be(v4, 0x28, 32);
    put32be(v4, 0x30, 640);
    CHECK(parseAdxHeader(v4, h) == Status::Ok);
    CHECK(h.loop.present && h.loop.enabled && h.loop.startSample == 32 && h.loop.endSample == 640);
    Bytes shortV4 = makeAdx(3, 2, 48000, 1000, 0x24, 4); // the layout used on the disc: no loop fields
    CHECK(parseAdxHeader(shortV4, h) == Status::Ok && !h.loop.present);

    CHECK(parseAdxHeader(makeAdx(0x11, 1, 44100, 10), h) == Status::Unsupported);  // AHX
    CHECK(parseAdxHeader(makeAdx(2, 1, 44100, 10), h) == Status::Unsupported);     // fixed coefs
    CHECK(parseAdxHeader(makeAdx(3, 1, 44100, 10, 0x20, 4, 9), h) == Status::Unsupported); // encrypted
    CHECK(parseAdxHeader(makeAdx(3, 0, 44100, 10), h) == Status::Corrupt);
    Bytes bad = makeAdx(3, 1, 44100, 10);
    bad[0] = 0x81;
    CHECK(parseAdxHeader(bad, h) == Status::BadMagic);
    CHECK(parseAdxHeader(ByteView(bad.data(), 8), h) == Status::BadMagic);
    Bytes cut = makeAdx(3, 1, 44100, 10);
    CHECK(parseAdxHeader(ByteView(cut.data(), 0x16), h) == Status::Truncated);
    std::vector<std::int16_t> pcm;
    Bytes huge = makeAdx(3, 8, 44100, 0xFFFFFFF0u);
    CHECK(decodeAdx(huge, pcm) == Status::TooLarge && pcm.empty());
}

// ---------------------------------------------------------------------------------------------
// DTPK + PS-ADPCM
// ---------------------------------------------------------------------------------------------
static Bytes makeDtpk()
{
    Bytes b(0x1000, 0);
    putStr(b, 0, "ps2_DTPK");
    put32le(b, 0x08, 0x4802);
    put32le(b, 0x0C, 0x1000);
    put32le(b, 0x10, 0x100);
    put32le(b, 0x18, 0x40);
    put32le(b, 0x1C, 0x800);
    putStr(b, 0x60, "ps2_TBLD");
    put32le(b, 0x68, 0x4802);
    put32le(b, 0x6C, 0x90);
    put32le(b, 0x98 + 4 * 8, 0xC0);
    put32le(b, 0x98 + 4 * 9, 0xE4);
    put32le(b, 0xC0, 1); // last index -> 2 samples
    auto rec = [&](std::size_t at, std::uint32_t off, std::uint16_t flags, std::uint16_t rate, std::uint32_t size) {
        put32le(b, at, off);
        put16le(b, at + 8, flags);
        put16le(b, at + 10, rate);
        put32le(b, at + 12, size);
    };
    rec(0xC4, 0x00, 0x4, 22050, 0x20);
    rec(0xD4, 0x20, 0x0, 44100, 0x20);
    putStr(b, 0x800, "ps2_VAGD");
    put32le(b, 0x808, 0x4802);
    put32le(b, 0x80C, 0x40);
    // Sample 0 frame A: filter 0 shift 0, first nibble +1 -> 4096; frame B: filter 1, zeros, end flag.
    b[0x820] = 0x00;
    b[0x822] = 0x01;
    b[0x830] = 0x10;
    b[0x831] = 0x01;
    return b;
}

static void testDtpk()
{
    Bytes bank = makeDtpk();
    DtpkBank info;
    CHECK(parseDtpkBank(bank, info) == Status::Ok);
    CHECK(info.samples.size() == 2 && info.vagdOffset == 0x800 && info.payloadOffset() == 0x820);
    CHECK(info.samples.size() == 2 && info.samples[0].looped() && !info.samples[1].looped());
    CHECK(info.samples.size() == 2 && info.samples[1].sampleRate == 44100);
    ByteView data;
    CHECK(dtpkSampleData(bank, info, 0, data) == Status::Ok && data.size() == 0x20);
    CHECK(dtpkSampleData(bank, info, 2, data) == Status::OutOfRange);
    dtpkSampleData(bank, info, 0, data);
    std::vector<std::int16_t> pcm;
    CHECK(decodePsAdpcm(data, pcm) == Status::Ok);
    CHECK(pcm.size() == 56);
    if (pcm.size() == 56)
    {
        CHECK(pcm[0] == 4096 && pcm[1] == 0 && pcm[27] == 0);
        // Frame B, filter 1 (60/64): history (0, 0) at its start -> stays 0.
        CHECK(pcm[28] == 0);
    }
    // Stop at the end flag: a third frame after it is ignored.
    Bytes three(data.begin(), data.end());
    three.resize(48, 0x11);
    CHECK(decodePsAdpcm(three, pcm) == Status::Ok && pcm.size() == 56);
    CHECK(decodePsAdpcm(three, pcm, false) == Status::Ok && pcm.size() == 84);
    // Filter prediction: impulse then filter-1 frame decays as 4096*60/64...
    Bytes pred(32, 0);
    pred[0] = 0x00;
    pred[2 + 13] = 0x10; // last nibble of frame 0 (index 27) = +1 -> 4096
    pred[16] = 0x10;     // frame 1: filter 1, shift 0, zero nibbles
    CHECK(decodePsAdpcm(pred, pcm, false) == Status::Ok && pcm.size() == 56);
    if (pcm.size() == 56)
        CHECK(pcm[27] == 4096 && pcm[28] == ((4096 * 60 + 32) >> 6) && pcm[29] == ((pcm[28] * 60 + 32) >> 6));
    CHECK(decodePsAdpcm(ByteView(pred.data(), 17), pcm) == Status::Corrupt);
    pred[0] = 0x50; // filter 5 invalid
    CHECK(decodePsAdpcm(pred, pcm) == Status::Corrupt);

    Bytes bad = bank;
    put32le(bad, 0xD4, 0x30); // sample 1 runs past the VAGD payload
    CHECK(parseDtpkBank(bad, info) == Status::Corrupt);
    bad = bank;
    put32le(bad, 0x98 + 4 * 2, 0x900); // section beyond the header area
    CHECK(parseDtpkBank(bad, info) == Status::Corrupt);
    bad = bank;
    bad[0x800] = 'x';
    CHECK(parseDtpkBank(bad, info) == Status::Corrupt);
    CHECK(parseDtpkBank(ByteView(bank.data(), 0x900), info) == Status::Truncated);
    CHECK(parseDtpkBank(makeArchive(), info) == Status::BadMagic);
}

int main()
{
    testLzHandStream();
    testLzRoundTrip();
    testLzMalformed();
    testProbe();
    testArchive();
    testPackWithToc();
    testPackScan();
    testElfToc();
    testAdxCoefficients();
    testAdxStandard();
    testAdxClampAndStereo();
    testAdxExponential();
    testAdxHeaderVariants();
    testDtpk();
    std::printf(g_fail ? "%d check(s) failed\n" : "all media tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
