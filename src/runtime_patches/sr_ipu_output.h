// Sonic Riders patch: the decoded output of the IPU as a flat buffer.
// Ps2Ipu::m_output is a std::deque<uint8_t>, which allocates one node per 16 bytes with MSVC: 72000 allocations
// per movie frame. The class cannot be changed from here (ps2_memory.h includes its header by a relative path, so a
// shadowed copy would be seen by some files only and the layouts would differ), so the buffer lives outside it:
// m_output and m_releasedBytes stay unused, and Ps2Ipu::outputBytes()/busy() must not be called. One IPU per process.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

class SrIpuOutput
{
public:
    size_t size() const noexcept { return m_data.size() - m_head; }
    const uint8_t *data() const noexcept { return m_data.data() + m_head; }
    size_t visible() const noexcept { return std::min(size(), released); }
    void clear() noexcept { m_data.clear(); m_head = 0; }
    // Room for `count` bytes at the end, to be written right away.
    uint8_t *append(size_t count)
    {
        if (m_head == m_data.size())
            clear();
        else if (m_head > m_data.size() / 2u) // the bytes to move are fewer than those already taken
        {
            m_data.erase(m_data.begin(), m_data.begin() + static_cast<std::ptrdiff_t>(m_head));
            m_head = 0;
        }
        m_data.resize(m_data.size() + count);
        return m_data.data() + m_data.size() - count;
    }
    void take(size_t count) noexcept { m_head += count; }
    void truncate(size_t count) { m_data.resize(m_head + count); }

    size_t released = 0; // bytes already past the decoder's latency

private:
    std::vector<uint8_t> m_data;
    size_t m_head = 0;
};

inline SrIpuOutput g_srIpuOutput;
