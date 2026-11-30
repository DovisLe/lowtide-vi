#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace lt::console {

// Descomprime un flujo zlib (RFC 1950, con deflate dentro, RFC 1951) en `out`.
// Devuelve los bytes escritos, o -1 si el flujo no es válido o no cabe. Un flujo que
// termina antes de llenar `out` es válido.
//
// Es una implementación propia y sencilla, para no depender de una biblioteca externa.
// No es la más rápida que se puede escribir.
std::ptrdiff_t inflate_zlib(std::span<const std::uint8_t> source, std::span<std::uint8_t> out);

} // namespace lt::console
