#include "media/sr_lz.h"

namespace sr::media {

using namespace detail;

std::string_view statusName(Status s)
{
    switch (s)
    {
    case Status::Ok: return "ok";
    case Status::Truncated: return "truncated";
    case Status::BadMagic: return "bad magic";
    case Status::Corrupt: return "corrupt";
    case Status::Unsupported: return "unsupported";
    case Status::OutOfRange: return "out of range";
    case Status::TooLarge: return "too large";
    case Status::IoError: return "i/o error";
    }
    return "?";
}

Status parseLzHeader(ByteView data, LzBlockHeader& out)
{
    if (data.size() < kLzHeaderSize)
        return Status::Truncated;
    const std::uint32_t flags = le32(data.data());
    if (!(flags & 0x80000000u))
        return Status::BadMagic;
    if (flags & 0x7FFFFFFCu)
        return Status::BadMagic; // only bit31 and the two N bits have ever been seen
    for (std::size_t i = 8; i < kLzHeaderSize; ++i)
        if (data[i] != 0)
            return Status::BadMagic;
    const std::uint32_t size = le32(data.data() + 4);
    const unsigned n = flags & 3u;
    if (n != 1 && n != 2)
        return Status::Unsupported;
    if (size == 0)
        return Status::Corrupt;
    if (size > kMaxDecodedSize)
        return Status::TooLarge;
    out.flags = flags;
    out.decodedSize = size;
    out.fieldBytes = n;
    return Status::Ok;
}

namespace {

class BitReader
{
public:
    BitReader(const std::uint8_t* p, const std::uint8_t* end) : p_(p), end_(end) {}

    // MSB-first read of k (<= 16) bits.
    bool get(unsigned k, std::uint32_t& v)
    {
        while (n_ < k)
        {
            if (p_ == end_)
                return false;
            acc_ = (acc_ << 8) | *p_++;
            n_ += 8;
        }
        n_ -= k;
        v = std::uint32_t(acc_ >> n_) & ((1u << k) - 1u);
        bits_ += k;
        return true;
    }
    std::uint64_t bitsRead() const { return bits_; }

private:
    const std::uint8_t* p_;
    const std::uint8_t* end_;
    std::uint64_t acc_ = 0;
    unsigned n_ = 0;
    std::uint64_t bits_ = 0;
};

bool readField(BitReader& br, unsigned n, std::uint32_t& v)
{
    v = 0;
    for (unsigned i = 0; i < n; ++i)
    {
        std::uint32_t b;
        if (!br.get(8, b))
            return false;
        v |= b << (8 * i); // little-endian, as the game stores into a u16
    }
    return true;
}

} // namespace

Status lzDecodeBlock(ByteView data, std::vector<std::uint8_t>& out, LzResult* result)
{
    LzBlockHeader h;
    if (Status s = parseLzHeader(data, h); s != Status::Ok)
        return s;

    out.clear();
    out.reserve(h.decodedSize);
    BitReader br(data.data() + kLzHeaderSize, data.data() + data.size());
    std::size_t overshoot = 0;
    const std::size_t size = h.decodedSize;

    while (out.size() < size)
    {
        std::uint32_t flag;
        if (!br.get(1, flag))
            return Status::Truncated;
        if (flag)
        {
            std::uint32_t off, len;
            if (!readField(br, h.fieldBytes, off) || !readField(br, h.fieldBytes, len))
                return Status::Truncated;
            if (off == 0 || off > out.size())
                return Status::Corrupt;
            for (std::uint32_t i = 0; i < len; ++i)
            {
                if (out.size() == size)
                {
                    overshoot += len - i;
                    break;
                }
                out.push_back(out[out.size() - off]);
            }
        }
        else
        {
            for (unsigned i = 0; i < h.fieldBytes; ++i)
            {
                std::uint32_t b;
                if (!br.get(8, b))
                    return Status::Truncated;
                if (out.size() < size)
                    out.push_back(std::uint8_t(b));
                else
                    ++overshoot;
            }
        }
    }
    if (result)
    {
        result->consumed = kLzHeaderSize + std::size_t((br.bitsRead() + 7) / 8);
        result->overshoot = overshoot;
    }
    return Status::Ok;
}

} // namespace sr::media
