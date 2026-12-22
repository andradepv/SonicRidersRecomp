#include "input/json.h"

#include <charconv>
#include <cmath>
#include <cstdio>

namespace sr::input::json
{
    Value Value::fromFloat(float f)
    {
        if (!std::isfinite(f))
            return Value(0.0);
        char buf[64];
        const auto res = std::to_chars(buf, buf + sizeof(buf), f);
        double d = 0.0;
        std::from_chars(buf, res.ptr, d);
        return Value(d);
    }

    const Value *Value::find(std::string_view key) const
    {
        if (!isObject())
            return nullptr;
        for (const auto &kv : asObject())
            if (kv.first == key)
                return &kv.second;
        return nullptr;
    }

    namespace
    {
        constexpr int kMaxDepth = 64;

        class Parser
        {
        public:
            explicit Parser(std::string_view t) : m_text(t) {}

            std::optional<Value> run(std::string *error)
            {
                std::optional<Value> v = value(0);
                if (v)
                {
                    skipWs();
                    if (m_pos != m_text.size())
                        fail("trailing characters");
                }
                if (!m_error.empty())
                {
                    if (error)
                        *error = m_error + " at offset " + std::to_string(m_pos);
                    return std::nullopt;
                }
                return v;
            }

        private:
            std::string_view m_text;
            size_t m_pos = 0;
            std::string m_error;

            void fail(const char *msg)
            {
                if (m_error.empty())
                    m_error = msg;
            }
            void skipWs()
            {
                while (m_pos < m_text.size() &&
                       (m_text[m_pos] == ' ' || m_text[m_pos] == '\t' || m_text[m_pos] == '\n' || m_text[m_pos] == '\r'))
                    ++m_pos;
            }
            bool literal(std::string_view word)
            {
                if (m_text.substr(m_pos, word.size()) == word)
                {
                    m_pos += word.size();
                    return true;
                }
                return false;
            }

            std::optional<Value> value(int depth)
            {
                if (depth > kMaxDepth)
                {
                    fail("nesting too deep");
                    return std::nullopt;
                }
                skipWs();
                if (m_pos >= m_text.size())
                {
                    fail("unexpected end of input");
                    return std::nullopt;
                }
                const char c = m_text[m_pos];
                if (c == '{')
                    return object(depth);
                if (c == '[')
                    return array(depth);
                if (c == '"')
                {
                    std::optional<std::string> s = string();
                    if (!s)
                        return std::nullopt;
                    return Value(std::move(*s));
                }
                if (literal("true"))
                    return Value(true);
                if (literal("false"))
                    return Value(false);
                if (literal("null"))
                    return Value(nullptr);
                return number();
            }

            std::optional<Value> number()
            {
                const size_t start = m_pos;
                if (m_pos < m_text.size() && m_text[m_pos] == '-')
                    ++m_pos;
                auto digits = [this]
                {
                    const size_t s = m_pos;
                    while (m_pos < m_text.size() && m_text[m_pos] >= '0' && m_text[m_pos] <= '9')
                        ++m_pos;
                    return m_pos - s;
                };
                const size_t intStart = m_pos;
                const size_t intDigits = digits();
                if (intDigits == 0 || (intDigits > 1 && m_text[intStart] == '0'))
                {
                    fail("invalid number");
                    return std::nullopt;
                }
                if (m_pos < m_text.size() && m_text[m_pos] == '.')
                {
                    ++m_pos;
                    if (digits() == 0)
                    {
                        fail("invalid number");
                        return std::nullopt;
                    }
                }
                if (m_pos < m_text.size() && (m_text[m_pos] == 'e' || m_text[m_pos] == 'E'))
                {
                    ++m_pos;
                    if (m_pos < m_text.size() && (m_text[m_pos] == '+' || m_text[m_pos] == '-'))
                        ++m_pos;
                    if (digits() == 0)
                    {
                        fail("invalid number");
                        return std::nullopt;
                    }
                }
                double d = 0.0;
                const auto res = std::from_chars(m_text.data() + start, m_text.data() + m_pos, d);
                if (res.ec != std::errc() || !std::isfinite(d))
                {
                    fail("number out of range");
                    return std::nullopt;
                }
                return Value(d);
            }

