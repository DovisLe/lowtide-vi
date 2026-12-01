// Los muestreadores del juego, como los describe la tarjeta de PC.
//
// El juego los crea con la descripción propia de la consola (27 palabras, que nombran
// los campos del muestreador del hardware) o con la de PC (13 palabras). Qué es cada
// palabra de la de consola, de `crates/victory-gpu/src/sampler.rs` de la capa de
// referencia Whiplash.
#pragma once

#include <cstdint>

#include <d3d12.h>

namespace lt::graphics::host {

// De la descripción de consola. Los modos de dirección propios de la consola (6 a 8)
// se quedan en «sujetar al borde»; sin filtro de niveles, la consola no pasa del nivel
// mínimo; y un muestreador con una comparación de verdad (menor ... mayor o igual) es
// en PC un muestreador de comparación.
D3D12_SAMPLER_DESC console_sampler(const std::uint32_t words[27]);

// De la descripción de PC: ya es la de la tarjeta.
D3D12_SAMPLER_DESC plain_sampler(const std::uint32_t words[13]);

} // namespace lt::graphics::host
