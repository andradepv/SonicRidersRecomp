#include "media/mapped_file.h"

#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace sr::media {

MappedFile::~MappedFile() { close(); }

MappedFile::MappedFile(MappedFile&& o) noexcept { *this = std::move(o); }

MappedFile& MappedFile::operator=(MappedFile&& o) noexcept
{
    if (this != &o)
    {
        close();
        data_ = std::exchange(o.data_, nullptr);
        size_ = std::exchange(o.size_, 0);
        file_ = std::exchange(o.file_, nullptr);
        mapping_ = std::exchange(o.mapping_, nullptr);
    }
    return *this;
}

#ifdef _WIN32

Status MappedFile::open(const std::filesystem::path& path)
{
    close();
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return Status::IoError;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(f, &sz) || std::uint64_t(sz.QuadPart) > SIZE_MAX)
    {
        CloseHandle(f);
        return Status::IoError;
    }
    file_ = f;
    size_ = std::size_t(sz.QuadPart);
    if (size_ == 0)
        return Status::Ok; // empty file: nothing to map
    HANDLE m = CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!m)
    {
        close();
        return Status::IoError;
    }
    mapping_ = m;
    data_ = static_cast<const std::uint8_t*>(MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0));
    if (!data_)
    {
        close();
        return Status::IoError;
    }
    return Status::Ok;
}

void MappedFile::close()
{
    if (data_)
        UnmapViewOfFile(data_);
    if (mapping_)
        CloseHandle(static_cast<HANDLE>(mapping_));
    if (file_)
        CloseHandle(static_cast<HANDLE>(file_));
    data_ = nullptr;
    mapping_ = file_ = nullptr;
    size_ = 0;
}

#else

Status MappedFile::open(const std::filesystem::path& path)
{
    close();
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0)
        return Status::IoError;
    struct stat st{};
    if (fstat(fd, &st) != 0)
    {
        ::close(fd);
        return Status::IoError;
    }
    size_ = std::size_t(st.st_size);
    if (size_)
    {
        void* p = mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
        if (p == MAP_FAILED)
        {
            ::close(fd);
            size_ = 0;
            return Status::IoError;
        }
        data_ = static_cast<const std::uint8_t*>(p);
    }
    ::close(fd);
    return Status::Ok;
}

void MappedFile::close()
{
    if (data_)
        munmap(const_cast<std::uint8_t*>(data_), size_);
    data_ = nullptr;
    size_ = 0;
}

#endif

} // namespace sr::media
