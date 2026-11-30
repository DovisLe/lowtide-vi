#pragma once

#include "object.h"

namespace lt::graphics {

// Método del dispositivo: crea una señal con un valor inicial.
HRESULT WINAPI fence_create(This device, std::uint64_t initial, std::uint32_t flags, const Guid* asked, This* out);

// Lleva la señal a `value` y avisa a quien esperaba.
void fence_set(This fence, std::uint64_t value);

} // namespace lt::graphics
