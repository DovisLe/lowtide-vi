#include "layout.h"

#include <fstream>
#include <sstream>

namespace lt::port {

bool load_layout(const std::filesystem::path& path, Layout& out, std::string& error)
{
    std::ifstream file(path);
    if (!file) {
        error = "no se puede leer el fichero de formas: " + path.string();
        return false;
    }
    std::string line;
    for (int number = 1; std::getline(file, line); ++number) {
        const std::size_t comment = line.find('#');
        if (comment != std::string::npos) {
            line.erase(comment);
        }
        std::istringstream fields(line);
        std::string name;
        std::string value;
        if (!(fields >> name)) {
            continue;
        }
        if (!(fields >> value)) {
            error = "fichero de formas, línea " + std::to_string(number) + ": falta el valor";
            return false;
        }
        try {
            out[name] = std::stoull(value, nullptr, 16);
        } catch (const std::exception&) {
            error = "fichero de formas, línea " + std::to_string(number) + ": valor no hexadecimal";
            return false;
        }
    }
    return true;
}

bool Reader::take(const std::string& name, std::uint64_t& out)
{
    if (!ok_) {
        return false;
    }
    const auto found = layout_.find(name);
    if (found == layout_.end()) {
        error_ = "al fichero de formas le falta «" + name + "»";
        ok_ = false;
        return false;
    }
    out = found->second;
    return true;
}

} // namespace lt::port
