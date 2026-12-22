// "ps2_DTPK" sound banks (SND.DAT holds 43 of them, followed by ADX/AFS/AC-3 entries).
// Verified on every bank of the disc (tools/media/validate_dtpk.py). Little-endian.
//
//   0x00 "ps2_DTPK"  0x08 u32 version (0x4802)  0x0C u32 bank size (multiple of 0x800)
//   0x10 u32 header area size  0x18 u32 VAGD payload size  0x1C u32 VAGD chunk offset
//   0x60 "ps2_TBLD"  0x68 u32 version  0x6C u32 TBLD size
//   0x98 u32 section[10]  offsets from the bank start (0 = absent); only section 8 is
//        understood: u32 lastIndex, then (lastIndex + 1) x 16-byte sample records
//        { u32 offset, u32 0, u16 flags (bit2 = looped), u16 sample rate, u32 size }
//   VAGD chunk: "ps2_VAGD", u32 version, u32 payload size, pad to 0x20, then SPU2 PS-ADPCM
//   (16-byte frames); sample offsets are relative to the payload.
// Sections 0-7 and 9 (programs / sequences / ...) are not decoded: Unsupported territory.
#pragma once

#include "media/media_types.h"

#include <vector>

namespace sr::media {

struct DtpkSample
{
    std::uint32_t offset = 0; // in the VAGD payload
    std::uint32_t size = 0;
    std::uint16_t flags = 0;
    std::uint16_t sampleRate = 0;
    bool looped() const { return (flags & 0x4) != 0; }
};

struct DtpkBank
{
    std::uint32_t version = 0, bankSize = 0, headerSize = 0, vagdOffset = 0, vagdSize = 0;
    std::uint32_t tbldSize = 0;
    std::uint32_t sections[10]{};
    std::vector<DtpkSample> samples;
    std::uint32_t payloadOffset() const { return vagdOffset + 0x20; }
};

inline constexpr std::uint32_t kDtpkMaxSamples = 65536;

Status parseDtpkBank(ByteView bank, DtpkBank& out);
Status dtpkSampleData(ByteView bank, const DtpkBank& info, std::size_t index, ByteView& out);

// SPU2 PS-ADPCM (VAG body) -> mono int16, hardware-style rounding/clamping. Stops after a
// frame whose flag byte has bit0 (end) set when stopAtEnd is true.
Status decodePsAdpcm(ByteView frames, std::vector<std::int16_t>& pcm, bool stopAtEnd = true);

} // namespace sr::media
