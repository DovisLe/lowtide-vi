#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "lt/hook/code_zone.h"

namespace lt::loader {

// Descripciones de pila del código que el cargador escribe en su zona. Se van apuntando
// mientras se escribe el código y se entregan a Windows de una vez, al terminar.
//
// El código que no baja la pila ni llama a nadie no necesita entrada: sin ella, Windows
// lo trata como una función hoja, y acierta.
class ZoneUnwind {
public:
    explicit ZoneUnwind(hook::CodeZone& zone) : zone_(zone) {}
    ~ZoneUnwind();

    ZoneUnwind(const ZoneUnwind&) = delete;
    ZoneUnwind& operator=(const ZoneUnwind&) = delete;

    // Copia `info` (una UNWIND_INFO completa) a la zona y devuelve su sitio; nullptr si
    // no cabe.
    const std::uint8_t* store_info(const std::vector<std::uint8_t>& info);

    // [begin, begin + size) se desenrolla con `info`, que debe estar en la zona.
    void add(const std::uint8_t* begin, std::size_t size, const std::uint8_t* info);

    // Entrega la tabla a Windows. Solo una vez; después no se añade nada.
    bool publish();
    bool published() const { return table_ != nullptr || entries_.empty(); }
    std::size_t count() const { return entries_.size(); }

private:
    struct Entry {
        std::uint32_t begin = 0;
        std::uint32_t end = 0;
        std::uint32_t info = 0;
    };

    hook::CodeZone& zone_;
    std::vector<Entry> entries_;
    void* table_ = nullptr;
};

// Descripción de pila de "solo se han bajado `bytes` de pila", para código que no
// pertenece a ninguna función con marco. `bytes` debe ser múltiplo de 8, de 8 a 128.
std::vector<std::uint8_t> unwind_info_for_alloc(std::uint32_t bytes);

// Descripción de pila de una función vista desde su cuerpo: todos sus códigos de prólogo
// ya aplicados, más `extra_bytes` de pila bajados después. Sirve para código nuestro que
// se ejecuta en mitad de esa función. `info` es su UNWIND_INFO en la imagen cargada en
// `image_base`. Devuelve false si la descripción tiene algo que no se sabe copiar.
bool unwind_info_as_body(const std::uint8_t* image_base, const std::uint8_t* info, std::uint32_t extra_bytes,
    std::vector<std::uint8_t>& out);

} // namespace lt::loader
