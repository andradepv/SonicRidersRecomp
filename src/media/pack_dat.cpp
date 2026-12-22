#include "media/pack_dat.h"

#include "media/adx.h"
#include "media/sr_lz.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <unordered_set>

namespace sr::media {

using namespace detail;

namespace {

struct Segment
{
    std::uint32_t offset, vaddr, size;
};

bool loadSegments(ByteView elf, std::vector<Segment>& segs)
{
    if (elf.size() < 0x34 || std::memcmp(elf.data(), "\x7F" "ELF", 4) != 0 || elf[4] != 1 || elf[5] != 1)
        return false;
    const std::uint32_t phoff = le32(elf.data() + 0x1C);
    const std::uint16_t phentsize = le16(elf.data() + 0x2A);
    const std::uint16_t phnum = le16(elf.data() + 0x2C);
    if (phentsize < 0x20)
        return false;
    for (unsigned i = 0; i < phnum; ++i)
    {
        const std::size_t ph = std::size_t(phoff) + std::size_t(i) * phentsize;
        if (!fits(elf, ph, 0x20))
            return false;
        if (le32(elf.data() + ph) != 1) // PT_LOAD
            continue;
        Segment s{le32(elf.data() + ph + 4), le32(elf.data() + ph + 8), le32(elf.data() + ph + 16)};
        if (!fits(elf, s.offset, s.size))
            s.size = s.offset < elf.size() ? std::uint32_t(elf.size() - s.offset) : 0;
        if (s.size)
            segs.push_back(s);
    }
    return true;
}

bool vaddrToOffset(const std::vector<Segment>& segs, std::uint32_t va, std::size_t& off)
{
    for (const Segment& s : segs)
        if (va >= s.vaddr && va - s.vaddr < s.size)
        {
            off = s.offset + (va - s.vaddr);
            return true;
        }
    return false;
}

bool offsetToVaddr(const std::vector<Segment>& segs, std::size_t off, std::uint32_t& va)
{
    for (const Segment& s : segs)
        if (off >= s.offset && off - s.offset < s.size)
        {
            va = std::uint32_t(s.vaddr + (off - s.offset));
            return true;
        }
    return false;
}

// Printable NUL-terminated string of 1..31 chars at `off`.
bool readName(ByteView elf, std::size_t off, std::string& out)
{
    out.clear();
    for (std::size_t i = 0; i < 32 && off + i < elf.size(); ++i)
    {
        const std::uint8_t c = elf[off + i];
        if (c == 0)
            return !out.empty();
        if (c <= 32 || c >= 127)
            return false;
        out.push_back(char(c));
    }
    return false;
}

bool iendsWith(std::string_view s, std::string_view suffix)
{
    if (s.size() < suffix.size())
        return false;
    for (std::size_t i = 0; i < suffix.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(s[s.size() - suffix.size() + i])) !=
            std::tolower(static_cast<unsigned char>(suffix[i])))
            return false;
    return true;
}

bool iequals(std::string_view a, std::string_view b)
{
    return a.size() == b.size() && iendsWith(a, b);
}

bool isEntryStart(ByteView rest, std::vector<std::uint8_t>& scratch)
{
    LzBlockHeader lz;
    if (parseLzHeader(rest, lz) == Status::Ok)
    {
        LzResult r;
        return lzDecodeBlock(rest, scratch, &r) == Status::Ok && r.overshoot == 0;
    }
    if (rest.size() >= 8 && std::memcmp(rest.data(), "ps2_DTPK", 8) == 0)
        return true;
    if (rest.size() >= 4 && std::memcmp(rest.data(), "AFS\0", 4) == 0)
        return true;
    AdxHeader adx;
    const Status s = parseAdxHeader(rest, adx);
    return s == Status::Ok || s == Status::Unsupported;
}

// AFS: "AFS\0", u32 count, count x {u32 offset, u32 size}, then {u32 offset, u32 size} of the
// name table. Returns the archive's byte extent (0 if the table is implausible).
std::uint64_t afsExtent(ByteView rest)
{
    if (rest.size() < 16 || std::memcmp(rest.data(), "AFS\0", 4) != 0)
        return 0;
    const std::uint32_t count = le32(rest.data() + 4);
    if (count == 0 || count > 0x100000 || !fits(rest, 8, (std::size_t(count) + 1) * 8))
        return 0;
    std::uint64_t end = 8 + (std::uint64_t(count) + 1) * 8;
    for (std::uint32_t i = 0; i <= count; ++i)
    {
        const std::uint64_t off = le32(rest.data() + 8 + 8 * i), size = le32(rest.data() + 12 + 8 * i);
        if (i == count && (off == 0 || off + size > rest.size()))
            break; // no name table
        if (off + size > rest.size())
            return 0;
        end = std::max(end, off + size);
    }
    return end;
}

void fillPayloadInfo(ByteView stored, PackEntry& e)
{
    LzBlockHeader lz;
    e.compressed = parseLzHeader(stored, lz) == Status::Ok;
    e.decodedSize = e.compressed ? lz.decodedSize : std::uint32_t(stored.size());
    e.format = probeEntry(stored);
}

} // namespace

