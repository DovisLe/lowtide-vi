#pragma once

#include <string>
#include <vector>

#include "host/host.h"
#include "object.h"

namespace lt::graphics {

// Pone en la tabla del dispositivo los métodos de montones de descriptores y de vistas.
void fill_descriptor_methods(Table& device);

// La vista de destino apuntada en un hueco: qué recurso mira y con qué formato (0 = el
// del propio recurso). Falso si en el hueco no hay una vista de destino de color.
bool target_of(std::uint64_t handle, This& resource, std::uint32_t& view_format);

// Lo mismo para una vista de profundidad.
bool depth_of(std::uint64_t handle, This& resource, std::uint32_t& view_format);
// La vista de destino entera (de color, o de profundidad con `depth`), con su descripción.
bool target_ref(std::uint64_t handle, bool depth, host::TargetRef& out);

// Lo que hay apuntado en un hueco de vistas (32 bytes de memoria del juego).
namespace view_kind {
constexpr std::uint32_t constants = 1;        // `subject` dirección, `extra` bytes
constexpr std::uint32_t shader = 2;           // `subject` recurso
constexpr std::uint32_t unordered = 3;        // `subject` recurso, `extra` recurso contador
constexpr std::uint32_t placed_shader = 4;    // `subject` dirección
constexpr std::uint32_t placed_unordered = 5; // `subject` dirección
} // namespace view_kind
struct ViewSlot {
    std::uint32_t kind = 0;
    std::uint64_t subject = 0;
    std::uint64_t extra = 0;
    std::uint64_t serial = 0; // no se repite: dos huecos con el mismo número llevan la misma vista
};
// Falso si en el hueco no hay una vista nuestra (o su memoria no se deja leer).
bool read_view(std::uint64_t slot_address, ViewSlot& out);
// Un hueco de muestreadores (16 bytes): su número y si es de los de la consola.
bool read_sampler(std::uint64_t slot_address, std::uint64_t& serial, bool& console);

// La descripción que dio el juego al crear una vista o un muestreador, por su número.
// Las vistas de constantes no la tienen: su hueco ya lo dice todo.
struct ViewDetail {
    std::uint32_t description_bytes = 0; // 0: el juego no dio descripción (la del recurso)
    std::uint8_t description[112] = {};
    bool placed = false;                 // sobre memoria colocada por el juego
    std::uint8_t placed_resource[56] = {};
};
bool view_detail(std::uint64_t serial, ViewDetail& out);

// El montón de descriptores que contiene una dirección, o el de un objeto montón.
bool heap_containing(std::uint64_t address, host::HeapSpan& out);
bool heap_span(This heap, host::HeapSpan& out);

std::vector<std::string> descriptor_summary();

} // namespace lt::graphics
