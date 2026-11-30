#include "lt/core/json.h"

#include <charconv>
#include <cstddef>

namespace lt {

namespace {

// Longitud de la secuencia UTF-8 bien formada que empieza en `pos`, o 0 si no lo es.
// Rechaza formas sobrelargas, sustitutos y valores por encima de U+10FFFF.
std::size_t utf8_sequence_length(std::string_view text, std::size_t pos) {
    const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(text[i]); };
    const auto is_tail = [&](std::size_t i) {
        return i < text.size() && (byte(i) & 0xC0u) == 0x80u;
    };

    const unsigned char lead = byte(pos);
    if (lead < 0x80u) {
        return 1;
    }
    if (lead >= 0xC2u && lead <= 0xDFu) {
        return is_tail(pos + 1) ? 2 : 0;
    }
    if (lead >= 0xE0u && lead <= 0xEFu) {
        if (!is_tail(pos + 1) || !is_tail(pos + 2)) {
            return 0;
        }
        const unsigned char second = byte(pos + 1);
        if (lead == 0xE0u && second < 0xA0u) {
            return 0;
        }
        if (lead == 0xEDu && second > 0x9Fu) {
            return 0;
        }
        return 3;
    }
    if (lead >= 0xF0u && lead <= 0xF4u) {
        if (!is_tail(pos + 1) || !is_tail(pos + 2) || !is_tail(pos + 3)) {
            return 0;
        }
        const unsigned char second = byte(pos + 1);
        if (lead == 0xF0u && second < 0x90u) {
            return 0;
        }
        if (lead == 0xF4u && second > 0x8Fu) {
            return 0;
        }
        return 4;
    }
    return 0;
}

template <class T>
void append_number(std::string& out, T value) {
    char buffer[24];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out.append(buffer, result.ptr);
}

}  // namespace

void append_json_string(std::string& out, std::string_view text) {
    static constexpr char hex_digits[] = "0123456789abcdef";

    out.push_back('"');
    std::size_t pos = 0;
    while (pos < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[pos]);
        if (c < 0x80u) {
            switch (c) {
            case '"':
                out.append("\\\"");
                break;
            case '\\':
                out.append("\\\\");
                break;
            case '\b':
                out.append("\\b");
                break;
            case '\f':
                out.append("\\f");
                break;
            case '\n':
                out.append("\\n");
                break;
            case '\r':
                out.append("\\r");
                break;
            case '\t':
                out.append("\\t");
                break;
            default:
                // 0x7F no lo exige JSON, pero escapado no rompe terminales ni visores.
                if (c < 0x20u || c == 0x7Fu) {
                    out.append("\\u00");
                    out.push_back(hex_digits[c >> 4]);
                    out.push_back(hex_digits[c & 0x0Fu]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
            }
            ++pos;
            continue;
        }

        const std::size_t length = utf8_sequence_length(text, pos);
        if (length == 0) {
            out.append("\\ufffd");
            ++pos;
        } else {
            out.append(text.substr(pos, length));
            pos += length;
        }
    }
    out.push_back('"');
}

void append_json_uint(std::string& out, std::uint64_t value) {
    append_number(out, value);
}

void append_json_int(std::string& out, std::int64_t value) {
    append_number(out, value);
}

}  // namespace lt
