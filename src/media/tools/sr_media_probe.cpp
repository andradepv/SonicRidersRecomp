// sr_media_probe: inspect Sonic Riders (PS2) media files from the user's own disc.
//
//   sr_media_probe <file> [--list] [--verify] [--elf <SLUS_213.31>] [--scan]
//                  [--extract-entry N] [--out <dir>] [--raw] [--wav]
//
// Writes files only for --extract-entry / --wav, and only below --out (default
// build/media-extract relative to the current directory). Refuses to write into the
// project's src/, config/, docs/, tests/ or game/ folders.
#include "media/adx.h"
#include "media/dtpk.h"
#include "media/mapped_file.h"
#include "media/pack_dat.h"
#include "media/probe.h"
#include "media/sr_archive.h"
#include "media/sr_lz.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace sr::media;

namespace {

struct Options
{
    fs::path file;
    std::optional<fs::path> elf;
    fs::path out = fs::path("build") / "media-extract";
    bool list = false, verify = false, scan = false, raw = false, wav = false;
    long long extract = -1;
};

int usage()
{
    std::fprintf(stderr,
                 "usage: sr_media_probe <file> [--list] [--verify] [--elf <SLUS_213.31>] [--scan]\n"
                 "                      [--extract-entry N] [--out <dir>] [--raw] [--wav]\n"
                 "  --list           list pack entries (TOC from the boot ELF, else heuristic scan)\n"
                 "  --verify         decode/parse every entry and report failures\n"
                 "  --elf <path>     boot ELF holding the pack TOCs (default: SLUS_213.31 next to <file>)\n"
                 "  --scan           ignore the ELF and walk the pack heuristically\n"
                 "  --extract-entry  write entry N (decoded; --raw = stored bytes) below --out\n"
                 "  --out <dir>      output folder (default build/media-extract)\n"
                 "  --wav            also write ADX / DTPK samples as 16-bit WAV below --out\n");
    return 2;
}

bool parseArgs(int argc, char** argv, Options& o)
{
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        auto next = [&](const char* what) -> const char* {
            if (i + 1 >= argc)
            {
                std::fprintf(stderr, "missing value for %s\n", what);
                return nullptr;
            }
            return argv[++i];
        };
        if (a == "--list")
            o.list = true;
        else if (a == "--verify")
            o.verify = true;
        else if (a == "--scan")
            o.scan = true;
        else if (a == "--raw")
            o.raw = true;
        else if (a == "--wav")
            o.wav = true;
        else if (a == "--elf")
        {
            const char* v = next("--elf");
            if (!v)
                return false;
            o.elf = fs::path(v);
        }
        else if (a == "--out")
        {
            const char* v = next("--out");
            if (!v)
                return false;
            o.out = fs::path(v);
        }
        else if (a == "--extract-entry")
        {
            const char* v = next("--extract-entry");
            if (!v)
                return false;
            char* end = nullptr;
            o.extract = std::strtoll(v, &end, 10);
            if (!end || *end || o.extract < 0)
            {
                std::fprintf(stderr, "bad entry index '%s'\n", v);
                return false;
            }
        }
        else if (!a.empty() && a[0] == '-')
        {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            return false;
        }
        else if (o.file.empty())
            o.file = fs::path(a);
        else
            return false;
    }
    return !o.file.empty();
}

// True if `p` lies in <project>/{src,config,docs,tests,game} (a project = folder with CMakeLists.txt).
bool forbiddenOutput(const fs::path& p)
{
    std::error_code ec;
    fs::path abs = fs::weakly_canonical(fs::absolute(p, ec), ec);
    for (fs::path cur = abs; cur.has_relative_path(); cur = cur.parent_path())
    {
        const std::string leaf = cur.filename().string();
        if ((leaf == "src" || leaf == "config" || leaf == "docs" || leaf == "tests" || leaf == "game") &&
            fs::exists(cur.parent_path() / "CMakeLists.txt", ec))
            return true;
        if (cur == cur.parent_path())
            break;
    }
    return false;
}

bool prepareOut(const fs::path& dir)
{
    if (forbiddenOutput(dir))
    {
        std::fprintf(stderr, "refusing to write into %s (project source/config/docs/tests/game folder)\n",
                     dir.string().c_str());
        return false;
    }
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
    {
        std::fprintf(stderr, "cannot create %s: %s\n", dir.string().c_str(), ec.message().c_str());
        return false;
    }
    return true;
}

