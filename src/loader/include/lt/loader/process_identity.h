#pragma once

#include <filesystem>
#include <vector>

#include "lt/loader/title_loader.h"

namespace lt::loader {

// El juego vive dentro del proceso del anfitrión, pero cree ser el ejecutable del
// proceso. Estas son las funciones propias que sostienen esa idea: las que responden a
// "¿cuál es el ejecutable?" con el juego y no con el anfitrión, y la que evita que el
// juego le quite al anfitrión el tratamiento de los fallos.
//
// Valen para cualquier biblioteca de la que el juego las importe.
std::vector<OwnExport> process_identity_exports();

// A partir de aquí, "el ejecutable del proceso" es la imagen cargada en `title_base`,
// y su fichero es `executable`.
void set_process_identity(void* title_base, const std::filesystem::path& executable);

// El filtro de fallos que el juego ha intentado instalar, o nullptr.
void* title_exception_filter();

} // namespace lt::loader
