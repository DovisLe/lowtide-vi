#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace lt {

// Añade `text` como cadena JSON, con sus comillas. La entrada se trata como UTF-8;
// los bytes que no lo sean salen como U+FFFD para que la línea siga siendo JSON válido.
void append_json_string(std::string& out, std::string_view text);

void append_json_uint(std::string& out, std::uint64_t value);
void append_json_int(std::string& out, std::int64_t value);

}  // namespace lt
