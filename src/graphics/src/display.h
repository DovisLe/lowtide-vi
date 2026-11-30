#pragma once

#include "lt/graphics/graphics.h"
#include "object.h"

namespace lt::graphics {

// El objeto que el dispositivo gráfico entrega cuando se le pide su lado de pantalla.
This display_device();
bool is_display_interface(const Guid* asked);

} // namespace lt::graphics
