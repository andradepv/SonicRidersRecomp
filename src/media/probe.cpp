#include "media/probe.h"

#include "media/adx.h"
#include "media/sr_lz.h"

#include <algorithm>
#include <cstring>

namespace sr::media {

std::string_view formatName(Format f)
{
    switch (f)
    {
    case Format::Unknown: return "unknown";
    case Format::PackDat: return "pack-dat";
    case Format::LzBlock: return "lz-block";
    case Format::DtpkBank: return "dtpk-bank";
    case Format::Sfd: return "sfd";
    case Format::MpegPs: return "mpeg-ps";
    case Format::Adx: return "adx";
    case Format::Afs: return "afs";
    case Format::Ac3: return "ac3";
    }
    return "?";
}

namespace {

bool startsWith(ByteView b, const char* magic, std::size_t n)
{
    return b.size() >= n && std::memcmp(b.data(), magic, n) == 0;
}

Format probeCommon(ByteView b, bool entry)
{
    LzBlockHeader lz;
    if (parseLzHeader(b, lz) == Status::Ok)
        return entry ? Format::LzBlock : Format::PackDat;
    if (startsWith(b, "ps2_DTPK", 8))
        return Format::DtpkBank;
    if (startsWith(b, "AFS\0", 4))
        return Format::Afs;
    if (b.size() >= 4 && b[0] == 0 && b[1] == 0 && b[2] == 1 && b[3] == 0xBA)
    {
        static constexpr char kSofdec[] = "SofdecStream";
        const std::size_t window = std::min<std::size_t>(b.size(), 0x4000);
        const auto* first = b.data();
        const auto* last = first + window;
        const auto* hit = std::search(first, last, kSofdec, kSofdec + sizeof(kSofdec) - 1);
        return hit != last ? Format::Sfd : Format::MpegPs;
    }
    if (b.size() >= 2 && b[0] == 0x80 && b[1] == 0x00)
    {
        // Recognised as ADX even if the variant is unsupported (AHX, encrypted, ...).
        AdxHeader adx;
        const Status s = parseAdxHeader(b, adx);
        if (s == Status::Ok || s == Status::Unsupported)
            return Format::Adx;
    }
    if (b.size() >= 5 && b[0] == 0x0B && b[1] == 0x77)
    {
        // AC-3 syncinfo: fscod (2 bits) != 3 and frmsizecod (6 bits) < 38.
        const std::uint8_t fs = b[4] >> 6, frm = b[4] & 0x3F;
        if (fs != 3 && frm < 38)
            return Format::Ac3;
    }
    return Format::Unknown;
}

} // namespace

Format probe(ByteView bytes) { return probeCommon(bytes, false); }
Format probeEntry(ByteView bytes) { return probeCommon(bytes, true); }

} // namespace sr::media
