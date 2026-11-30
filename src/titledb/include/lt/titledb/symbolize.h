#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "lt/titledb/database.h"
#include "lt/titledb/names.h"

namespace lt::titledb {

struct Resolved {
    bool in_image = false;
    std::uint32_t rva = 0;

    // Fila de la tabla que contiene la dirección, o nullptr si no cae en ninguna.
    const FunctionRow* row = nullptr;
    // Función a la que pertenece: `row` salvo en los fragmentos, donde es su padre. Queda
    // a nullptr si el fragmento es huérfano.
    const FunctionRow* function = nullptr;
    std::uint32_t offset = 0; // desde el inicio de `row`

    const NameEntry* name = nullptr;      // nombre puesto a mano, si lo hay
    // Exportación que empieza en `function`, o justo en la dirección si no hay fila: las
    // funciones hoja no figuran en la tabla de funciones.
    const PeExport* exported = nullptr;
    const PeImport* import_slot = nullptr; // la dirección cae en una casilla de importación
};

// Traduce direcciones a nombres y nombres a direcciones. No copia nada: la base y la
// tabla de nombres deben seguir vivas mientras se use.
class Symbolizer {
public:
    explicit Symbolizer(const TitleDb& db, const NameTable* names = nullptr);

    Resolved resolve(std::uint32_t rva) const;

    // Nombre de una función por su inicio: el puesto a mano, si no el exportado, y si no
    // "fn_" seguido de la dirección relativa en ocho dígitos.
    std::string function_name(std::uint32_t function_rva) const;

    // Texto para una persona: "nombre+0x1c", "nombre[frag 0x00001234]+0x8",
    // "imp:biblioteca!funcion", "imagen+0x1234" o "fuera de la imagen".
    std::string describe(std::uint32_t rva) const;
    std::string describe_address(std::uint64_t address) const;

    // Acepta lo mismo que devuelve function_name().
    bool address_of(std::string_view name, std::uint32_t& rva) const;

private:
    const PeExport* export_at(std::uint32_t rva) const;

    const TitleDb& db_;
    const NameTable* names_;
    std::vector<const PeExport*> exports_by_rva_;
    std::vector<const PeImport*> imports_by_slot_;
};

} // namespace lt::titledb
