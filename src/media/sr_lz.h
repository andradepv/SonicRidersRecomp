// Block compression used by the Sonic Riders (PS2) .DAT packs.
//
// Reverse-engineered from the boot ELF (decoder state machine at 0x311270, set up by the
// loader thread at 0x304FF0 / 0x306310) and verified by decoding every entry of the disc's
// .DAT files with an independent Python model (tools/media/srlz.py). See docs/MEDIA_FORMATS.md.
//
//   +0x00 u32 LE flags    bit31 = compressed, bits0-1 = N (field width in bytes, disc uses 1)
//   +0x04 u32 LE decoded size
//   +0x08 56 bytes zero
//   +0x40 MSB-first bit stream of tokens until `decoded size` bytes are produced:
//         0 + N literal bytes                       (bytes are not byte-aligned)
//         1 + offset (N bytes LE) + length (N bytes LE): copy `length` bytes from `offset` back
#pragma once

#include "media/media_types.h"

#include <vector>

namespace sr::media {

inline constexpr std::size_t kLzHeaderSize = 0x40;

struct LzBlockHeader
{
    std::uint32_t flags = 0;
    std::uint32_t decodedSize = 0;
    unsigned fieldBytes = 0; // N
};

// Ok only for a compressed header (bit31 set) with N in {1,2}, non-zero size within
// kMaxDecodedSize, and zero reserved bytes. N==0 / N==3 -> Unsupported (the game's decoder
// would loop forever / write past its 16-bit fields).
Status parseLzHeader(ByteView data, LzBlockHeader& out);

struct LzResult
{
    std::size_t consumed = 0;  // stored bytes used, header included (= table size >> 4)
    std::size_t overshoot = 0; // bytes the last token wanted to write past decodedSize (dropped)
};

// Decodes the block at the start of `data` (`data` may extend past the block end).
Status lzDecodeBlock(ByteView data, std::vector<std::uint8_t>& out, LzResult* result = nullptr);

} // namespace sr::media
