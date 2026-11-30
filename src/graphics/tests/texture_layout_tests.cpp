// Pruebas del orden de memoria de las texturas de la consola. Los valores esperados de
// `layouts_match_reference` salen de la biblioteca de direcciones de AMD, a través de las
// pruebas de la capa de referencia (cool_fox, `crates/victory-formats/src/texture.rs`).
#include <cstdint>
#include <cstring>
#include <vector>

#include <windows.h>

#include "check.h"
#include "texture_layout.h"

using namespace lt::graphics::texture;

namespace {

constexpr std::uint32_t s_64kb = 9;
constexpr std::uint32_t d_64kb = 10;
constexpr std::uint32_t d_4kb = 6;

Desc plane(std::uint32_t width, std::uint32_t height, std::uint32_t mips, std::uint32_t element_bytes,
    std::uint32_t mode)
{
    Desc desc;
    desc.dimension = Dimension::two;
    desc.width = width;
    desc.height = height;
    desc.depth = 1;
    desc.mips = mips;
    desc.element_bytes = element_bytes;
    desc.block = 1;
    desc.samples = 1;
    desc.swizzle = mode;
    return desc;
}

std::uint64_t at(const Layout& layout, std::uint32_t mip, std::uint32_t x, std::uint32_t y, std::uint32_t z)
{
    std::uint64_t offset = ~0ull;
    LT_CHECK(layout.offset(mip, x, y, z, offset) == Error::none);
    return offset;
}

void test_hand_checked_addresses()
{
    Layout layout;
    LT_CHECK(make_layout(plane(128, 128, 1, 4, d_64kb), layout) == Error::none);
    LT_CHECK_EQ(at(layout, 0, 1, 0, 0), 1u << 2);
    LT_CHECK_EQ(at(layout, 0, 4, 0, 0), 1u << 6);
    LT_CHECK_EQ(at(layout, 0, 0, 4, 0), 1u << 7);
    LT_CHECK_EQ(at(layout, 0, 0, 8, 0), 1u << 8);
    LT_CHECK_EQ(at(layout, 0, 64, 64, 0), (1u << 15) | (1u << 14));
    LT_CHECK(make_layout(plane(32, 32, 1, 16, swizzle::s_4kb), layout) == Error::none);
    LT_CHECK_EQ(layout.block[0], 16u);
    LT_CHECK_EQ(layout.block[1], 16u);
    LT_CHECK_EQ(at(layout, 0, 0, 1, 0), 1u << 4);
    LT_CHECK_EQ(at(layout, 0, 1, 0, 0), 1u << 6);
    // Los bloques van fila a fila: (16, 0) es el segundo y (0, 16) el tercero.
    LT_CHECK_EQ(at(layout, 0, 16, 0, 0), 4096u);
    LT_CHECK_EQ(at(layout, 0, 0, 16, 0), 8192u);
}

void test_mip_tail_comes_first()
{
    Layout layout;
    LT_CHECK(make_layout(plane(64, 64, 9, 16, d_64kb), layout) == Error::none);
    LT_CHECK_EQ(layout.first_tail_mip, 1u);
    LT_CHECK_EQ(layout.size, 2u * 65536u);
    LT_CHECK_EQ(layout.mips[0].offset, 65536u);
    LT_CHECK(layout.mips[1].in_tail);
    LT_CHECK_EQ(layout.mips[1].tail.offset, 32768u);
    LT_CHECK_EQ(layout.mips[1].tail.x, 32u);
    LT_CHECK_EQ(layout.mips[1].tail.y, 0u);
    LT_CHECK_EQ(at(layout, 1, 0, 0, 0), 32768u);
    // Los bloques de 4 KiB admiten menos niveles en la cola.
    LT_CHECK(make_layout(plane(64, 64, 9, 16, swizzle::s_4kb), layout) == Error::none);
    LT_CHECK_EQ(layout.first_tail_mip, 3u);
    LT_CHECK_EQ(layout.mips[2].offset, 4096u);
    LT_CHECK_EQ(layout.mips[1].offset, 8192u);
    LT_CHECK_EQ(layout.mips[0].offset, 8192u + 16384u);
}

struct Case {
    std::uint32_t mode;
    Dimension dimension;
    std::uint32_t element_bytes;
    std::uint32_t block;
    std::uint32_t extent[3];
    std::uint32_t mips;
    std::uint64_t size;
    std::uint32_t first_tail_mip;
    std::uint64_t hash; // de las direcciones de todos los elementos, en orden
};

void test_layouts_match_reference()
{
    const Dimension one = Dimension::one;
    const Dimension two = Dimension::two;
    const Dimension three = Dimension::three;
    const Case cases[] = {
        {swizzle::s_256b, two, 1, 1, {83, 31, 1}, 6, 5120, 6, 0x435e9cad96ffdd81}, // lt-guard: allow valor de comprobación
        {swizzle::d_256b, two, 16, 4, {109, 71, 1}, 6, 13824, 6, 0xbc2bb84fc5287cb3}, // lt-guard: allow valor de comprobación
        {swizzle::s_4kb, two, 8, 1, {250, 175, 1}, 8, 495616, 4, 0x1e8772404dcdc56e}, // lt-guard: allow valor de comprobación
        {swizzle::s_4kb, two, 16, 1, {70, 70, 3}, 4, 479232, 4, 0xf9486d1d511cd75c}, // lt-guard: allow valor de comprobación
        {d_4kb, two, 1, 1, {33, 17, 1}, 6, 8192, 1, 0xaae10e3f15a1892e}, // lt-guard: allow valor de comprobación
        {s_64kb, two, 2, 1, {40, 9, 1}, 3, 65536, 0, 0xf7a37fe641c2d565}, // lt-guard: allow valor de comprobación
        {s_64kb, two, 4, 1, {100, 60, 6}, 7, 786432, 1, 0xe6b750a0b65e09a3}, // lt-guard: allow valor de comprobación
        {s_64kb, two, 8, 1, {65, 33, 1}, 7, 131072, 1, 0xdf0a7ddb9b9341ee}, // lt-guard: allow valor de comprobación
        {d_64kb, two, 16, 4, {256, 256, 1}, 9, 131072, 1, 0xe569763003d83e28}, // lt-guard: allow valor de comprobación
        {d_64kb, two, 4, 1, {100, 60, 1}, 7, 131072, 1, 0xb1db1641adaf77a6}, // lt-guard: allow valor de comprobación
        {d_64kb, two, 1, 1, {255, 129, 2}, 8, 262144, 1, 0xd70642f59a015115}, // lt-guard: allow valor de comprobación
        {swizzle::linear, two, 4, 1, {30, 20, 1}, 5, 10240, 5, 0x819a9c1281e640f2}, // lt-guard: allow valor de comprobación
        {swizzle::linear, two, 2, 1, {17, 9, 3}, 5, 15360, 5, 0xbf1a74f17803df62}, // lt-guard: allow valor de comprobación
        {swizzle::linear, one, 4, 1, {1000, 1, 1}, 10, 9216, 10, 0xd37ef9aca5decab4}, // lt-guard: allow valor de comprobación
        {swizzle::s_4kb, three, 4, 1, {64, 32, 16}, 7, 188416, 3, 0xf06bd42a718390e6}, // lt-guard: allow valor de comprobación
        {swizzle::s_4kb, three, 4, 1, {4, 4, 16}, 5, 8192, 0, 0xbf87001bad72d375}, // lt-guard: allow valor de comprobación
        {swizzle::s_4kb, three, 1, 1, {1, 1, 17}, 2, 8192, 0, 0xcdf44ee333e5e03d}, // lt-guard: allow valor de comprobación
        {s_64kb, three, 4, 1, {16, 16, 64}, 4, 262144, 0, 0x5d1aa7afc371e8e5}, // lt-guard: allow valor de comprobación
        {s_64kb, three, 1, 1, {8, 8, 128}, 4, 262144, 0, 0x8fecf01065426225}, // lt-guard: allow valor de comprobación
        {s_64kb, three, 16, 1, {33, 17, 40}, 6, 1966080, 3, 0xec9cfd44b89c2fd5}, // lt-guard: allow valor de comprobación
        {swizzle::linear, three, 4, 1, {9, 7, 5}, 3, 16640, 3, 0x6d5b351d4a3d7b5a}, // lt-guard: allow valor de comprobación
    };
    for (const Case& one_case : cases) {
        Desc desc;
        desc.dimension = one_case.dimension;
        desc.width = one_case.extent[0];
        desc.height = one_case.extent[1];
        desc.depth = one_case.extent[2];
        desc.mips = one_case.mips;
        desc.element_bytes = one_case.element_bytes;
        desc.block = one_case.block;
        desc.samples = 1;
        desc.swizzle = one_case.mode;
        Layout layout;
        LT_CHECK(make_layout(desc, layout) == Error::none);
        std::uint64_t hash = 0xcbf29ce484222325ull;
        for (std::uint32_t mip = 0; mip < layout.mips.size(); ++mip) {
            const Mip& level = layout.mips[mip];
            const std::uint32_t slices = one_case.dimension == Dimension::three ? level.depth : one_case.extent[2];
            for (std::uint32_t z = 0; z < slices; ++z) {
                for (std::uint32_t y = 0; y < level.height; ++y) {
                    for (std::uint32_t x = 0; x < level.width; ++x) {
                        std::uint64_t offset = 0;
                        if (layout.offset(mip, x, y, z, offset) != Error::none) {
                            LT_CHECK(false);
                            return;
                        }
                        for (int byte = 0; byte < 8; ++byte) {
                            hash = (hash ^ ((offset >> (8 * byte)) & 0xff)) * 0x100000001b3ull;
                        }
                    }
                }
            }
        }
        LT_CHECK_EQ(layout.size, one_case.size);
        LT_CHECK_EQ(layout.first_tail_mip, one_case.first_tail_mip);
        LT_CHECK_EQ(hash, one_case.hash);
    }
}

void test_copies_round_trip()
{
    // Cada elemento con un valor distinto: ordenar y desordenar devuelve lo mismo, y
    // cada byte de las filas cae donde dice `offset`.
    Layout layout;
    LT_CHECK(make_layout(plane(70, 37, 5, 4, swizzle::s_4kb), layout) == Error::none);
    std::vector<std::uint8_t> tiled(static_cast<std::size_t>(layout.size), 0xee);
    for (std::uint32_t mip = 0; mip < layout.mips.size(); ++mip) {
        const Mip& level = layout.mips[mip];
        const std::size_t row_pitch = static_cast<std::size_t>(level.width) * 4 + 12; // con relleno al final
        std::vector<std::uint8_t> rows(row_pitch * level.height, 0);
        for (std::uint32_t y = 0; y < level.height; ++y) {
            for (std::uint32_t x = 0; x < level.width; ++x) {
                const std::uint32_t value = mip << 24 | y << 12 | x;
                std::memcpy(&rows[y * row_pitch + x * 4], &value, 4);
            }
        }
        LT_CHECK(layout.tile(tiled.data(), tiled.size(), mip, 0, rows.data(), rows.size(), row_pitch, 0) ==
                 Error::none);
        std::uint32_t stored = 0;
        std::memcpy(&stored, &tiled[static_cast<std::size_t>(at(layout, mip, level.width - 1, level.height - 1, 0))], 4);
        LT_CHECK_EQ(stored, mip << 24 | (level.height - 1) << 12 | (level.width - 1));
        std::vector<std::uint8_t> back(rows.size(), 0);
        LT_CHECK(layout.detile(tiled.data(), tiled.size(), mip, 0, back.data(), back.size(), row_pitch, 0) ==
                 Error::none);
        bool same = true;
        for (std::uint32_t y = 0; y < level.height; ++y) {
            same = same && std::memcmp(&rows[y * row_pitch], &back[y * row_pitch], static_cast<std::size_t>(level.width) * 4) == 0;
        }
        LT_CHECK(same);
    }
    // Memoria más corta de la cuenta, y un modo sin direcciones, se rechazan.
    std::vector<std::uint8_t> rows(70 * 4 * 37);
    LT_CHECK(layout.detile(tiled.data(), 100, 0, 0, rows.data(), rows.size(), 70 * 4, 0) == Error::too_small);
    LT_CHECK(layout.detile(tiled.data(), tiled.size(), 0, 0, rows.data(), 10, 70 * 4, 0) == Error::too_small);
    Layout target;
    LT_CHECK(make_layout(plane(64, 64, 1, 4, swizzle::r_x_64kb), target) == Error::none);
    LT_CHECK(!target.addressable());
    std::uint64_t offset = 0;
    LT_CHECK(target.offset(0, 0, 0, 0, offset) == Error::unsupported);
}

void test_textures()
{
    // Profundidad con plantilla: dos planos, cada uno con su tamaño de bloque.
    TextureDesc desc;
    desc.width = 1920;
    desc.height = 1080;
    desc.mips = 1;
    desc.format = 20;
    desc.swizzle = swizzle::z_x_64kb;
    Texture texture;
    LT_CHECK(make_texture(desc, texture) == Error::none);
    LT_CHECK_EQ(texture.planes.size(), std::size_t{2});
    LT_CHECK_EQ(texture.planes[0].layout.size, 1920u * 1152u * 4u);
    LT_CHECK_EQ(texture.planes[1].offset, texture.planes[0].layout.size);
    LT_CHECK_EQ(texture.planes[1].layout.size, 2048u * 1280u);
    // Los niveles pequeños van primero: bastan los primeros bytes de la textura.
    Layout layout;
    LT_CHECK(make_layout(plane(256, 256, 9, 4, swizzle::s_4kb), layout) == Error::none);
    LT_CHECK(layout.bytes_from(4) < layout.bytes_from(1));
    LT_CHECK_EQ(layout.bytes_from(0), layout.size);
    // Descripciones que no hacen textura.
    LT_CHECK(make_layout(plane(0, 4, 1, 4, swizzle::s_4kb), layout) == Error::invalid);
    LT_CHECK(make_layout(plane(4, 4, 1, 3, swizzle::s_4kb), layout) == Error::invalid);
    LT_CHECK(make_layout(plane(4, 4, 1, 4, 3), layout) == Error::invalid);
    LT_CHECK(make_layout(plane(4, 4, 17, 4, swizzle::s_4kb), layout) == Error::invalid);
    desc.format = 200;
    LT_CHECK(make_texture(desc, texture) == Error::invalid);
}

} // namespace

int main()
{
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, nullptr, _IONBF, 0);
    test_hand_checked_addresses();
    test_mip_tail_comes_first();
    test_layouts_match_reference();
    test_copies_round_trip();
    test_textures();
    return lt_test::finish("lt_texture_layout");
}
