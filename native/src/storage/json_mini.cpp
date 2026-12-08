#include "json_mini.h"

#include <charconv>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace pr::json {

const Value& Value::operator[](std::string_view key) const {
    static const Value missing;
    const auto& entries = object();
    const auto it = entries.find(key);
    return it == entries.end() ? missing : it->second;
}

const Value::Array& Value::array() const {
    static const Array empty;
    const auto* result = std::get_if<Array>(&data);
    return result ? *result : empty;
}

const Value::Object& Value::object() const {
    static const Object empty;
    const auto* result = std::get_if<Object>(&data);
    return result ? *result : empty;
}

std::string_view Value::string(std::string_view fallback) const {
    const auto* result = std::get_if<std::string>(&data);
    return result ? std::string_view(*result) : fallback;
}

int64_t Value::integer(int64_t fallback) const {
    const auto* result = std::get_if<int64_t>(&data);
    return result ? *result : fallback;
}

double Value::number(double fallback) const {
    if (const auto* result = std::get_if<double>(&data)) return *result;
    if (const auto* result = std::get_if<int64_t>(&data)) return static_cast<double>(*result);
    return fallback;
}

bool Value::boolean(bool fallback) const {
    const auto* result = std::get_if<bool>(&data);
    return result ? *result : fallback;
}

bool valid_utf8(std::string_view text) {
    for (size_t i = 0; i < text.size();) {
        const auto first = static_cast<unsigned char>(text[i++]);
        if (first < 0x80) continue;
        if (first < 0xc2 || first > 0xf4) return false;
        const unsigned count = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
        if (text.size() - i < count) return false;
        unsigned code = first & (0x7fu >> (count + 1));
        for (unsigned j = 0; j < count; ++j) {
            const auto next = static_cast<unsigned char>(text[i++]);
            if ((next & 0xc0) != 0x80) return false;
            code = (code << 6) | (next & 0x3f);
        }
        if ((count == 2 && code < 0x800) || (count == 3 && code < 0x10000) ||
            (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff) return false;
    }
    return true;
}

namespace {

void append_utf8(std::string& out, unsigned code) {
    if (code < 0x80) {
        out += static_cast<char>(code);
        return;
    }
    const unsigned count = code < 0x800 ? 1 : code < 0x10000 ? 2 : 3;
    out += static_cast<char>((0xffu << (7 - count)) | (code >> (count * 6)));
    for (unsigned i = count; i > 0; --i)
        out += static_cast<char>(0x80 | ((code >> ((i - 1) * 6)) & 0x3f));
}

class Parser {
public:
    explicit Parser(std::string_view text) : rest_(text) {}

    Value document() {
        auto result = value(0);
        spaces();
        if (!rest_.empty()) fail();
        return result;
    }

private:
    std::string_view rest_;

    [[noreturn]] static void fail() { throw std::invalid_argument("Invalid JSON"); }

    char peek() const { return rest_.empty() ? '\0' : rest_.front(); }

    bool consume(char token) {
        if (rest_.empty() || rest_.front() != token) return false;
        rest_.remove_prefix(1);
        return true;
    }

    void require(char token) { if (!consume(token)) fail(); }

    void spaces() {
        while (!rest_.empty() && std::string_view(" \t\r\n").find(peek()) != std::string_view::npos)
            rest_.remove_prefix(1);
    }

    void literal(std::string_view token) {
        if (!rest_.starts_with(token)) fail();
        rest_.remove_prefix(token.size());
    }

    unsigned hex_quad() {
        unsigned code = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = peek();
            unsigned digit;
            if (c >= '0' && c <= '9') digit = c - '0';
            else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
            else fail();
            rest_.remove_prefix(1);
            code = (code << 4) | digit;
        }
        return code;
    }

    std::string string() {
        require('"');
        std::string out;
        while (!consume('"')) {
            const char c = peek();
            if (static_cast<unsigned char>(c) < 0x20) fail();
            rest_.remove_prefix(1);
            if (c != '\\') {
                out += c;
                continue;
            }
            const char escape = peek();
            if (rest_.empty()) fail();
            rest_.remove_prefix(1);
            switch (escape) {
            case '"': case '\\': case '/': out += escape; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                unsigned code = hex_quad();
                if (code >= 0xd800 && code <= 0xdbff) {
                    literal("\\u");
                    const unsigned low = hex_quad();
                    if (low < 0xdc00 || low > 0xdfff) fail();
                    code = 0x10000 + ((code - 0xd800) << 10) + low - 0xdc00;
                } else if (code >= 0xdc00 && code <= 0xdfff) fail();
                append_utf8(out, code);
                break;
            }
            default: fail();
            }
        }
        return out;
    }

    void digits() {
        if (peek() < '0' || peek() > '9') fail();
        do { rest_.remove_prefix(1); } while (peek() >= '0' && peek() <= '9');
    }

    Value number() {
        const auto start = rest_;
        consume('-');
        if (!consume('0')) digits();
        bool floating = consume('.');
        if (floating) digits();
        if (consume('e') || consume('E')) {
            floating = true;
            if (!consume('+')) consume('-');
            digits();
        }
        const auto* begin = start.data();
        const auto* end = begin + (start.size() - rest_.size());
        if (!floating) {
            int64_t result{};
            if (std::from_chars(begin, end, result).ec == std::errc{}) return result;
        }
        double result{};
        if (std::from_chars(begin, end, result).ec != std::errc{} || !std::isfinite(result)) fail();
        return result;
    }

    Value value(unsigned depth) {
        if (depth > 128) fail();
        spaces();
        switch (peek()) {
        case 'n': literal("null"); return nullptr;
        case 't': literal("true"); return true;
        case 'f': literal("false"); return false;
        case '"': return string();
        case '[': {
            require('[');
            Value::Array result;
            spaces();
            if (!consume(']')) {
                do { result.push_back(value(depth + 1)); spaces(); } while (consume(','));
                require(']');
            }
            return result;
        }
        case '{': {
            require('{');
            Value::Object result;
            spaces();
            if (!consume('}')) {
                do {
                    spaces();
                    auto key = string();
                    spaces();
                    require(':');
                    result.insert_or_assign(std::move(key), value(depth + 1));
                    spaces();
                } while (consume(','));
                require('}');
            }
            return result;
        }
        default: return number();
        }
    }
};

