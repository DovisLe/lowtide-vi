// BLAKE3, la función de resumen con la que las cachés de traducciones nombran sus
// entradas. Escrita aquí a partir de su especificación pública (sin clave, salida de 32
// bytes): el proyecto no enlaza con ninguna biblioteca ajena para esto.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace lt::graphics::host {

using Digest = std::array<std::uint8_t, 32>;

class Blake3 {
public:
    Blake3();
    void update(std::span<const std::uint8_t> data);
    void update(const void* data, std::size_t size);
    Digest finish() const;

private:
    using Words = std::array<std::uint32_t, 8>;
    struct Chunk {
        Words value;
        std::uint64_t counter = 0;
        std::uint8_t block[64] = {};
        std::uint8_t block_size = 0;
        std::uint8_t blocks_done = 0;
    };

    void push(Words value, std::uint64_t chunks);

    Chunk chunk_;
    Words stack_[54] = {};
    unsigned depth_ = 0;
};

Digest blake3(std::span<const std::uint8_t> data);

} // namespace lt::graphics::host
