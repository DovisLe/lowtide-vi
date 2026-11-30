#pragma once

#include <string>
#include <vector>

#include "lt/loader/title_loader.h"
#include "object.h"

namespace lt::graphics {

// Pone en la tabla del dispositivo la creación de firmas raíz, firmas de órdenes
// indirectas y montones de consultas.
void fill_root_methods(Table& device);

// Las funciones de la consola que empaquetan y leen firmas raíz.
std::vector<loader::OwnExport> root_exports();

std::vector<std::string> root_summary();

} // namespace lt::graphics
