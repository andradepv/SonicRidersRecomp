#include "media/dtpk.h"

#include <algorithm>
#include <cstring>

namespace sr::media {

using namespace detail;

Status parseDtpkBank(ByteView d, DtpkBank& b)
{
    b = DtpkBank{};
    if (d.size() < 8)
        return Status::Truncated;
    if (std::memcmp(d.data(), "ps2_DTPK", 8) != 0)
        return Status::BadMagic;
    if (d.size() < 0xC0)
        return Status::Truncated;
    b.version = le32(d.data() + 0x08);
    b.bankSize = le32(d.data() + 0x0C);
    b.headerSize = le32(d.data() + 0x10);
    b.vagdSize = le32(d.data() + 0x18);
    b.vagdOffset = le32(d.data() + 0x1C);
    if (b.bankSize > d.size())
        return Status::Truncated;
    if (b.headerSize < 0xC0 || b.headerSize > b.vagdOffset || !fits(d.first(b.bankSize), b.vagdOffset, 0x20))
        return Status::Corrupt;
    if (std::memcmp(d.data() + 0x60, "ps2_TBLD", 8) != 0 || std::memcmp(d.data() + b.vagdOffset, "ps2_VAGD", 8) != 0)
        return Status::Corrupt;
    b.tbldSize = le32(d.data() + 0x6C);
    if (std::uint64_t(0x60) + b.tbldSize > b.headerSize)
        return Status::Corrupt;
    if (le32(d.data() + b.vagdOffset + 0x0C) != b.vagdSize ||
        std::uint64_t(b.payloadOffset()) + b.vagdSize > b.bankSize)
        return Status::Corrupt;
    for (int i = 0; i < 10; ++i)
    {
        b.sections[i] = le32(d.data() + 0x98 + 4 * i);
        if (b.sections[i] && (b.sections[i] < 0x60 || b.sections[i] >= b.headerSize))
            return Status::Corrupt;
    }
    const std::uint32_t tab = b.sections[8];
    if (!tab || !fits(d, tab, 4))
        return Status::Corrupt;
    const std::uint32_t last = le32(d.data() + tab);
    if (last >= kDtpkMaxSamples)
        return Status::Corrupt;
    const std::size_t count = std::size_t(last) + 1;
    if (std::uint64_t(tab) + 4 + count * 16 > b.headerSize)
        return Status::Corrupt;
    b.samples.resize(count);
    for (std::size_t i = 0; i < count; ++i)
    {
        const std::uint8_t* r = d.data() + tab + 4 + i * 16;
        DtpkSample& s = b.samples[i];
        s.offset = le32(r);
        s.flags = le16(r + 8);
        s.sampleRate = le16(r + 10);
        s.size = le32(r + 12);
        if (std::uint64_t(s.offset) + s.size > b.vagdSize)
        {
            b.samples.clear();
            return Status::Corrupt;
        }
    }
    return Status::Ok;
}

Status dtpkSampleData(ByteView bank, const DtpkBank& info, std::size_t index, ByteView& out)
{
    if (index >= info.samples.size())
        return Status::OutOfRange;
    const DtpkSample& s = info.samples[index];
    const std::uint64_t off = std::uint64_t(info.payloadOffset()) + s.offset;
    if (!fits(bank, std::size_t(off), s.size))
        return Status::Truncated;
    out = bank.subspan(std::size_t(off), s.size);
    return Status::Ok;
}

Status decodePsAdpcm(ByteView frames, std::vector<std::int16_t>& pcm, bool stopAtEnd)
{
    static constexpr int kFilter[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
    pcm.clear();
    if (frames.size() % 16)
        return Status::Corrupt;
    if (frames.size() / 16 * 28 * sizeof(std::int16_t) > kMaxDecodedSize)
        return Status::TooLarge;
    pcm.reserve(frames.size() / 16 * 28);
    std::int32_t h1 = 0, h2 = 0;
    for (std::size_t f = 0; f < frames.size(); f += 16)
    {
        const std::uint8_t* p = frames.data() + f;
        const unsigned filter = p[0] >> 4;
        unsigned shift = p[0] & 0x0F;
        if (filter > 4)
            return Status::Corrupt;
        if (shift > 12)
            shift = 9; // hardware behaviour for reserved shift values
        for (int i = 0; i < 28; ++i)
        {
            const std::uint8_t byte = p[2 + i / 2];
            const int nib = (i & 1) ? (byte >> 4) : (byte & 0x0F);
            const std::int32_t raw = std::int16_t(std::uint16_t(nib << 12)) >> shift;
            std::int32_t s = raw + ((h1 * kFilter[filter][0] + h2 * kFilter[filter][1] + 32) >> 6);
            s = std::clamp<std::int32_t>(s, -32768, 32767);
            pcm.push_back(std::int16_t(s));
            h2 = h1;
            h1 = s;
        }
        if (stopAtEnd && (p[1] & 1))
            break;
    }
    return Status::Ok;
}

} // namespace sr::media
