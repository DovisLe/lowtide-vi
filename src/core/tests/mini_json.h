#pragma once

// Lector de JSON estricto y mínimo, solo para comprobar lo que emite la telemetría.
// No es parte de la biblioteca: rechaza todo lo que RFC 8259 no admite, incluidos los
// caracteres de control sin escapar y el UTF-8 mal formado.

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace lt_test::json {

struct Value {
    enum class Kind { Null, Bool, Number, String, Array, Object };

    Kind kind = Kind::Null;
    bool boolean = false;
    std::string text;               // cadena ya decodificada, o el literal del número
    std::vector<std::string> keys;  // solo objetos; en paralelo con `items`
    std::vector<Value> items;       // elementos de la lista o valores del objeto

    [[nodiscard]] const Value* find(std::string_view key) const {
        if (kind != Kind::Object) {
            return nullptr;
        }
        for (std::size_t i = 0; i < keys.size(); ++i) {
            if (keys[i] == key) {
                return &items[i];
            }
        }
        return nullptr;
    }

    // Número entero sin signo exacto; `ok` queda a false si no lo es.
    [[nodiscard]] std::uint64_t as_uint(bool& ok) const {
        std::uint64_t value = 0;
        if (kind != Kind::Number) {
            ok = false;
            return 0;
        }
        const char* const end = text.data() + text.size();
        const auto result = std::from_chars(text.data(), end, value);
        if (result.ec != std::errc{} || result.ptr != end) {
            ok = false;
            return 0;
        }
        return value;
    }
};

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    bool parse(Value& out) {
        skip_space();
        if (!parse_value(out, 0)) {
            return false;
        }
        skip_space();
        if (pos_ != text_.size()) {
            return set_error("trailing characters after the value");
        }
        return true;
    }

    [[nodiscard]] const std::string& error() const { return error_; }

private:
    static constexpr int max_depth = 64;

    bool set_error(const char* what) {
        if (error_.empty()) {
            error_ = std::string(what) + " at offset " + std::to_string(pos_);
        }
        return false;
    }

    [[nodiscard]] bool at_end() const { return pos_ >= text_.size(); }
    [[nodiscard]] unsigned char peek() const { return static_cast<unsigned char>(text_[pos_]); }

    void skip_space() {
        while (!at_end()) {
            const unsigned char c = peek();
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
                break;
            }
            ++pos_;
        }
    }

    bool consume_literal(std::string_view word) {
        if (text_.substr(pos_, word.size()) != word) {
            return set_error("unknown literal");
        }
        pos_ += word.size();
        return true;
    }

    bool parse_value(Value& out, int depth) {
        if (depth > max_depth) {
            return set_error("nesting too deep");
        }
        if (at_end()) {
            return set_error("unexpected end of input");
        }
        switch (peek()) {
        case '{':
            return parse_object(out, depth);
        case '[':
            return parse_array(out, depth);
        case '"':
            out.kind = Value::Kind::String;
            return parse_string(out.text);
        case 't':
            out.kind = Value::Kind::Bool;
            out.boolean = true;
            return consume_literal("true");
        case 'f':
            out.kind = Value::Kind::Bool;
            out.boolean = false;
            return consume_literal("false");
        case 'n':
            out.kind = Value::Kind::Null;
            return consume_literal("null");
        default:
            return parse_number(out);
        }
    }

    bool parse_object(Value& out, int depth) {
        out.kind = Value::Kind::Object;
        ++pos_;
        skip_space();
        if (!at_end() && peek() == '}') {
            ++pos_;
            return true;
        }
        for (;;) {
            skip_space();
            if (at_end() || peek() != '"') {
                return set_error("expected a member name");
            }
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_space();
            if (at_end() || peek() != ':') {
                return set_error("expected ':'");
            }
            ++pos_;
            skip_space();
            Value member;
            if (!parse_value(member, depth + 1)) {
                return false;
            }
            out.keys.push_back(std::move(key));
            out.items.push_back(std::move(member));
            skip_space();
            if (at_end()) {
                return set_error("unterminated object");
            }
            if (peek() == ',') {
                ++pos_;
                continue;
            }
            if (peek() == '}') {
                ++pos_;
                return true;
            }
            return set_error("expected ',' or '}'");
        }
    }

    bool parse_array(Value& out, int depth) {
        out.kind = Value::Kind::Array;
        ++pos_;
        skip_space();
        if (!at_end() && peek() == ']') {
            ++pos_;
            return true;
        }
        for (;;) {
            skip_space();
            Value element;
            if (!parse_value(element, depth + 1)) {
                return false;
            }
            out.items.push_back(std::move(element));
            skip_space();
            if (at_end()) {
                return set_error("unterminated array");
            }
            if (peek() == ',') {
                ++pos_;
                continue;
            }
            if (peek() == ']') {
                ++pos_;
                return true;
            }
            return set_error("expected ',' or ']'");
        }
    }

    bool parse_number(Value& out) {
        const std::size_t start = pos_;
        const auto digits = [&]() {
            std::size_t count = 0;
            while (!at_end() && peek() >= '0' && peek() <= '9') {
                ++pos_;
                ++count;
            }
            return count;
        };

        if (!at_end() && peek() == '-') {
            ++pos_;
        }
        if (at_end()) {
            return set_error("expected a number");
        }
        if (peek() == '0') {
            ++pos_;
        } else if (digits() == 0) {
            return set_error("expected a value");
        }
        if (!at_end() && peek() == '.') {
            ++pos_;
            if (digits() == 0) {
                return set_error("expected digits after '.'");
            }
        }
        if (!at_end() && (peek() == 'e' || peek() == 'E')) {
            ++pos_;
            if (!at_end() && (peek() == '+' || peek() == '-')) {
                ++pos_;
            }
            if (digits() == 0) {
                return set_error("expected digits in the exponent");
            }
        }
        out.kind = Value::Kind::Number;
        out.text.assign(text_.substr(start, pos_ - start));
        return true;
    }

    bool parse_hex4(std::uint32_t& value) {
        if (text_.size() - pos_ < 4) {
            return set_error("truncated \\u escape");
        }
        value = 0;
        for (int i = 0; i < 4; ++i) {
            const unsigned char c = peek();
            std::uint32_t digit = 0;
            if (c >= '0' && c <= '9') {
                digit = static_cast<std::uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                digit = static_cast<std::uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                digit = static_cast<std::uint32_t>(c - 'A' + 10);
            } else {
                return set_error("bad hex digit in \\u escape");
            }
            value = value * 16 + digit;
            ++pos_;
        }
        return true;
    }

    static void append_utf8(std::string& out, std::uint32_t code) {
        if (code < 0x80) {
            out.push_back(static_cast<char>(code));
        } else if (code < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (code >> 6)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else if (code < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (code >> 12)));
            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (code >> 18)));
            out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        }
    }

    // Copia una secuencia UTF-8 de varios bytes comprobando que está bien formada.
    bool copy_utf8_sequence(std::string& out) {
        const unsigned char lead = peek();
        std::size_t length = 0;
        std::uint32_t code = 0;
        std::uint32_t minimum = 0;
        if (lead >= 0xC0 && lead <= 0xDF) {
            length = 2;
            code = lead & 0x1Fu;
            minimum = 0x80;
        } else if (lead >= 0xE0 && lead <= 0xEF) {
            length = 3;
            code = lead & 0x0Fu;
            minimum = 0x800;
        } else if (lead >= 0xF0 && lead <= 0xF7) {
            length = 4;
            code = lead & 0x07u;
            minimum = 0x10000;
        } else {
            return set_error("invalid UTF-8 lead byte");
        }
        if (text_.size() - pos_ < length) {
            return set_error("truncated UTF-8 sequence");
        }
        for (std::size_t i = 1; i < length; ++i) {
            const unsigned char tail = static_cast<unsigned char>(text_[pos_ + i]);
            if ((tail & 0xC0u) != 0x80u) {
                return set_error("invalid UTF-8 continuation byte");
            }
            code = (code << 6) | (tail & 0x3Fu);
        }
        if (code < minimum || code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) {
            return set_error("invalid UTF-8 code point");
        }
        out.append(text_.substr(pos_, length));
        pos_ += length;
        return true;
    }

    bool parse_string(std::string& out) {
        ++pos_;  // comilla de apertura
        for (;;) {
            if (at_end()) {
                return set_error("unterminated string");
            }
            const unsigned char c = peek();
            if (c == '"') {
                ++pos_;
                return true;
            }
            if (c < 0x20) {
                return set_error("raw control character inside a string");
            }
            if (c >= 0x80) {
                if (!copy_utf8_sequence(out)) {
                    return false;
                }
                continue;
            }
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                ++pos_;
                continue;
            }

            ++pos_;
            if (at_end()) {
                return set_error("unterminated escape");
            }
            const unsigned char escape = peek();
            ++pos_;
            switch (escape) {
            case '"':
                out.push_back('"');
                break;
            case '\\':
                out.push_back('\\');
                break;
            case '/':
                out.push_back('/');
                break;
            case 'b':
                out.push_back('\b');
                break;
            case 'f':
                out.push_back('\f');
                break;
            case 'n':
                out.push_back('\n');
                break;
            case 'r':
                out.push_back('\r');
                break;
            case 't':
                out.push_back('\t');
                break;
            case 'u': {
                std::uint32_t code = 0;
                if (!parse_hex4(code)) {
                    return false;
                }
                if (code >= 0xDC00 && code <= 0xDFFF) {
                    return set_error("lone low surrogate");
                }
                if (code >= 0xD800 && code <= 0xDBFF) {
                    if (text_.substr(pos_, 2) != "\\u") {
                        return set_error("high surrogate without its pair");
                    }
                    pos_ += 2;
                    std::uint32_t low = 0;
                    if (!parse_hex4(low)) {
                        return false;
                    }
                    if (low < 0xDC00 || low > 0xDFFF) {
                        return set_error("high surrogate without its pair");
                    }
                    code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                }
                append_utf8(out, code);
                break;
            }
            default:
                return set_error("unknown escape");
            }
        }
    }

    std::string_view text_;
    std::size_t pos_ = 0;
    std::string error_;
};

// Devuelve true si `text` es exactamente un valor JSON. Si no, `error` dice por qué.
inline bool parse(std::string_view text, Value& out, std::string& error) {
    Parser parser(text);
    out = Value{};
    if (parser.parse(out)) {
        return true;
    }
    error = parser.error();
    return false;
}

}  // namespace lt_test::json
