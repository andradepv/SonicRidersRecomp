#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace sr
{
    // Read-only ISO9660 reader for the user's PS2 disc image.
    class Iso9660
    {
    public:
        struct Entry
        {
            std::string path; // "IRX/PADMAN.IRX" (no leading slash, no ";1")
            uint32_t lba = 0;
            uint32_t size = 0;
            bool isDir = false;
        };

        bool open(const std::filesystem::path &iso, std::string *error = nullptr);
        const std::string &volumeId() const { return m_volumeId; }
        const std::vector<Entry> &entries() const { return m_entries; }
        const Entry *find(std::string_view path) const; // case-insensitive
        std::optional<std::vector<uint8_t>> read(const Entry &e);
        // Streams a file to disk atomically (.part + rename).
        bool extract(const Entry &e, const std::filesystem::path &dst, std::string *error = nullptr);

    private:
        bool walk(uint32_t lba, uint32_t size, const std::string &prefix, int depth);
        std::ifstream m_f;
        uint32_t m_block = 2048;
        std::string m_volumeId;
        std::vector<Entry> m_entries;
    };
}
