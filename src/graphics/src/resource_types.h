#pragma once

#include <cstdint>

#include "texture_layout.h"

namespace lt::graphics {

// La descripción de un recurso, con la forma que le da el juego. En la consola el campo
// de disposición lleva `0x100 | modo de orden` (1 = por filas, 0 = «elige tú»).
struct ResourceDescription {
    std::uint32_t dimension;
    std::uint64_t alignment;
    std::uint64_t width;
    std::uint32_t height;
    std::uint16_t depth_or_array_size;
    std::uint16_t mip_levels;
    std::uint32_t format;
    std::uint32_t sample_count;
    std::uint32_t sample_quality;
    std::uint32_t layout;
    std::uint32_t flags;
};
static_assert(sizeof(ResourceDescription) == 56);

namespace resource_dimension {
constexpr std::uint32_t buffer = 1;
constexpr std::uint32_t texture_1d = 2;
constexpr std::uint32_t texture_2d = 3;
constexpr std::uint32_t texture_3d = 4;
} // namespace resource_dimension

// El modo de orden que la biblioteca de la consola elige para una descripción: lineal
// en 1D, los modos de destino y de profundidad para los destinos, y si no el estándar de
// 4 KiB. Es la regla de la función antigua de la biblioteca; la del juego es más nueva
// que todas las copias que la capa de referencia pudo comprobar.
std::uint32_t suggested_swizzle(const ResourceDescription& description);

// El orden de memoria de una textura descrita así. Falso si no es una textura o no
// tiene orden conocido.
bool console_texture(const ResourceDescription& description, texture::Texture& out);

} // namespace lt::graphics