bool writeFile(const fs::path& path, const void* data, std::size_t size)
{
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f.write(static_cast<const char*>(data), std::streamsize(size)))
    {
        std::fprintf(stderr, "write failed: %s\n", path.string().c_str());
        return false;
    }
    std::printf("wrote %s (%zu bytes)\n", path.string().c_str(), size);
    return true;
}

bool writeWav(const fs::path& path, const std::vector<std::int16_t>& pcm, unsigned channels, unsigned rate)
{
    std::vector<std::uint8_t> b;
    auto u32 = [&](std::uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back(std::uint8_t(v >> (8 * i))); };
    auto u16 = [&](std::uint16_t v) { b.push_back(std::uint8_t(v)); b.push_back(std::uint8_t(v >> 8)); };
    const std::uint32_t dataBytes = std::uint32_t(pcm.size() * 2);
    b.insert(b.end(), {'R', 'I', 'F', 'F'});
    u32(36 + dataBytes);
    b.insert(b.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    u32(16);
    u16(1);
    u16(std::uint16_t(channels));
    u32(rate);
    u32(rate * channels * 2);
    u16(std::uint16_t(channels * 2));
    u16(16);
    b.insert(b.end(), {'d', 'a', 't', 'a'});
    u32(dataBytes);
    for (std::int16_t s : pcm)
        u16(std::uint16_t(s));
    return writeFile(path, b.data(), b.size());
}

std::string safeName(std::string s)
{
    for (char& c : s)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-'))
            c = '_';
    return s;
}

void printAdx(const AdxHeader& h, Status s)
{
    std::printf("adx: %s encoding=%u block=%u bits=%u channels=%u rate=%u samples=%u highpass=%u version=%u "
                "flags=0x%02x coef=(%d,%d)",
                std::string(statusName(s)).c_str(), h.encoding, h.blockSize, h.bitDepth, h.channels, h.sampleRate,
                h.totalSamples, h.highpassHz, h.version, h.flags, h.coef1, h.coef2);
    if (h.loop.present)
        std::printf(" loop=%s [%u..%u]", h.loop.enabled ? "on" : "off", h.loop.startSample, h.loop.endSample);
    std::printf("\n");
}

bool wavFromAdx(ByteView bytes, const fs::path& dir, const std::string& stem)
{
    std::vector<std::int16_t> pcm;
    AdxHeader h;
    const Status s = decodeAdx(bytes, pcm, &h);
    if (s != Status::Ok && pcm.empty())
    {
        std::fprintf(stderr, "adx decode failed: %s\n", std::string(statusName(s)).c_str());
        return false;
    }
    if (s != Status::Ok)
        std::fprintf(stderr, "adx decode: %s (partial output kept)\n", std::string(statusName(s)).c_str());
    return writeWav(dir / (stem + ".wav"), pcm, h.channels, h.sampleRate);
}

bool wavFromDtpk(ByteView bytes, const fs::path& dir, const std::string& stem)
{
    DtpkBank bank;
    if (Status s = parseDtpkBank(bytes, bank); s != Status::Ok)
    {
        std::fprintf(stderr, "dtpk parse failed: %s\n", std::string(statusName(s)).c_str());
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < bank.samples.size(); ++i)
    {
        ByteView data;
        std::vector<std::int16_t> pcm;
        if (dtpkSampleData(bytes, bank, i, data) != Status::Ok || decodePsAdpcm(data, pcm) != Status::Ok)
        {
            std::fprintf(stderr, "sample %zu: decode failed\n", i);
            ok = false;
            continue;
        }
        char suffix[32];
        std::snprintf(suffix, sizeof suffix, "_s%03zu", i);
        ok &= writeWav(dir / (stem + suffix + ".wav"), pcm, 1, bank.samples[i].sampleRate);
    }
    return ok;
}

std::string entryInfo(const PackDat& pack, std::size_t i)
{
    const PackEntry& e = pack.entries()[i];
    ByteView stored;
    pack.storedBytes(i, stored);
    std::string extra;
    if (e.format == Format::DtpkBank)
    {
        DtpkBank b;
        const Status s = parseDtpkBank(stored, b);
        extra = s == Status::Ok ? " samples=" + std::to_string(b.samples.size()) : " dtpk:" + std::string(statusName(s));
    }
    else if (e.format == Format::Adx)
    {
        AdxHeader h;
        const Status s = parseAdxHeader(stored, h);
        extra = " ch=" + std::to_string(h.channels) + " rate=" + std::to_string(h.sampleRate) + " enc=" +
                std::to_string(h.encoding) + (s == Status::Ok ? "" : " (" + std::string(statusName(s)) + ")");
    }
    return extra;
}

int verifyPack(const PackDat& pack, bool tocMode)
{
    std::size_t lzOk = 0, lzBad = 0, rawCount = 0, dtpkOk = 0, dtpkBad = 0, adxOk = 0, adxBad = 0, arcOk = 0,
                arcBad = 0;
    std::vector<std::uint8_t> buf;
    for (std::size_t i = 0; i < pack.entries().size(); ++i)
    {
        const PackEntry& e = pack.entries()[i];
        ByteView stored;
        pack.storedBytes(i, stored);
        if (e.compressed)
        {
            LzResult r;
            const Status s = lzDecodeBlock(stored, buf, &r);
            const bool good = s == Status::Ok && r.overshoot == 0 && buf.size() == e.decodedSize &&
                              (!tocMode || r.consumed == e.storedSize);
            good ? ++lzOk : ++lzBad;
            if (!good)
                std::printf("  entry %zu: lz %s consumed=%zu stored=%llu\n", i, std::string(statusName(s)).c_str(),
                            r.consumed, static_cast<unsigned long long>(e.storedSize));
            SrArchive arc;
            if (good)
                parseSrArchive(buf, arc) == Status::Ok ? ++arcOk : ++arcBad;
            continue;
        }
        ++rawCount;
        if (e.format == Format::DtpkBank)
        {
            DtpkBank b;
            parseDtpkBank(stored, b) == Status::Ok ? ++dtpkOk : ++dtpkBad;
        }
        else if (e.format == Format::Adx)
        {
            AdxHeader h;
            parseAdxHeader(stored, h) == Status::Ok ? ++adxOk : ++adxBad;
        }
        else
        {
            SrArchive arc;
            if (parseSrArchive(stored, arc) == Status::Ok)
                ++arcOk;
        }
    }
    std::printf("verify: lz ok=%zu bad=%zu | raw=%zu (dtpk ok=%zu bad=%zu, adx ok=%zu bad=%zu) | "
                "archive layout ok=%zu, lz-payload not archive=%zu\n",
                lzOk, lzBad, rawCount, dtpkOk, dtpkBad, adxOk, adxBad, arcOk, arcBad);
    return (lzBad || dtpkBad || adxBad) ? 1 : 0;
}

} // namespace

