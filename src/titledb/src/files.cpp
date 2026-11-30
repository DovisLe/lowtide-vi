#include "lt/titledb/files.h"

#include <fstream>
#include <limits>
#include <system_error>

namespace lt::titledb {

std::string path_text(const std::filesystem::path& path)
{
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

bool read_file(const std::filesystem::path& path, std::vector<std::uint8_t>& out, std::string& error)
{
    out.clear();
    std::error_code code;
    if (!std::filesystem::is_regular_file(path, code)) {
        error = "no existe el fichero '" + path_text(path) + "'";
        return false;
    }
    const std::uintmax_t size = std::filesystem::file_size(path, code);
    if (code) {
        error = "no se puede consultar el tamaño de '" + path_text(path) + "'";
        return false;
    }
    if (size > std::numeric_limits<std::uint32_t>::max()) {
        error = "el fichero '" + path_text(path) + "' supera los 4 GiB";
        return false;
    }

    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        error = "no se puede abrir '" + path_text(path) + "'";
        return false;
    }
    out.resize(static_cast<std::size_t>(size));
    if (!out.empty()) {
        stream.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
        if (static_cast<std::size_t>(stream.gcount()) != out.size()) {
            error = "lectura incompleta de '" + path_text(path) + "'";
            out.clear();
            return false;
        }
    }
    return true;
}

bool write_file(const std::filesystem::path& path, std::span<const std::uint8_t> data, std::string& error)
{
    std::error_code code;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), code);
        if (code) {
            error = "no se puede crear la carpeta '" + path_text(path.parent_path()) + "'";
            return false;
        }
    }

    std::filesystem::path temporary = path;
    temporary += ".tmp";
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream) {
            error = "no se puede escribir en '" + path_text(temporary) + "'";
            return false;
        }
        if (!data.empty()) {
            stream.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        }
        stream.flush();
        if (!stream) {
            error = "escritura incompleta en '" + path_text(temporary) + "'";
            stream.close();
            std::filesystem::remove(temporary, code);
            return false;
        }
    }
    std::filesystem::rename(temporary, path, code);
    if (code) {
        error = "no se puede dejar el fichero en '" + path_text(path) + "'";
        std::filesystem::remove(temporary, code);
        return false;
    }
    return true;
}

} // namespace lt::titledb
