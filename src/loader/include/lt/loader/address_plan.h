#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace lt::loader {

enum class RangeClass : std::uint8_t {
    image,     // un ejecutable o biblioteca del juego
    code_zone, // código y datos de la capa pegados a una imagen
    reserved,  // guardado para el juego, todavía sin uso
};

enum class RangeBacking : std::uint8_t {
    none,           // solo direcciones: reservado, sin memoria detrás
    windows_image,  // lo mapea el cargador de Windows desde un fichero
    private_memory, // memoria de la capa
};

const char* class_name(RangeClass cls);
const char* backing_name(RangeBacking backing);

struct AddressRange {
    std::uint64_t begin = 0;
    std::uint64_t size = 0;
    std::string owner;
    RangeClass cls = RangeClass::reserved;
    RangeBacking backing = RangeBacking::none;

    std::uint64_t end() const { return begin + size; }
};

// El plan del espacio de direcciones: qué zonas tiene tomadas la capa para el juego y
// de quién es cada una. El anfitrión aparta al arrancar las que el juego necesita en un
// sitio fijo, antes de que nadie más pueda caer ahí.
class AddressPlan {
public:
    AddressPlan() = default;
    ~AddressPlan();
    AddressPlan(const AddressPlan&) = delete;
    AddressPlan& operator=(const AddressPlan&) = delete;

    // Aparta [begin, begin + size) sin memoria detrás. Falla si algo ya está ahí.
    bool reserve(std::string owner, RangeClass cls, std::uint64_t begin, std::uint64_t size, std::string& error);

    // Suelta una zona apartada con reserve(), justo antes de que su dueño la ocupe.
    bool release(std::uint64_t begin);

    // Apunta una zona que ha ocupado otro (Windows al cargar una imagen, la capa al
    // crear una zona de código).
    void record(std::string owner, RangeClass cls, RangeBacking backing, std::uint64_t begin, std::uint64_t size);
    void forget(std::uint64_t begin);

    const AddressRange* find(std::uint64_t address) const;
    const std::vector<AddressRange>& ranges() const { return ranges_; } // ordenadas por inicio

private:
    void insert(AddressRange range);

    std::vector<AddressRange> ranges_;
};

} // namespace lt::loader
