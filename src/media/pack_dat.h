// Reader for the Sonic Riders (PS2) .DAT packs (PLAYER.DAT, STAGE.DAT, ..., SND.DAT).
//
// A pack has NO table of contents of its own: it is a run of entries, each starting on a
// 0x800-byte sector, stored back to back (gap only up to the next sector). An entry is either
// an LZ block (see sr_lz.h) or raw bytes (SND.DAT: DTPK banks, ADX, AFS, AC-3; other packs:
// a few uncompressed archives).
//
// The table of contents lives in the boot ELF (SLUS_213.31): per pack, 16-byte records
//   { char* name, u32 sizeX16, u32 sector, u32 sizeRounded }
// where record 0 names the pack ("\Player.dat") and repeats entry 0's values, and the stored
// size is sizeX16 >> 4 (sizeRounded = that size rounded up to 4). extractPackTocs() finds
// those tables in the user's own ELF at runtime.
//
// Without the ELF, PackDat::scan() walks the pack heuristically: LZ blocks and DTPK banks have
// exact extents; other raw entries extend to the next recognised entry (sizeExact = false).
#pragma once

#include "media/media_types.h"
#include "media/probe.h"

#include <string>
#include <vector>

namespace sr::media {

inline constexpr std::uint32_t kPackSector = 0x800;

struct PackTocEntry
{
    std::string name;
    std::uint32_t sector = 0;
    std::uint32_t storedSize = 0; // bytes (sizeX16 >> 4)
    std::uint32_t sizeRounded = 0;
};

struct PackToc
{
    std::string container; // as written in the ELF, e.g. "\Player.dat"
    std::vector<PackTocEntry> entries;
};

// Locates every pack TOC in an ELF32 little-endian image (vaddr -> offset via PT_LOAD).
// Returns BadMagic for a non-ELF input; Ok with an empty list if no table is found.
Status extractPackTocs(ByteView elf, std::vector<PackToc>& out);
// Case-insensitive match on the container's file name ("PLAYER.DAT" matches "\Player.dat").
const PackToc* findPackToc(const std::vector<PackToc>& tocs, std::string_view fileName);

struct PackEntry
{
    std::string name;            // from the TOC; empty in scan mode
    std::uint64_t offset = 0;    // byte offset in the pack
    std::uint64_t storedSize = 0;
    bool sizeExact = true;       // false: scan-mode raw entry (may include sector padding)
    bool compressed = false;     // LZ block
    std::uint32_t decodedSize = 0;
    Format format = Format::Unknown; // probeEntry() of the stored bytes
};

class PackDat
{
public:
    // Validates the TOC against the file: entries in-file, sector-aligned, non-overlapping.
    Status openWithToc(ByteView file, const PackToc& toc);
    // Heuristic walk (no ELF). Decodes every LZ block once to find its exact length.
    Status scan(ByteView file);

    const std::vector<PackEntry>& entries() const { return entries_; }
    ByteView file() const { return file_; }

    Status storedBytes(std::size_t index, ByteView& out) const;
    // LZ entries are decoded; raw entries are copied.
    Status readDecoded(std::size_t index, std::vector<std::uint8_t>& out) const;

private:
    ByteView file_{};
    std::vector<PackEntry> entries_;
};

} // namespace sr::media