            static void appendUtf8(std::string &out, uint32_t cp)
            {
                if (cp < 0x80)
                    out += static_cast<char>(cp);
                else if (cp < 0x800)
                {
                    out += static_cast<char>(0xC0 | (cp >> 6));
                    out += static_cast<char>(0x80 | (cp & 0x3F));
                }
                else if (cp < 0x10000)
                {
                    out += static_cast<char>(0xE0 | (cp >> 12));
                    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (cp & 0x3F));
                }
                else
                {
                    out += static_cast<char>(0xF0 | (cp >> 18));
                    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
                    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (cp & 0x3F));
                }
            }

            bool hex4(uint32_t &out)
            {
                if (m_pos + 4 > m_text.size())
                    return false;
                out = 0;
                for (int i = 0; i < 4; ++i)
                {
                    const char c = m_text[m_pos++];
                    out <<= 4;
                    if (c >= '0' && c <= '9') out |= static_cast<uint32_t>(c - '0');
                    else if (c >= 'a' && c <= 'f') out |= static_cast<uint32_t>(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F') out |= static_cast<uint32_t>(c - 'A' + 10);
                    else return false;
                }
                return true;
            }

            std::optional<std::string> string()
            {
                ++m_pos; // opening quote
                std::string out;
                while (m_pos < m_text.size())
                {
                    const char c = m_text[m_pos++];
                    if (c == '"')
                        return out;
                    if (static_cast<unsigned char>(c) < 0x20)
                    {
                        fail("control character in string");
                        return std::nullopt;
                    }
                    if (c != '\\')
                    {
                        out += c;
                        continue;
                    }
                    if (m_pos >= m_text.size())
                        break;
                    const char e = m_text[m_pos++];
                    switch (e)
                    {
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    case 'u':
                    {
                        uint32_t cp = 0;
                        if (!hex4(cp))
                        {
                            fail("bad \\u escape");
                            return std::nullopt;
                        }
                        if (cp >= 0xD800 && cp <= 0xDBFF)
                        {
                            uint32_t lo = 0;
                            if (!literal("\\u") || !hex4(lo) || lo < 0xDC00 || lo > 0xDFFF)
                            {
                                fail("bad surrogate pair");
                                return std::nullopt;
                            }
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        }
                        else if (cp >= 0xDC00 && cp <= 0xDFFF)
                        {
                            fail("lone low surrogate");
                            return std::nullopt;
                        }
                        appendUtf8(out, cp);
                        break;
                    }
                    default:
                        fail("bad escape");
                        return std::nullopt;
                    }
                }
                fail("unterminated string");
                return std::nullopt;
            }

            std::optional<Value> array(int depth)
            {
                ++m_pos;
                Array out;
                skipWs();
                if (m_pos < m_text.size() && m_text[m_pos] == ']')
                {
                    ++m_pos;
                    return Value(std::move(out));
                }
                while (true)
                {
                    std::optional<Value> v = value(depth + 1);
                    if (!v)
                        return std::nullopt;
                    out.push_back(std::move(*v));
                    skipWs();
                    if (m_pos < m_text.size() && m_text[m_pos] == ',')
                    {
                        ++m_pos;
                        continue;
                    }
                    if (m_pos < m_text.size() && m_text[m_pos] == ']')
                    {
                        ++m_pos;
                        return Value(std::move(out));
                    }
                    fail("expected ',' or ']'");
                    return std::nullopt;
                }
            }

            std::optional<Value> object(int depth)
            {
                ++m_pos;
                Object out;
                skipWs();
                if (m_pos < m_text.size() && m_text[m_pos] == '}')
                {
                    ++m_pos;
                    return Value(std::move(out));
                }
                while (true)
                {
                    skipWs();
                    if (m_pos >= m_text.size() || m_text[m_pos] != '"')
                    {
                        fail("expected object key");
                        return std::nullopt;
                    }
                    std::optional<std::string> key = string();
                    if (!key)
                        return std::nullopt;
                    skipWs();
                    if (m_pos >= m_text.size() || m_text[m_pos] != ':')
                    {
                        fail("expected ':'");
                        return std::nullopt;
                    }
                    ++m_pos;
                    std::optional<Value> v = value(depth + 1);
                    if (!v)
                        return std::nullopt;
                    out.emplace_back(std::move(*key), std::move(*v));
                    skipWs();
                    if (m_pos < m_text.size() && m_text[m_pos] == ',')
                    {
                        ++m_pos;
                        continue;
                    }
                    if (m_pos < m_text.size() && m_text[m_pos] == '}')
                    {
                        ++m_pos;
                        return Value(std::move(out));
                    }
                    fail("expected ',' or '}'");
                    return std::nullopt;
                }
            }
        };

