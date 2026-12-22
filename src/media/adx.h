// CRI ADX decoder (publicly documented 4-bit ADPCM).
//
// Header (big-endian):
//   0x00 u16 0x8000          0x02 u16 copyright offset (audio data starts at offset + 4,
//                                     "(c)CRI" sits at offset - 2)
//   0x04 u8 encoding (3 = standard, 4 = exponential scale; 2 fixed / 0x10,0x11 AHX: unsupported)
//   0x05 u8 block size (18)  0x06 u8 bits per sample (4)  0x07 u8 channels
//   0x08 u32 sample rate     0x0C u32 total samples       0x10 u16 high-pass cutoff (Hz)
//   0x12 u8 version (3/4)    0x13 u8 flags (non-zero = encrypted: unsupported)
//   v3 loop info at 0x18..0x2B, v4 at 0x24..0x37 (only when the header is long enough).
//
// Per channel, frames of `block size` bytes are interleaved: u16 BE scale + 32 signed nibbles
// (high nibble first). sample = nibble * S + ((c1 * h1 + c2 * h2) >> 12), clamped to int16,
// with S = (scale & 0x1FFF) + 1 (type 3) or 1 << (12 - scale) (type 4). The type-3 step and
// the single combined shift were read from the CRI decoder inside SLUS_213.31 (0x217168,
// 0x217348, 0x217710); FFmpeg's adpcm_adx omits the +1. Coefficients come from the high-pass
// cutoff (adxCoefficients, truncated like vgmstream).
#pragma once

#include "media/media_types.h"

#include <vector>

namespace sr::media {

struct AdxLoop
{
    bool present = false; // header carries loop fields
    bool enabled = false;
    std::uint32_t startSample = 0, startByte = 0, endSample = 0, endByte = 0;
};

struct AdxHeader
{
    std::uint16_t copyrightOffset = 0;
    std::uint32_t dataOffset = 0;
    std::uint8_t encoding = 0, blockSize = 0, bitDepth = 0, channels = 0;
    std::uint32_t sampleRate = 0, totalSamples = 0;
    std::uint16_t highpassHz = 0;
    std::uint8_t version = 0, flags = 0;
    AdxLoop loop;
    std::int16_t coef1 = 0, coef2 = 0;
    unsigned samplesPerFrame() const { return blockSize > 2 ? (blockSize - 2u) * 2u : 0u; }
};

inline constexpr unsigned kAdxMaxChannels = 8;

// Ok = decodable; Unsupported = valid ADX of a variant not implemented (header still filled).
Status parseAdxHeader(ByteView data, AdxHeader& out);

void adxCoefficients(unsigned highpassHz, unsigned sampleRate, std::int16_t& coef1, std::int16_t& coef2);

// Streaming decoder: feed whole blocks (channels * blockSize bytes each).
class AdxDecoder
{
public:
    Status init(const AdxHeader& h);
    // Decodes one interleaved block into `out` (appends channels * samplesPerFrame samples).
    // Returns Corrupt for an end-of-stream marker frame (scale bit 15 set).
    Status decodeBlock(ByteView block, std::vector<std::int16_t>& out);

private:
    AdxHeader h_{};
    std::int32_t hist1_[kAdxMaxChannels]{}, hist2_[kAdxMaxChannels]{};
    std::vector<std::int16_t> chan_;
};

struct AdxDecodeInfo
{
    std::uint32_t framesDecoded = 0;
    std::uint32_t samplesPerChannel = 0;
};

// Decodes a complete .adx image to interleaved int16 PCM (totalSamples per channel).
// Returns Truncated (keeping the partial PCM) if the data ends early.
Status decodeAdx(ByteView file, std::vector<std::int16_t>& pcm, AdxHeader* header = nullptr,
                 AdxDecodeInfo* info = nullptr);

} // namespace sr::media
