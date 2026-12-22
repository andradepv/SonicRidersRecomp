#include "core/iso9660.h"

#include <algorithm>
#include <cstring>

namespace sr
{
    namespace
    {
        uint32_t le32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24); }
        uint16_t le16(const uint8_t *p) { return uint16_t(p[0] | (p[1] << 8)); }

        bool iequals(std::string_view a, std::string_view b)
        {
            return a.size() == b.size() &&
                   std::equal(a.begin(), a.end(), b.begin(), [](char x, char y)
                              { return std::toupper(static_cast<unsigned char>(x)) == std::toupper(static_cast<unsigned char>(y)); });
        }
    }

    bool Iso9660::open(const std::filesystem::path &iso, std::string *error)
    {
        m_entries.clear();
        m_f.open(iso, std::ios::binary);
        if (!m_f)
        {
            if (error) *error = "cannot open " + iso.string();
            return false;
        }
        std::vector<uint8_t> d(2048);
        for (uint32_t lba = 16; lba < 32; ++lba)
        {
            m_f.seekg(std::streamoff(lba) * 2048);
            m_f.read(reinterpret_cast<char *>(d.data()), 2048);
            if (!m_f || std::memcmp(&d[1], "CD001", 5) != 0)
                break;
            if (d[0] == 1)
            {
                m_block = le16(&d[128]);
                m_volumeId.assign(reinterpret_cast<const char *>(&d[40]), 32);
                m_volumeId.erase(m_volumeId.find_last_not_of(' ') + 1);
                const uint8_t *root = &d[156];
                return walk(le32(root + 2), le32(root + 10), "", 0);
            }
            if (d[0] == 255)
                break;
        }
        if (error) *error = iso.string() + " is not a valid ISO9660 image";
        return false;
    }

    bool Iso9660::walk(uint32_t lba, uint32_t size, const std::string &prefix, int depth)
    {
        if (depth > 16 || size > (64u << 20))
            return false;
        std::vector<uint8_t> d(size);
        m_f.seekg(std::streamoff(lba) * m_block);
        m_f.read(reinterpret_cast<char *>(d.data()), size);
        if (!m_f)
            return false;
        size_t off = 0;
        while (off < d.size())
        {
            const uint8_t len = d[off];
            if (len == 0)
            {
                off = (off / m_block + 1) * m_block;
                continue;
            }
            if (off + len > d.size() || len < 34)
                break;
            const uint8_t *r = &d[off];
            off += len;
            const uint8_t nameLen = r[32];
            if (nameLen == 1 && (r[33] == 0 || r[33] == 1))
                continue;
            std::string name(reinterpret_cast<const char *>(r + 33), nameLen);
            if (auto semi = name.find(';'); semi != std::string::npos)
                name.resize(semi);
            Entry e;
            e.path = prefix.empty() ? name : prefix + "/" + name;
            e.lba = le32(r + 2);
            e.size = le32(r + 10);
            e.isDir = (r[25] & 0x02) != 0;
            m_entries.push_back(e);
            if (e.isDir && !walk(e.lba, e.size, e.path, depth + 1))
                return false;
        }
        return true;
    }

    const Iso9660::Entry *Iso9660::find(std::string_view path) const
    {
        for (const auto &e : m_entries)
            if (iequals(e.path, path))
                return &e;
        return nullptr;
    }

    std::optional<std::vector<uint8_t>> Iso9660::read(const Entry &e)
    {
        std::vector<uint8_t> out(e.size);
        m_f.clear();
        m_f.seekg(std::streamoff(e.lba) * m_block);
        m_f.read(reinterpret_cast<char *>(out.data()), e.size);
        if (!m_f)
            return std::nullopt;
        return out;
    }

    bool Iso9660::extract(const Entry &e, const std::filesystem::path &dst, std::string *error)
    {
        std::error_code ec;
        std::filesystem::create_directories(dst.parent_path(), ec);
        auto tmp = dst;
        tmp += ".part";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!out)
            {
                if (error) *error = "cannot write " + tmp.string();
                return false;
            }
            m_f.clear();
            m_f.seekg(std::streamoff(e.lba) * m_block);
            std::vector<char> buf(8u << 20);
            uint64_t remaining = e.size;
            while (remaining)
            {
                const auto n = static_cast<std::streamsize>(std::min<uint64_t>(remaining, buf.size()));
                m_f.read(buf.data(), n);
                if (m_f.gcount() != n)
                {
                    if (error) *error = "short read in " + e.path;
                    return false;
                }
                out.write(buf.data(), n);
                remaining -= static_cast<uint64_t>(n);
            }
        }
        std::filesystem::rename(tmp, dst, ec);
        if (ec && error)
            *error = ec.message();
        return !ec;
    }
}
