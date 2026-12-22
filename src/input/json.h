// Minimal JSON value + strict reader/writer (RFC 8259 subset: no comments, UTF-8 passthrough,
// \uXXXX escapes incl. surrogate pairs decoded to UTF-8). Enough for input.json.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace sr::input::json
{
    class Value;
    using Array = std::vector<Value>;
    using Object = std::vector<std::pair<std::string, Value>>; // insertion order preserved

    class Value
    {
    public:
        enum class Type { Null, Bool, Number, String, Array, Object };

        Value() = default;
        Value(std::nullptr_t) {}
        Value(bool b) : m_data(b) {}
        Value(double d) : m_data(d) {}
        Value(int i) : m_data(static_cast<double>(i)) {}
        Value(const char *s) : m_data(std::string(s)) {}
        Value(std::string s) : m_data(std::move(s)) {}
        Value(Array a) : m_data(std::make_shared<Array>(std::move(a))) {}
        Value(Object o) : m_data(std::make_shared<Object>(std::move(o))) {}

        // Shortest decimal text that round-trips the float (so 0.15f is written as 0.15).
        static Value fromFloat(float f);

        Type type() const { return static_cast<Type>(m_data.index()); }
        bool isNull() const { return type() == Type::Null; }
        bool isBool() const { return type() == Type::Bool; }
        bool isNumber() const { return type() == Type::Number; }
        bool isString() const { return type() == Type::String; }
        bool isArray() const { return type() == Type::Array; }
        bool isObject() const { return type() == Type::Object; }

        bool asBool() const { return std::get<bool>(m_data); }
        double asNumber() const { return std::get<double>(m_data); }
        const std::string &asString() const { return std::get<std::string>(m_data); }
        const Array &asArray() const { return *std::get<std::shared_ptr<Array>>(m_data); }
        const Object &asObject() const { return *std::get<std::shared_ptr<Object>>(m_data); }

        // Object lookup; nullptr if not an object or key missing.
        const Value *find(std::string_view key) const;

    private:
        std::variant<std::monostate, bool, double, std::string, std::shared_ptr<Array>, std::shared_ptr<Object>> m_data;
    };

    // Returns nullopt and sets `error` (with byte offset) on malformed input.
    std::optional<Value> parse(std::string_view text, std::string *error = nullptr);
    // Pretty-printed with 2-space indent and a trailing newline.
    std::string dump(const Value &v);
}
