#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "object.h"

namespace lt::graphics {

namespace host {
struct PipelineDescription;
}

// Pone en la tabla del dispositivo la creación de operaciones de dibujo.
void fill_pipeline_methods(Table& device);

// Lo que se guardó de una operación del juego para crearla en la tarjeta; nulo si el
// objeto no es una operación.
const host::PipelineDescription* pipeline_description(This pipeline);

// Dónde están los programas precompilados del juego con su índice (la carpeta
// `precompiled` de la caché de la capa de referencia): sin ella, las operaciones
// precompiladas se rechazan.
void use_precompiled(const std::filesystem::path& folder);

std::vector<std::string> pipeline_summary();

} // namespace lt::graphics
