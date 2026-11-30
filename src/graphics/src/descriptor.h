#pragma once

#include <string>
#include <vector>

#include "object.h"

namespace lt::graphics {

// Pone en la tabla del dispositivo los métodos de montones de descriptores y de vistas.
void fill_descriptor_methods(Table& device);

// La vista de destino apuntada en un hueco: qué recurso mira y con qué formato (0 = el
// del propio recurso). Falso si en el hueco no hay una vista de destino de color.
bool target_of(std::uint64_t handle, This& resource, std::uint32_t& view_format);

std::vector<std::string> descriptor_summary();

} // namespace lt::graphics
