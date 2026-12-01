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

// De una firma de órdenes indirectas del juego: la clase de su primer argumento (0
// dibujo, 1 dibujo con índices, 2 cálculo, 10 mallas, 105 cálculo de una pasada) y los
// bytes de cada orden. Falso si el objeto no lo es.
bool command_signature_of(This signature, std::uint32_t& kind, std::uint32_t& stride);

// Pone en la tabla del dispositivo la creación de firmas raíz, firmas de órdenes
// indirectas y montones de consultas.
void fill_root_methods(Table& device);

// Las funciones de la consola que empaquetan y leen firmas raíz.
std::vector<loader::OwnExport> root_exports();

std::vector<std::string> root_summary();

} // namespace lt::graphics
