#include "media/adx.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sr::media {

using namespace detail;

void adxCoefficients(unsigned highpassHz, unsigned sampleRate, std::int16_t& coef1, std::int16_t& coef2)
{
    if (sampleRate == 0)
    {
        coef1 = coef2 = 0;
        return;
    }
    const double pi = 3.14159265358979323846;
    const double sqrt2 = 1.41421356237309504880;
    const double z = std::cos(2.0 * pi * double(highpassHz) / double(sampleRate));
    const double a = sqrt2 - z;
    const double b = sqrt2 - 1.0;
    const double disc = (a + b) * (a - b);
    const double c = (a - std::sqrt(disc > 0.0 ? disc : 0.0)) / b;
    // Truncation toward zero, as the reference implementation casts to short.
    coef1 = std::int16_t(c * 8192.0);
    coef2 = std::int16_t(c * c * -4096.0);
}

Status parseAdxHeader(ByteView d, AdxHeader& h)
{
    if (d.size() < 0x14)
        return d.size() >= 2 && (d[0] != 0x80 || d[1] != 0x00) ? Status::BadMagic : Status::Truncated;
    if (be16(d.data()) != 0x8000)
        return Status::BadMagic;
    h = AdxHeader{};
    h.copyrightOffset = be16(d.data() + 2);
    if (h.copyrightOffset < 0x12)
        return Status::BadMagic;
    if (!fits(d, h.copyrightOffset - 2u, 6))
        return Status::Truncated;
    if (std::memcmp(d.data() + h.copyrightOffset - 2, "(c)CRI", 6) != 0)
        return Status::BadMagic;
    h.dataOffset = h.copyrightOffset + 4u;
    h.encoding = d[4];
    h.blockSize = d[5];
    h.bitDepth = d[6];
    h.channels = d[7];
    h.sampleRate = be32(d.data() + 8);
    h.totalSamples = be32(d.data() + 0x0C);
    h.highpassHz = be16(d.data() + 0x10);
    h.version = d[0x12];
    h.flags = d[0x13];

    const std::size_t headerEnd = h.copyrightOffset - 2u;
    if (h.version == 3 && headerEnd >= 0x2C)
    {
        h.loop.present = true;
        h.loop.enabled = be32(d.data() + 0x18) != 0;
        h.loop.startSample = be32(d.data() + 0x1C);
        h.loop.startByte = be32(d.data() + 0x20);
        h.loop.endSample = be32(d.data() + 0x24);
        h.loop.endByte = be32(d.data() + 0x28);
    }
    else if (h.version == 4 && headerEnd >= 0x38)
    {
        h.loop.present = true;
        h.loop.enabled = be32(d.data() + 0x24) != 0;
        h.loop.startSample = be32(d.data() + 0x28);
        h.loop.startByte = be32(d.data() + 0x2C);
        h.loop.endSample = be32(d.data() + 0x30);
        h.loop.endByte = be32(d.data() + 0x34);
    }
    adxCoefficients(h.highpassHz, h.sampleRate, h.coef1, h.coef2);

    if (h.channels == 0 || h.sampleRate == 0 || h.blockSize < 3)
        return Status::Corrupt;
    if (h.encoding != 3 && h.encoding != 4)
        return Status::Unsupported; // 2 = fixed coefficients, 0x10/0x11 = AHX
    if (h.bitDepth != 4 || h.flags != 0 || h.channels > kAdxMaxChannels)
        return Status::Unsupported; // flags 0x08/0x09 = encrypted ADX
    return Status::Ok;
}

Status AdxDecoder::init(const AdxHeader& h)
{
    if (h.channels == 0 || h.channels > kAdxMaxChannels || h.blockSize < 3 || h.bitDepth != 4 ||
        (h.encoding != 3 && h.encoding != 4))
        return Status::Unsupported;
    h_ = h;
    std::fill(std::begin(hist1_), std::end(hist1_), 0);
    std::fill(std::begin(hist2_), std::end(hist2_), 0);
    chan_.assign(h.samplesPerFrame(), 0);
    return Status::Ok;
}

