// Shared types for sr_media: status codes, byte views and endian helpers.
// Nothing in sr_media throws on malformed input; every parser reports a Status.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace sr::media {

using ByteView = std::span<const std::uint8_t>;

enum class Status
{
    Ok = 0,
    Truncated,    // input ends before a structure / stream is complete
    BadMagic,     // signature does not match the expected format
    Corrupt,      // structurally invalid (bad offset, overlap, impossible field)
    Unsupported,  // recognised, but this variant is not implemented (documented)
    OutOfRange,   // caller asked for an index / range that does not exist
    TooLarge,     // a declared size exceeds the library's safety limit
    IoError,      // file could not be opened / mapped / written
};

std::string_view statusName(Status s);

// Hard cap on any single allocation driven by a size field read from a file.
inline constexpr std::size_t kMaxDecodedSize = 512u * 1024u * 1024u;

namespace detail {

inline bool fits(ByteView b, std::size_t off, std::size_t len)
{
    return off <= b.size() && len <= b.size() - off;
}
inline std::uint16_t le16(const std::uint8_t* p) { return std::uint16_t(p[0] | (p[1] << 8)); }
inline std::uint32_t le32(const std::uint8_t* p)
{
    return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
}
inline std::uint16_t be16(const std::uint8_t* p) { return std::uint16_t((p[0] << 8) | p[1]); }
inline std::uint32_t be32(const std::uint8_t* p)
{
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) | std::uint32_t(p[3]);
}
inline std::uint64_t alignUp(std::uint64_t v, std::uint64_t a) { return (v + a - 1) / a * a; }

} // namespace detail
} // namespace sr::media
