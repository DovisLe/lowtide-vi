#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <vector>

// Utilidades internas. Windows x64 es siempre little-endian, así que leer y escribir
// enteros con memcpy ya produce el orden de bytes del formato.

namespace lt::titledb::detail {

template <class T>
bool load_le(std::span<const std::uint8_t> data, std::size_t offset, T& value)
{
    if (offset > data.size() || sizeof(T) > data.size() - offset) {
        return false;
    }
    std::memcpy(&value, data.data() + offset, sizeof(T));
    return true;
}

template <class T>
T peek_le(const std::uint8_t* bytes)
{
    T value{};
    std::memcpy(&value, bytes, sizeof(T));
    return value;
}

template <class T>
void append_le(std::vector<std::uint8_t>& out, T value)
{
    const std::size_t at = out.size();
    out.resize(at + sizeof(T));
    std::memcpy(out.data() + at, &value, sizeof(T));
}

inline std::string hex(std::uint64_t value, int width = 0)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "0x%0*llx", width, static_cast<unsigned long long>(value));
    return buffer;
}

inline bool is_power_of_two(std::uint32_t value)
{
    return value != 0 && (value & (value - 1)) == 0;
}

} // namespace lt::titledb::detail
