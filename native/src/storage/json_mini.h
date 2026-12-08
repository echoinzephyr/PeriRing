#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace pr::json {

struct Value {
    using Array = std::vector<Value>;
    using Object = std::map<std::string, Value, std::less<>>;
    std::variant<std::nullptr_t, bool, int64_t, double, std::string, Array, Object> data{nullptr};

    Value() = default;
    Value(std::nullptr_t) {}
    Value(bool value) : data(value) {}
    Value(int value) : data(static_cast<int64_t>(value)) {}
    Value(int64_t value) : data(value) {}
    Value(double value) : data(value) {}
    Value(const char* value) : data(std::string(value)) {}
    Value(std::string_view value) : data(std::string(value)) {}
    Value(std::string value) : data(std::move(value)) {}
    Value(Array value) : data(std::move(value)) {}
    Value(Object value) : data(std::move(value)) {}

    bool operator==(const Value&) const = default;
    const Value& operator[](std::string_view key) const;
    const Array& array() const;
    const Object& object() const;
    std::string_view string(std::string_view fallback = {}) const;
    int64_t integer(int64_t fallback = 0) const;
    double number(double fallback = 0) const;
    bool boolean(bool fallback = false) const;
};

bool valid_utf8(std::string_view text);
std::optional<Value> parse(std::string_view text);
std::string serialize(const Value& value);

} // namespace pr::json
