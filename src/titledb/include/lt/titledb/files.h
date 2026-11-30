#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace lt::titledb {

// Ruta como texto UTF-8, para mensajes.
std::string path_text(const std::filesystem::path& path);

bool read_file(const std::filesystem::path& path, std::vector<std::uint8_t>& out, std::string& error);

// Escribe en un fichero vecino y lo renombra, para no dejar nunca uno a medias.
bool write_file(const std::filesystem::path& path, std::span<const std::uint8_t> data, std::string& error);

} // namespace lt::titledb
