#pragma once

#include <string>
#include <vector>

#include "object.h"
#include "resource_types.h"

namespace lt::graphics {

// Pone en la tabla del dispositivo los métodos de recursos.
void fill_resource_methods(Table& device);

// La memoria de un búfer, si `resource` lo es y la tiene.
bool resource_bytes(This resource, std::uint8_t*& data, std::uint64_t& size);

// Dónde está la memoria de un recurso (búfer o textura); 0 si no tiene.
std::uint64_t resource_address(This resource);

// La descripción con que el juego creó un recurso.
bool resource_describe(This resource, ResourceDescription& out);

std::vector<std::string> resource_summary();

} // namespace lt::graphics
