// Read-only memory mapping of a file (SND.DAT is ~650 MiB; avoid copying it).
#pragma once

#include "media/media_types.h"

#include <filesystem>

namespace sr::media {

class MappedFile
{
public:
    MappedFile() = default;
    ~MappedFile();
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    MappedFile(MappedFile&& o) noexcept;
    MappedFile& operator=(MappedFile&& o) noexcept;

    Status open(const std::filesystem::path& path);
    void close();
    ByteView bytes() const { return {data_, size_}; }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
    void* file_ = nullptr;    // HANDLE on Windows
    void* mapping_ = nullptr; // HANDLE on Windows
};

} // namespace sr::media
