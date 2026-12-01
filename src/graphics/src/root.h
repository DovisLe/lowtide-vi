#pragma once

#include <string>
#include <vector>

#include "lt/loader/title_loader.h"
#include "object.h"

namespace lt::graphics {

namespace host {
struct TitleRoot;
}

// La firma de raíz del juego ya leída (qué es cada parámetro); nulo si el objeto no es
// una firma de raíz o no se dejó leer. Vive lo que viva el objeto.
const host::TitleRoot* title_root_of(This root);

// Pone en la tabla del dispositivo la creación de firmas raíz, firmas de órdenes
// indirectas y montones de consultas.
void fill_root_methods(Table& device);

// Las funciones de la consola que empaquetan y leen firmas raíz.
std::vector<loader::OwnExport> root_exports();

std::vector<std::string> root_summary();

} // namespace lt::graphics