Status AdxDecoder::decodeBlock(ByteView block, std::vector<std::int16_t>& out)
{
    const std::size_t bs = h_.blockSize;
    const unsigned spf = h_.samplesPerFrame();
    if (spf == 0)
        return Status::Unsupported;
    if (block.size() < bs * h_.channels)
        return Status::Truncated;
    const std::size_t base = out.size();
    out.resize(base + std::size_t(spf) * h_.channels);
    for (unsigned ch = 0; ch < h_.channels; ++ch)
    {
        const std::uint8_t* f = block.data() + ch * bs;
        const unsigned raw = be16(f);
        if (raw & 0x8000)
        {
            out.resize(base);
            return Status::Corrupt; // end-of-stream marker, not audio
        }
        // Type 3: (scale & 0x1FFF) + 1, exactly as the game's CRI decoder (0x217168..0x217710)
        // computes it (there with an XOR key that is 0 for plain streams). Type 4 has no
        // reference in the game; it uses the documented exponential step.
        const std::int32_t scale = h_.encoding == 4 ? (raw <= 12 ? std::int32_t(1) << (12 - raw) : 0)
                                                    : std::int32_t(raw & 0x1FFF) + 1;
        std::int32_t h1 = hist1_[ch], h2 = hist2_[ch];
        for (unsigned i = 0; i < spf; ++i)
        {
            const std::uint8_t byte = f[2 + i / 2];
            int nib = (i & 1) ? (byte & 0x0F) : (byte >> 4);
            if (nib & 8)
                nib -= 16;
            std::int32_t s = nib * scale + ((h_.coef1 * h1 + h_.coef2 * h2) >> 12); // one shift, as in the game
            s = std::clamp<std::int32_t>(s, -32768, 32767);
            h2 = h1;
            h1 = s;
            out[base + std::size_t(i) * h_.channels + ch] = std::int16_t(s);
        }
        hist1_[ch] = h1;
        hist2_[ch] = h2;
    }
    return Status::Ok;
}

Status decodeAdx(ByteView file, std::vector<std::int16_t>& pcm, AdxHeader* header, AdxDecodeInfo* info)
{
    pcm.clear();
    AdxHeader h;
    if (Status s = parseAdxHeader(file, h); s != Status::Ok)
    {
        if (header)
            *header = h;
        return s;
    }
    if (header)
        *header = h;
    const std::uint64_t bytesOut = std::uint64_t(h.totalSamples) * h.channels * sizeof(std::int16_t);
    if (bytesOut > kMaxDecodedSize)
        return Status::TooLarge;

    AdxDecoder dec;
    if (Status s = dec.init(h); s != Status::Ok)
        return s;
    const std::size_t blockBytes = std::size_t(h.blockSize) * h.channels;
    const unsigned spf = h.samplesPerFrame();
    pcm.reserve(std::size_t(h.totalSamples) * h.channels);

    std::uint32_t frames = 0;
    std::uint64_t done = 0;
    std::size_t pos = h.dataOffset;
    Status result = Status::Ok;
    while (done < h.totalSamples)
    {
        if (!fits(file, pos, blockBytes))
        {
            result = Status::Truncated;
            break;
        }
        if (Status s = dec.decodeBlock(file.subspan(pos, blockBytes), pcm); s != Status::Ok)
        {
            result = s == Status::Corrupt ? Status::Truncated : s; // end marker before total
            break;
        }
        ++frames;
        done += spf;
        pos += blockBytes;
    }
    if (done > h.totalSamples)
        pcm.resize(std::size_t(h.totalSamples) * h.channels);
    if (info)
    {
        info->framesDecoded = frames;
        info->samplesPerChannel = std::uint32_t(pcm.size() / h.channels);
    }
    return result;
}

} // namespace sr::media