int main(int argc, char** argv)
{
    Options o;
    if (!parseArgs(argc, argv, o))
        return usage();

    MappedFile mf;
    if (mf.open(o.file) != Status::Ok)
    {
        std::fprintf(stderr, "cannot open %s\n", o.file.string().c_str());
        return 1;
    }
    const ByteView bytes = mf.bytes();
    const Format fmt = probe(bytes);
    std::printf("%s: %s, %zu bytes\n", o.file.string().c_str(), std::string(formatName(fmt)).c_str(), bytes.size());

    const bool wantPack = o.list || o.verify || o.extract >= 0;
    const std::string stem = safeName(o.file.filename().string());

    if (fmt == Format::Adx && !wantPack)
    {
        AdxHeader h;
        printAdx(h, parseAdxHeader(bytes, h));
        if (o.wav)
            return prepareOut(o.out) && wavFromAdx(bytes, o.out, stem) ? 0 : 1;
        return 0;
    }
    if (fmt == Format::DtpkBank && !wantPack)
    {
        DtpkBank b;
        const Status s = parseDtpkBank(bytes, b);
        std::printf("dtpk: %s bank_size=%u samples=%zu (file may hold more entries: use --list)\n",
                    std::string(statusName(s)).c_str(), b.bankSize, b.samples.size());
        if (o.wav && s == Status::Ok)
            return prepareOut(o.out) && wavFromDtpk(bytes, o.out, stem) ? 0 : 1;
        return 0;
    }
    if (!wantPack)
        return 0;

    // Pack mode.
    PackDat pack;
    bool tocMode = false;
    if (!o.scan)
    {
        const fs::path elfPath = o.elf ? *o.elf : o.file.parent_path() / "SLUS_213.31";
        MappedFile elf;
        std::vector<PackToc> tocs;
        if (elf.open(elfPath) == Status::Ok && extractPackTocs(elf.bytes(), tocs) == Status::Ok)
        {
            if (const PackToc* toc = findPackToc(tocs, o.file.filename().string()))
            {
                const Status s = pack.openWithToc(bytes, *toc);
                if (s == Status::Ok)
                {
                    tocMode = true;
                    std::printf("toc: %s from %s (%zu entries)\n", toc->container.c_str(), elfPath.string().c_str(),
                                toc->entries.size());
                }
                else
                    std::printf("toc: %s does not match this file (%s); falling back to scan\n",
                                toc->container.c_str(), std::string(statusName(s)).c_str());
            }
            else
                std::printf("toc: no table for %s in %s; using scan\n", o.file.filename().string().c_str(),
                            elfPath.string().c_str());
        }
        else if (o.elf)
            std::printf("toc: cannot read ELF %s; using scan\n", elfPath.string().c_str());
    }
    if (!tocMode && pack.scan(bytes) != Status::Ok)
    {
        std::fprintf(stderr, "scan failed\n");
        return 1;
    }

    std::size_t compressed = 0, inexact = 0;
    for (const PackEntry& e : pack.entries())
    {
        compressed += e.compressed;
        inexact += !e.sizeExact;
    }
    std::printf("entries: %zu (lz=%zu raw=%zu, inexact-size=%zu, mode=%s)\n", pack.entries().size(), compressed,
                pack.entries().size() - compressed, inexact, tocMode ? "elf-toc" : "scan");

    if (o.list)
    {
        std::printf("%5s %10s %10s %3s %10s %-10s %s\n", "index", "offset", "stored", "lz", "decoded", "format",
                    "name");
        for (std::size_t i = 0; i < pack.entries().size(); ++i)
        {
            const PackEntry& e = pack.entries()[i];
            std::printf("%5zu %#10llx %10llu%s %3s %10u %-10s %s%s\n", i, static_cast<unsigned long long>(e.offset),
                        static_cast<unsigned long long>(e.storedSize), e.sizeExact ? " " : "~",
                        e.compressed ? "yes" : "no", e.decodedSize, std::string(formatName(e.format)).c_str(),
                        e.name.c_str(), entryInfo(pack, i).c_str());
        }
    }
    int rc = 0;
    if (o.verify)
        rc |= verifyPack(pack, tocMode);

    if (o.extract >= 0)
    {
        const auto idx = static_cast<std::size_t>(o.extract);
        if (idx >= pack.entries().size())
        {
            std::fprintf(stderr, "entry %zu out of range (0..%zu)\n", idx, pack.entries().size() - 1);
            return 1;
        }
        if (!prepareOut(o.out))
            return 1;
        const PackEntry& e = pack.entries()[idx];
        char prefix[32];
        std::snprintf(prefix, sizeof prefix, "%s_%04zu", stem.c_str(), idx);
        const std::string base = std::string(prefix) + (e.name.empty() ? "" : "_" + safeName(e.name));
        std::vector<std::uint8_t> data;
        ByteView stored;
        pack.storedBytes(idx, stored);
        if (o.raw)
            data.assign(stored.begin(), stored.end());
        else if (Status s = pack.readDecoded(idx, data); s != Status::Ok)
        {
            std::fprintf(stderr, "entry %zu: decode failed (%s)\n", idx, std::string(statusName(s)).c_str());
            return 1;
        }
        if (!writeFile(o.out / (base + (o.raw ? ".stored" : ".bin")), data.data(), data.size()))
            return 1;
        if (o.wav)
        {
            if (e.format == Format::Adx)
                rc |= wavFromAdx(stored, o.out, base) ? 0 : 1;
            else if (e.format == Format::DtpkBank)
                rc |= wavFromDtpk(stored, o.out, base) ? 0 : 1;
            else
                std::printf("--wav: entry %zu is %s, not ADX/DTPK\n", idx, std::string(formatName(e.format)).c_str());
        }
    }
    return rc;
}
