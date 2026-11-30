#pragma once

#include <string>
#include <vector>

#include "object.h"

namespace lt::graphics {

// Pone en la tabla del dispositivo la creación de operaciones de dibujo.
void fill_pipeline_methods(Table& device);

std::vector<std::string> pipeline_summary();

} // namespace lt::graphics
