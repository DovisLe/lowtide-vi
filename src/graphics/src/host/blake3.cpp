#include "blake3.h"

#include <bit>
#include <cstring>

namespace lt::graphics::host {

namespace {

using Words = std::array<std::uint32_t, 8>;

// Las constantes de arranque son las de SHA-256.
constexpr Words start_words = {0x6A09E667u, 0xBB67AE85u, 0x3C6EF372u, 0xA54FF53Au, 0x510E527Fu, 0x9B05688Cu, // lt-guard: allow constantes públicas de BLAKE3
    0x1F83D9ABu, 0x5BE0CD19u}; // lt-guard: allow constantes públicas de BLAKE3
constexpr unsigned order[16] = {2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8};

constexpr std::uint32_t flag_chunk_start = 1;
constexpr std::uint32_t flag_chunk_end = 2;
constexpr std::uint32_t flag_parent = 4;
constexpr std::uint32_t flag_root = 8;
constexpr std::size_t chunk_size = 1024;

void mix(std::uint32_t* v, unsigned a, unsigned b, unsigned c, unsigned d, std::uint32_t x, std::uint32_t y)
{
    v[a] = v[a] + v[b] + x;
    v[d] = std::rotr(v[d] ^ v[a], 16);
    v[c] = v[c] + v[d];
    v[b] = std::rotr(v[b] ^ v[c], 12);
    v[a] = v[a] + v[b] + y;
    v[d] = std::rotr(v[d] ^ v[a], 8);
    v[c] = v[c] + v[d];
    v[b] = std::rotr(v[b] ^ v[c], 7);
}

Words compress(const Words& value, const std::uint8_t* block, std::uint64_t counter, std::uint32_t size,
    std::uint32_t flags)
{
    std::uint32_t m[16];
    std::memcpy(m, block, sizeof(m));
    std::uint32_t v[16] = {value[0], value[1], value[2], value[3], value[4], value[5], value[6], value[7],
        start_words[0], start_words[1], start_words[2], start_words[3], static_cast<std::uint32_t>(counter),
        static_cast<std::uint32_t>(counter >> 32), size, flags};
    for (unsigned round = 0; round < 7; ++round) {
        mix(v, 0, 4, 8, 12, m[0], m[1]);
        mix(v, 1, 5, 9, 13, m[2], m[3]);
        mix(v, 2, 6, 10, 14, m[4], m[5]);
        mix(v, 3, 7, 11, 15, m[6], m[7]);
        mix(v, 0, 5, 10, 15, m[8], m[9]);
        mix(v, 1, 6, 11, 12, m[10], m[11]);
        mix(v, 2, 7, 8, 13, m[12], m[13]);
        mix(v, 3, 4, 9, 14, m[14], m[15]);
        if (round != 6) {
            std::uint32_t moved[16];
            for (unsigned index = 0; index < 16; ++index) {
                moved[index] = m[order[index]];
            }
            std::memcpy(m, moved, sizeof(m));
        }
    }
    Words out;
    for (unsigned index = 0; index < 8; ++index) {
        out[index] = v[index] ^ v[index + 8];
    }
    return out;
}

Words parent(const Words& left, const Words& right, std::uint32_t flags)
{
    std::uint8_t block[64];
    std::memcpy(block, left.data(), 32);
    std::memcpy(block + 32, right.data(), 32);
    return compress(start_words, block, 0, 64, flag_parent | flags);
}

} // namespace

Blake3::Blake3()
{
    chunk_.value = start_words;
}

// Un trozo terminado sube por la pila: se une con los que ya tienen su mismo tamaño.
void Blake3::push(Words value, std::uint64_t chunks)
{
    while ((chunks & 1) == 0) {
        value = parent(stack_[--depth_], value, 0);
        chunks >>= 1;
    }
    stack_[depth_++] = value;
}

void Blake3::update(const void* data, std::size_t size)
{
    const std::uint8_t* at = static_cast<const std::uint8_t*>(data);
    while (size != 0) {
        const std::size_t held = std::size_t{chunk_.blocks_done} * 64 + chunk_.block_size;
        if (held == chunk_size) {
            // El trozo está completo y viene más: se cierra y empieza otro.
            const std::uint32_t flags = flag_chunk_end | (chunk_.blocks_done == 0 ? flag_chunk_start : 0);
            const Words closed = compress(chunk_.value, chunk_.block, chunk_.counter, 64, flags);
            const std::uint64_t chunks = chunk_.counter + 1;
            push(closed, chunks);
            chunk_ = Chunk{};
            chunk_.value = start_words;
            chunk_.counter = chunks;
            continue;
        }
        if (chunk_.block_size == 64) {
            chunk_.value = compress(chunk_.value, chunk_.block, chunk_.counter, 64,
                chunk_.blocks_done == 0 ? flag_chunk_start : 0);
            ++chunk_.blocks_done;
            chunk_.block_size = 0;
            std::memset(chunk_.block, 0, sizeof(chunk_.block));
        }
        const std::size_t take = size < std::size_t{64} - chunk_.block_size ? size : std::size_t{64} - chunk_.block_size;
        std::memcpy(chunk_.block + chunk_.block_size, at, take);
        chunk_.block_size = static_cast<std::uint8_t>(chunk_.block_size + take);
        at += take;
        size -= take;
    }
}

void Blake3::update(std::span<const std::uint8_t> data)
{
    update(data.data(), data.size());
}

Digest Blake3::finish() const
{
    const std::uint32_t last = flag_chunk_end | (chunk_.blocks_done == 0 ? flag_chunk_start : 0);
    Words value;
    if (depth_ == 0) {
        value = compress(chunk_.value, chunk_.block, 0, chunk_.block_size, last | flag_root);
    } else {
        value = compress(chunk_.value, chunk_.block, chunk_.counter, chunk_.block_size, last);
        for (unsigned level = depth_; level-- > 0;) {
            value = parent(stack_[level], value, level == 0 ? flag_root : 0);
        }
    }
    Digest out;
    std::memcpy(out.data(), value.data(), out.size());
    return out;
}

Digest blake3(std::span<const std::uint8_t> data)
{
    Blake3 hasher;
    hasher.update(data);
    return hasher.finish();
}

} // namespace lt::graphics::host
