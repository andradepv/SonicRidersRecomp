#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace sr
{
    // FIPS 180-4 SHA-256 (used to validate the user's dump; not security critical).
    class Sha256
    {
    public:
        Sha256();
        void update(const void *data, size_t len);
        std::array<uint8_t, 32> finish();
        static std::string hex(const std::array<uint8_t, 32> &digest);
        static std::string ofBuffer(const void *data, size_t len);
        static std::optional<std::string> ofFile(const std::filesystem::path &p);

    private:
        void block(const uint8_t *p);
        uint32_t m_h[8];
        uint8_t m_buf[64];
        size_t m_bufLen = 0;
        uint64_t m_total = 0;
    };

    uint32_t crc32(const void *data, size_t len, uint32_t seed = 0);
}
