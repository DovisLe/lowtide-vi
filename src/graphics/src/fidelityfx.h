#pragma once

#include <string>
#include <vector>

#include "lt/loader/title_loader.h"
#include "object.h"

namespace lt::graphics {

// Las cinco funciones de FidelityFX que el juego importa, atendidas por esta capa.
std::vector<loader::OwnExport> fidelityfx_exports();

std::vector<std::string> fidelityfx_summary();

} // namespace lt::graphics
