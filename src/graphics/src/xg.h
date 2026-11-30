#pragma once

#include <string>
#include <vector>

#include "lt/loader/title_loader.h"

namespace lt::graphics {

// Las dos funciones de la biblioteca de orden de texturas que importa el juego.
std::vector<loader::OwnExport> xg_exports();

std::vector<std::string> xg_summary();

} // namespace lt::graphics
