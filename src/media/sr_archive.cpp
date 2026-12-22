#include "media/sr_archive.h"

namespace sr::media {

using namespace detail;

Status parseSrArchive(ByteView d, SrArchive& out)
{
    out = SrArchive{};
    if (d.size() < 4)
        return Status::Truncated;
    const std::uint32_t groups = le32(d.data());
    if (groups == 0 || groups > kSrArchiveMaxGroups)
        return Status::BadMagic;
    const std::size_t countsEnd = std::size_t(alignUp(4u + groups, 4));
    const std::size_t idsEnd = countsEnd + 4u * groups;
    if (!fits(d, 0, idsEnd))
        return Status::Truncated;
    std::size_t total = 0;
    out.groups.resize(groups);
    for (std::uint32_t g = 0; g < groups; ++g)
    {
        out.groups[g].fileCount = d[4 + g];
        out.groups[g].id = le16(d.data() + countsEnd + 2u * g);
        out.groups[g].unknown = le16(d.data() + countsEnd + 2u * groups + 2u * g);
        total += d[4 + g];
    }
    const std::size_t tableEnd = idsEnd + 4u * total;
    if (!fits(d, 0, tableEnd))
        return Status::Truncated;
    out.files.resize(total);
    std::size_t i = 0;
    for (std::uint32_t g = 0; g < groups; ++g)
        for (unsigned k = 0; k < out.groups[g].fileCount; ++k, ++i)
        {
            out.files[i].group = g;
            out.files[i].offset = le32(d.data() + idsEnd + 4u * i);
        }
    // Offsets must be inside the data area and ascending; sizes run to the next file.
    std::uint32_t prev = 0;
    for (const SrArchiveFile& f : out.files)
    {
        if (!f.offset)
            continue;
        if (f.offset < tableEnd || f.offset >= d.size() || f.offset < prev)
        {
            out = SrArchive{};
            return Status::Corrupt;
        }
        prev = f.offset;
    }
    std::uint32_t end = std::uint32_t(d.size());
    for (std::size_t k = out.files.size(); k-- > 0;)
    {
        if (!out.files[k].offset)
            continue;
        out.files[k].size = end - out.files[k].offset;
        end = out.files[k].offset;
    }
    return Status::Ok;
}

} // namespace sr::media
