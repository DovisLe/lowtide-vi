#pragma once

// El orden de memoria de las texturas de la tarjeta de la consola: cuánto ocupa una
// textura y con qué alineación, dónde empieza cada nivel y cada capa, en qué byte cae
// cada elemento, y las copias entre esa memoria y filas normales.
//
// Unidades: un elemento es un píxel, o un bloque de 4x4 en los formatos comprimidos por
// bloques. Los niveles de una capa (o de una rebanada de profundidad de una textura 3D
// gruesa) van juntos, del más pequeño al mayor: la cola de niveles (los pequeños, que
// comparten un bloque) en el desplazamiento 0, y el nivel 0 al final.
//
// El algoritmo sigue la biblioteca de direcciones de AMD (addrlib), tal como se
// distribuye en Mesa en `src/amd/addrlib`, y llega aquí a través de la capa de
// referencia (cool_fox, `crates/victory-formats/src/texture.rs`). addrlib lleva este aviso:
//
// Copyright (C) 2007-2026 Advanced Micro Devices, Inc. All rights reserved.
// SPDX-License-Identifier: MIT
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of this
// software and associated documentation files (the "Software"), to deal in the Software
// without restriction, including without limitation the rights to use, copy, modify,
// merge, publish, distribute, sublicense, and/or sell copies of the Software, and to
// permit persons to whom the Software is furnished to do so, subject to the following
// conditions: the above copyright notice and this permission notice shall be included
// in all copies or substantial portions of the Software. THE SOFTWARE IS PROVIDED "AS
// IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace lt::graphics::texture {

// Modos de orden, por su número en el hardware.
namespace swizzle {
constexpr std::uint32_t linear = 0;
constexpr std::uint32_t s_256b = 1;
constexpr std::uint32_t d_256b = 2;
constexpr std::uint32_t s_4kb = 5;
constexpr std::uint32_t z_x_64kb = 24;
constexpr std::uint32_t r_x_64kb = 27;

// log2 del tamaño de bloque en bytes (0 para el lineal); -1 si el modo no existe.
int block_log2(std::uint32_t mode);
// Modos cuyas direcciones dependen de la configuración interna de la tarjeta.
bool with_xor(std::uint32_t mode);
} // namespace swizzle

enum class Dimension { one, two, three };

enum class Error {
    none,
    invalid,     // la descripción no hace una textura
    unsupported, // orden válido cuyas direcciones no están escritas aquí
    too_small,   // la memoria dada es menor de lo que hace falta
};

// Un plano de una textura.
struct Desc {
    Dimension dimension = Dimension::two;
    std::uint32_t width = 0;  // en píxeles
    std::uint32_t height = 0;
    std::uint32_t depth = 0;  // profundidad de una 3D; si no, número de capas
    std::uint32_t mips = 0;
    std::uint32_t element_bytes = 0; // 1, 2, 4, 8 o 16
    std::uint32_t block = 1;         // píxeles por lado de elemento: 1 o 4
    std::uint32_t samples = 1;
    std::uint32_t swizzle = 0;
};

struct Tail {
    std::uint32_t offset = 0; // dentro del bloque de la cola
    std::uint32_t x = 0;      // posición en elementos donde empieza el nivel
    std::uint32_t y = 0;
};

// Dónde vive un nivel dentro de una capa.
struct Mip {
    std::uint32_t width = 0; // en elementos
    std::uint32_t height = 0;
    std::uint32_t depth = 0;
    std::uint32_t pitch = 0; // tamaño con relleno, en elementos
    std::uint32_t rows = 0;
    std::uint32_t depth_pitch = 0;
    std::uint64_t offset = 0; // de su primer bloque en la capa (0 en la cola)
    bool in_tail = false;
    Tail tail;
};

struct Pattern {
    std::vector<std::uint32_t> axis[3]; // desplazamiento dentro de un bloque por coordenada
};

struct Layout {
    Desc desc;
    std::uint32_t block[3] = {1, 1, 1}; // dimensiones del bloque en elementos
    bool thick = false;                 // los bloques 3D abarcan varias rebanadas
    std::uint32_t slices = 0;
    std::uint64_t slice_size = 0; // bytes de una capa: su cadena de niveles entera
    std::uint64_t size = 0;
    std::uint64_t alignment = 0;
    std::uint32_t first_tail_mip = 0; // el primer nivel de la cola; `mips.size()` si no hay
    std::vector<Mip> mips;
    const Pattern* pattern = nullptr; // nulo en el lineal y en los modos sin direcciones

    // Si `offset` y las copias sirven para este orden.
    bool addressable() const;
    // Byte del elemento (x, y) del nivel `mip` en la capa o rebanada `z`.
    Error offset(std::uint32_t mip, std::uint32_t x, std::uint32_t y, std::uint32_t z, std::uint64_t& out) const;
    std::uint32_t subresource_depth(std::uint32_t mip) const;
    // Bytes desde el inicio de la textura que ocupan el nivel `first` y los menores.
    std::uint64_t bytes_from(std::uint32_t first) const;
    // De la memoria de la consola a filas normales, y al revés: el nivel `mip` de la capa
    // `slice` (en 3D, todas las rebanadas del nivel, con `slice` 0).
    Error detile(const std::uint8_t* tiled, std::size_t tiled_size, std::uint32_t mip, std::uint32_t slice,
        std::uint8_t* rows, std::size_t rows_size, std::size_t row_pitch, std::size_t depth_pitch) const;
    Error tile(std::uint8_t* tiled, std::size_t tiled_size, std::uint32_t mip, std::uint32_t slice,
        const std::uint8_t* rows, std::size_t rows_size, std::size_t row_pitch, std::size_t depth_pitch) const;

private:
    std::uint64_t row_part(const Mip& mip, std::uint32_t y, std::uint32_t z) const;
    std::uint64_t column_part(const Mip& mip, std::uint32_t x) const;
    template <bool Detile>
    Error walk(const std::uint8_t* source, std::size_t source_size, std::uint8_t* destination,
        std::size_t destination_size, std::uint32_t mip, std::uint32_t slice, std::size_t row_pitch,
        std::size_t depth_pitch) const;
};

Error make_layout(const Desc& desc, Layout& out);

// Lo que guarda un formato por elemento, y si su plantilla es un segundo plano.
struct Format {
    std::uint32_t bytes = 0;
    std::uint32_t block = 1;
    bool stencil = false;
};
bool format_of(std::uint32_t number, Format& out);

// Una textura como la reserva la consola.
struct TextureDesc {
    Dimension dimension = Dimension::two;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t depth_or_array = 1;
    std::uint32_t mips = 0; // 0: la cadena entera
    std::uint32_t format = 0;
    std::uint32_t samples = 1;
    std::uint32_t swizzle = 0;
};

struct Plane {
    std::uint64_t offset = 0; // desde el inicio de la textura
    bool stencil = false;
    Layout layout;
};

// Todos los planos de datos de una textura (profundidad y luego plantilla), uno detrás
// de otro. Sin los planos de metadatos de compresión que la consola añade a destinos y
// profundidades.
struct Texture {
    std::vector<Plane> planes;
    std::uint64_t size = 0;
    std::uint64_t alignment = 0;
};

Error make_texture(const TextureDesc& desc, Texture& out);

} // namespace lt::graphics::texture