Status extractPackTocs(ByteView elf, std::vector<PackToc>& out)
{
    out.clear();
    std::vector<Segment> segs;
    if (!loadSegments(elf, segs))
        return Status::BadMagic;

    // 1. Container name strings ("\Xxxx.dat") and their virtual addresses.
    std::unordered_set<std::uint32_t> containerVas;
    std::string name;
    for (std::size_t i = 0; i < elf.size(); ++i)
    {
        if (elf[i] != '\\' || !readName(elf, i, name) || !iendsWith(name, ".dat"))
            continue;
        std::uint32_t va;
        if (offsetToVaddr(segs, i, va))
            containerVas.insert(va);
    }

    // 2. 16-byte records pointing at them, followed by entry records.
    for (const Segment& s : segs)
    {
        for (std::size_t off = s.offset; off + 16 <= std::size_t(s.offset) + s.size; off += 4)
        {
            if (!containerVas.count(le32(elf.data() + off)))
                continue;
            std::size_t nameOff;
            if (!vaddrToOffset(segs, le32(elf.data() + off), nameOff) || !readName(elf, nameOff, name))
                continue;
            PackToc toc;
            toc.container = name;
            for (std::size_t rec = off + 16; fits(elf, rec, 16); rec += 16)
            {
                std::size_t eoff;
                std::string ename;
                if (!vaddrToOffset(segs, le32(elf.data() + rec), eoff) || !readName(elf, eoff, ename) ||
                    ename[0] == '\\')
                    break;
                const std::uint32_t a = le32(elf.data() + rec + 4);
                PackTocEntry e{ename, le32(elf.data() + rec + 8), a >> 4, le32(elf.data() + rec + 12)};
                toc.entries.push_back(std::move(e));
            }
            // Record 0 repeats entry 0's numbers; this rejects stray pointers to the string.
            if (toc.entries.empty() || std::memcmp(elf.data() + off + 4, elf.data() + off + 20, 12) != 0)
                continue;
            auto it = std::find_if(out.begin(), out.end(),
                                   [&](const PackToc& t) { return iequals(t.container, toc.container); });
            if (it == out.end())
                out.push_back(std::move(toc));
            else if (it->entries.size() < toc.entries.size())
                *it = std::move(toc);
        }
    }
    return Status::Ok;
}

const PackToc* findPackToc(const std::vector<PackToc>& tocs, std::string_view fileName)
{
    const std::size_t slash = fileName.find_last_of("/\\");
    if (slash != std::string_view::npos)
        fileName.remove_prefix(slash + 1);
    for (const PackToc& t : tocs)
    {
        std::string_view c = t.container;
        if (!c.empty() && c[0] == '\\')
            c.remove_prefix(1);
        if (iequals(c, fileName))
            return &t;
    }
    return nullptr;
}

