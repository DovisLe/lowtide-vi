#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>

// La forma de las estructuras del juego, leída del fichero local (`port.tsv`): una línea
// por valor, nombre y valor en hexadecimal, `#` comenta.
namespace lt::port {

using Layout = std::map<std::string, std::uint64_t>;

bool load_layout(const std::filesystem::path& path, Layout& out, std::string& error);

// Lee valores seguidos del fichero de formas. El primero que falte deja el error y los
// siguientes ya no se leen.
class Reader {
public:
    Reader(const Layout& layout, std::string& error) : layout_(layout), error_(error) {}

    template <typename T>
    Reader& operator()(const std::string& name, T& out)
    {
        std::uint64_t value = 0;
        if (take(name, value)) {
            out = static_cast<T>(value);
        }
        return *this;
    }

    bool ok() const { return ok_; }
    bool has(const std::string& name) const { return layout_.find(name) != layout_.end(); }

private:
    bool take(const std::string& name, std::uint64_t& out);

    const Layout& layout_;
    std::string& error_;
    bool ok_ = true;
};

} // namespace lt::port
