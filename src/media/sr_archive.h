// Archive layout found inside decoded .DAT entries (same family as the GameCube version's
// archives). Verified structurally on every entry of MFONT/STTEX/TAG/SURVIVAL/UTEX.DAT.
//
//   u32 groupCount
//   u8  fileCount[groupCount]            then pad to 4
//   u16 groupId[groupCount]; u16 unknown[groupCount]   (4 * groupCount bytes)
//   u32 fileOffset[sum(fileCount)]       absolute in the archive; 0 = empty slot
//   file data
// File sizes are implied (next non-zero offset, or archive end).
#pragma once

#include "media/media_types.h"

#include <vector>

namespace sr::media {

struct SrArchiveFile
{
    std::uint32_t group = 0;  // index into groups
    std::uint32_t offset = 0; // 0 = empty slot
    std::uint32_t size = 0;
};

struct SrArchiveGroup
{
    std::uint8_t fileCount = 0;
    std::uint16_t id = 0;
    std::uint16_t unknown = 0;
};

struct SrArchive
{
    std::vector<SrArchiveGroup> groups;
    std::vector<SrArchiveFile> files;
};

inline constexpr std::uint32_t kSrArchiveMaxGroups = 4096;

Status parseSrArchive(ByteView data, SrArchive& out);

} // namespace sr::media
