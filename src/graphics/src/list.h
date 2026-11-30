#pragma once

#include "object.h"

namespace lt::graphics {

// Métodos del dispositivo: reserva de órdenes, y lista con la forma de PC y la de consola.
HRESULT WINAPI allocator_create(This device, std::uint32_t kind, const Guid* asked, This* out);
HRESULT WINAPI list_create(This device, std::uint32_t nodes, std::uint32_t kind, This allocator, This pipeline,
    const Guid* asked, This* out);
HRESULT WINAPI list_create_x(This device, const void* description, This allocator, This pipeline, const Guid* asked,
    This* out);

// El juego ha enviado esta lista a una cola: lo que grabó pasa a la tarjeta.
void list_submit(This list);

// Pone en la tabla de la lista los métodos de estado que apuntan sus argumentos
// (list_state.cpp). `newer`: la tabla de la capa nueva de la consola.
void fill_state_methods(Table& made, bool newer);

} // namespace lt::graphics
