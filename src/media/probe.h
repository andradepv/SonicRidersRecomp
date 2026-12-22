// Format identification from the first bytes of a file or pack entry.
#pragma once

#include "media/media_types.h"

namespace sr::media {

enum class Format
{
    Unknown,
    PackDat,  // .DAT pack whose first entry is an LZ block (u32 0x80000001/2 + size + zeros)
    LzBlock,  // alias used for pack *entries*: same header as PackDat (probeEntry only)
    DtpkBank, // "ps2_DTPK" sound bank (SND.DAT starts with one)
    Sfd,      // MPEG-PS with a "SofdecStream" private stream 2 header (CRI Sofdec)
    MpegPs,   // MPEG-PS without the Sofdec marker
    Adx,      // CRI ADX (0x8000, copyright offset, "(c)CRI")
    Afs,      // "AFS\0" archive (found inside SND.DAT; not parsed by sr_media)
    Ac3,      // AC-3 elementary stream (sync word 0x0B77; found inside SND.DAT)
};

std::string_view formatName(Format f);

// Probe a whole file (PackDat for an LZ header at offset 0).
Format probe(ByteView bytes);
// Probe one pack entry's stored bytes (LzBlock instead of PackDat).
Format probeEntry(ByteView bytes);

} // namespace sr::media
