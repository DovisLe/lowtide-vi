#pragma once

#include "object.h"

namespace lt::graphics {

// El único dispositivo del proceso, como en la consola.
This device();
bool is_device_interface(const Guid* asked);

// El juego pidió el dispositivo por su nivel más nuevo: listas y colas tienen dos
// métodos más cada una.
bool newer_layouts();

// La versión de interfaz que pasó el juego al crear el dispositivo (0 = aún no creado).
std::uint32_t interface_version();
bool interface_version_checked();

} // namespace lt::graphics