Status PackDat::openWithToc(ByteView file, const PackToc& toc)
{
    file_ = {};
    entries_.clear();
    std::vector<PackEntry> list;
    list.reserve(toc.entries.size());
    for (const PackTocEntry& t : toc.entries)
    {
        PackEntry e;
        e.name = t.name;
        e.offset = std::uint64_t(t.sector) * kPackSector;
        e.storedSize = t.storedSize;
        if (!fits(file, std::size_t(e.offset), std::size_t(e.storedSize)) || e.storedSize == 0)
            return Status::Corrupt;
        fillPayloadInfo(file.subspan(std::size_t(e.offset), std::size_t(e.storedSize)), e);
        list.push_back(std::move(e));
    }
    std::vector<const PackEntry*> sorted;
    for (const PackEntry& e : list)
        sorted.push_back(&e);
    std::sort(sorted.begin(), sorted.end(), [](auto* a, auto* b) { return a->offset < b->offset; });
    for (std::size_t i = 1; i < sorted.size(); ++i)
    {
        const PackEntry& p = *sorted[i - 1];
        const PackEntry& c = *sorted[i];
        const bool alias = p.offset == c.offset && p.storedSize == c.storedSize;
        if (!alias && p.offset + p.storedSize > c.offset)
            return Status::Corrupt;
    }
    file_ = file;
    entries_ = std::move(list);
    return Status::Ok;
}

Status PackDat::scan(ByteView file)
{
    file_ = {};
    entries_.clear();
    std::vector<std::uint8_t> scratch;
    std::uint64_t pos = 0;
    while (pos < file.size())
    {
        ByteView rest = file.subspan(std::size_t(pos));
        PackEntry e;
        e.offset = pos;
        std::uint64_t next = 0;
        LzBlockHeader lz;
        LzResult r;
        if (parseLzHeader(rest, lz) == Status::Ok && lzDecodeBlock(rest, scratch, &r) == Status::Ok)
        {
            e.storedSize = r.consumed;
            next = alignUp(pos + r.consumed, kPackSector);
        }
        else if (rest.size() >= 0x60 && std::memcmp(rest.data(), "ps2_DTPK", 8) == 0 &&
                 le32(rest.data() + 0x0C) >= 0x60 && le32(rest.data() + 0x0C) <= rest.size())
        {
            e.storedSize = le32(rest.data() + 0x0C);
            next = alignUp(pos + e.storedSize, kPackSector);
        }
        else if (const std::uint64_t afs = afsExtent(rest); afs != 0)
        {
            e.storedSize = afs; // members (often ADX) are not split off as separate entries
            next = alignUp(pos + afs, kPackSector);
        }
        else
        {
            e.sizeExact = false;
            next = pos + kPackSector;
            while (next < file.size() && !isEntryStart(file.subspan(std::size_t(next)), scratch))
                next += kPackSector;
            next = std::min<std::uint64_t>(next, file.size());
            e.storedSize = next - pos;
        }
        fillPayloadInfo(file.subspan(std::size_t(pos), std::size_t(e.storedSize)), e);
        entries_.push_back(std::move(e));
        pos = next;
    }
    file_ = file;
    return Status::Ok;
}

Status PackDat::storedBytes(std::size_t index, ByteView& out) const
{
    if (index >= entries_.size())
        return Status::OutOfRange;
    const PackEntry& e = entries_[index];
    out = file_.subspan(std::size_t(e.offset), std::size_t(e.storedSize));
    return Status::Ok;
}

Status PackDat::readDecoded(std::size_t index, std::vector<std::uint8_t>& out) const
{
    ByteView stored;
    if (Status s = storedBytes(index, stored); s != Status::Ok)
        return s;
    if (!entries_[index].compressed)
    {
        out.assign(stored.begin(), stored.end());
        return Status::Ok;
    }
    LzResult r;
    if (Status s = lzDecodeBlock(stored, out, &r); s != Status::Ok)
        return s;
    return r.consumed <= stored.size() ? Status::Ok : Status::Corrupt;
}

} // namespace sr::media
