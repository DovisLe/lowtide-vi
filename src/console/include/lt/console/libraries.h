#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "lt/loader/title_loader.h"

// Las bibliotecas que el juego carga por su cuenta, a la vista.
//
// El juego no lo importa todo: algunas bibliotecas las busca él mismo al arrancar
// (LoadLibrary*, GetModuleHandle*) y sus funciones por nombre (GetProcAddress). Estas
// versiones apuntan cada nombre pedido (una vez, con quién lo pidió y cuándo) y siguen
// pasando la petición a Windows, salvo las bibliotecas que la capa contesta ella misma
// (`set_library_answerer`).
namespace lt::console {

// `underneath` son las funciones propias que ya hay para estas mismas importaciones
// (las de identidad del proceso): GetModuleHandleA/W siguen pasando por ellas.
std::vector<loader::OwnExport> libraries_exports(const std::vector<loader::OwnExport>& underneath);

// Una biblioteca que no es de Windows y que contesta la capa: `load` devuelve su
// manejador (o nulo si no es suya) y `find` sus funciones por nombre.
struct LibraryAnswerer {
    void* (*load)(const std::wstring& name) = nullptr;
    void* (*find)(void* module, const char* name) = nullptr;
};
void set_library_answerer(const LibraryAnswerer& answerer);

// Las funciones propias de la capa: una búsqueda por nombre en una biblioteca de Windows
// da la nuestra si la hay, como al enlazar las importaciones (si no, saltaría la
// vigilancia de la red o de las rutas).
void set_library_overrides(const std::vector<loader::OwnExport>& own);

struct LibraryAsk {
    std::string how;      // LoadLibraryExW, GetProcAddress...
    std::string name;     // lo pedido (en GetProcAddress, "biblioteca!función")
    bool found = false;   // si hubo respuesta la primera vez
    std::uint64_t caller = 0;
    unsigned long long count = 0;
    double first_seconds = 0; // desde el arranque
};
std::vector<LibraryAsk> library_asks();

} // namespace lt::console
