#pragma once

#include "object.h"

namespace lt::graphics {

// Métodos del dispositivo: cola con la descripción de PC y con la de la consola.
HRESULT WINAPI queue_create(This device, const void* description, const Guid* asked, This* out);
HRESULT WINAPI queue_create_x(This device, const void* description, const Guid* asked, This* out);

} // namespace lt::graphics