        void dumpString(std::string &out, const std::string &s)
        {
            out += '"';
            for (const char ch : s)
            {
                const auto c = static_cast<unsigned char>(ch);
                switch (c)
                {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                default:
                    if (c < 0x20)
                    {
                        char buf[8];
                        std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                        out += buf;
                    }
                    else
                        out += ch;
                }
            }
            out += '"';
        }

        void dumpValue(std::string &out, const Value &v, int indent)
        {
            const std::string pad(static_cast<size_t>(indent + 2), ' ');
            const std::string closePad(static_cast<size_t>(indent), ' ');
            switch (v.type())
            {
            case Value::Type::Null: out += "null"; break;
            case Value::Type::Bool: out += v.asBool() ? "true" : "false"; break;
            case Value::Type::Number:
            {
                char buf[64];
                const auto res = std::to_chars(buf, buf + sizeof(buf), v.asNumber());
                out.append(buf, res.ptr);
                break;
            }
            case Value::Type::String: dumpString(out, v.asString()); break;
            case Value::Type::Array:
            {
                const Array &a = v.asArray();
                bool scalars = true;
                for (const Value &e : a)
                    scalars = scalars && !e.isArray() && !e.isObject();
                if (a.empty())
                {
                    out += "[]";
                    break;
                }
                if (scalars) // short arrays of scalars on one line
                {
                    out += '[';
                    for (size_t i = 0; i < a.size(); ++i)
                    {
                        if (i) out += ", ";
                        dumpValue(out, a[i], indent);
                    }
                    out += ']';
                    break;
                }
                out += "[\n";
                for (size_t i = 0; i < a.size(); ++i)
                {
                    out += pad;
                    dumpValue(out, a[i], indent + 2);
                    out += i + 1 < a.size() ? ",\n" : "\n";
                }
                out += closePad + "]";
                break;
            }
            case Value::Type::Object:
            {
                const Object &o = v.asObject();
                if (o.empty())
                {
                    out += "{}";
                    break;
                }
                out += "{\n";
                for (size_t i = 0; i < o.size(); ++i)
                {
                    out += pad;
                    dumpString(out, o[i].first);
                    out += ": ";
                    dumpValue(out, o[i].second, indent + 2);
                    out += i + 1 < o.size() ? ",\n" : "\n";
                }
                out += closePad + "}";
                break;
            }
            }
        }
    }

    std::optional<Value> parse(std::string_view text, std::string *error)
    {
        if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
            static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF)
            text.remove_prefix(3); // tolerate a UTF-8 BOM (Notepad)
        return Parser(text).run(error);
    }

    std::string dump(const Value &v)
    {
        std::string out;
        dumpValue(out, v, 0);
        out += '\n';
        return out;
    }
}