void quote(std::string& out, std::string_view value) {
    if (!valid_utf8(value)) throw std::invalid_argument("Invalid UTF-8");
    constexpr char hex[] = "0123456789abcdef";
    out += '"';
    for (unsigned char c : value) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                out += "\\u00";
                out += hex[c >> 4];
                out += hex[c & 15];
            } else out += static_cast<char>(c);
        }
    }
    out += '"';
}

void emit(std::string& out, const Value& value) {
    if (const auto* boolean = std::get_if<bool>(&value.data)) out += *boolean ? "true" : "false";
    else if (const auto* integer = std::get_if<int64_t>(&value.data)) out += std::to_string(*integer);
    else if (const auto* number = std::get_if<double>(&value.data)) {
        if (!std::isfinite(*number)) throw std::invalid_argument("Non-finite JSON number");
        char buffer[64];
        const auto result = std::to_chars(buffer, buffer + sizeof(buffer), *number);
        const std::string_view formatted(buffer, static_cast<size_t>(result.ptr - buffer));
        out += formatted;
        if (formatted.find_first_of(".eE") == std::string_view::npos) out += ".0";
    } else if (const auto* string = std::get_if<std::string>(&value.data)) quote(out, *string);
    else if (const auto* array = std::get_if<Value::Array>(&value.data)) {
        out += '[';
        bool first = true;
        for (const auto& item : *array) {
            if (!first) out += ',';
            first = false;
            emit(out, item);
        }
        out += ']';
    } else if (const auto* object = std::get_if<Value::Object>(&value.data)) {
        out += '{';
        bool first = true;
        for (const auto& [key, item] : *object) {
            if (!first) out += ',';
            first = false;
            quote(out, key);
            out += ':';
            emit(out, item);
        }
        out += '}';
    } else out += "null";
}

} // namespace

std::optional<Value> parse(std::string_view text) {
    if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
    if (!valid_utf8(text)) return std::nullopt;
    try { return Parser(text).document(); }
    catch (const std::invalid_argument&) { return std::nullopt; }
}

std::string serialize(const Value& value) {
    std::string out;
    emit(out, value);
    return out;
}

} // namespace pr::json
