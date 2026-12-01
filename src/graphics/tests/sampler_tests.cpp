// Prueba de los muestreadores: la descripción de consola pasada a la de la tarjeta.
#include <cmath>
#include <cstdint>
#include <cstring>

#include "check.h"
#include "host/samplers.h"

using namespace lt::graphics::host;

namespace {

std::uint32_t bits(float value)
{
    std::uint32_t out;
    std::memcpy(&out, &value, sizeof(out));
    return out;
}

void test_filters()
{
    std::uint32_t w[27] = {};
    w[1] = 1; // ampliación bilineal
    w[2] = 0; // reducción por punto
    w[3] = 2; // niveles lineales
    w[6] = w[7] = w[8] = 3;
    w[10] = bits(1000.0f);
    D3D12_SAMPLER_DESC d = console_sampler(w);
    LT_CHECK_EQ(static_cast<int>(d.Filter), 0x5);
    LT_CHECK(d.AddressU == D3D12_TEXTURE_ADDRESS_MODE_CLAMP && d.AddressW == D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
    LT_CHECK_EQ(d.MaxLOD, 1000.0f);
    LT_CHECK_EQ(d.MaxAnisotropy, 1u);
    LT_CHECK(d.ComparisonFunc == D3D12_COMPARISON_FUNC_NEVER);

    // Una comparación de verdad hace un muestreador de comparación; «nunca», no.
    w[16] = 4;
    d = console_sampler(w);
    LT_CHECK_EQ(static_cast<int>(d.Filter), 0x85);
    LT_CHECK(d.ComparisonFunc == D3D12_COMPARISON_FUNC_LESS_EQUAL);
    w[16] = 1;
    LT_CHECK_EQ(static_cast<int>(console_sampler(w).Filter), 0x5);
    w[16] = 99;
    LT_CHECK(console_sampler(w).ComparisonFunc == D3D12_COMPARISON_FUNC_NEVER);

    // Anisótropo, con su grado dentro de lo que admite la tarjeta.
    w[16] = 0;
    w[1] = 3;
    w[13] = 40;
    d = console_sampler(w);
    LT_CHECK_EQ(static_cast<int>(d.Filter), 0x55);
    LT_CHECK_EQ(d.MaxAnisotropy, 16u);
    // Modos mínimo y máximo.
    w[5] = 1;
    LT_CHECK_EQ(static_cast<int>(console_sampler(w).Filter), 0x155);
    w[5] = 2;
    LT_CHECK_EQ(static_cast<int>(console_sampler(w).Filter), 0x1d5);
}

void test_levels()
{
    std::uint32_t w[27] = {};
    w[3] = 0; // sin filtro de niveles: no pasa del mínimo
    w[9] = bits(3.0f);
    w[10] = bits(8.0f);
    D3D12_SAMPLER_DESC d = console_sampler(w);
    LT_CHECK(d.MinLOD == 3.0f && d.MaxLOD == 3.0f);

    w[9] = bits(std::nanf(""));
    d = console_sampler(w);
    LT_CHECK(d.MinLOD == 0.0f && d.MaxLOD == 0.0f);

    w[3] = 2;
    w[9] = bits(4.0f);
    w[10] = bits(1.0f); // máximo por debajo del mínimo: se queda en el mínimo
    d = console_sampler(w);
    LT_CHECK(d.MinLOD == 4.0f && d.MaxLOD == 4.0f);

    w[9] = bits(std::nanf(""));
    w[10] = bits(INFINITY);
    d = console_sampler(w);
    LT_CHECK(d.MinLOD == 0.0f && d.MaxLOD == D3D12_FLOAT32_MAX);

    w[9] = bits(2.5f);
    w[10] = bits(std::nanf(""));
    d = console_sampler(w);
    LT_CHECK(d.MinLOD == 2.5f && d.MaxLOD == 2.5f);
}

void test_bounds()
{
    std::uint32_t w[27] = {};
    w[6] = 0;
    w[7] = 6; // modo propio de la consola
    w[8] = 3;
    w[11] = bits(24.0f);
    w[17] = bits(0.25f);
    w[20] = bits(1.0f);
    const D3D12_SAMPLER_DESC d = console_sampler(w);
    LT_CHECK(d.AddressU == D3D12_TEXTURE_ADDRESS_MODE_CLAMP && d.AddressV == D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
    LT_CHECK_EQ(d.MipLODBias, D3D12_MIP_LOD_BIAS_MAX);
    LT_CHECK(d.BorderColor[0] == 0.25f && d.BorderColor[3] == 1.0f);

    // La descripción de PC pasa tal cual.
    D3D12_SAMPLER_DESC pc{};
    pc.Filter = D3D12_FILTER_ANISOTROPIC;
    pc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
    pc.MaxAnisotropy = 8;
    pc.MaxLOD = 12.0f;
    std::uint32_t words[13];
    std::memcpy(words, &pc, sizeof(words));
    const D3D12_SAMPLER_DESC back = plain_sampler(words);
    LT_CHECK(back.Filter == pc.Filter && back.AddressU == pc.AddressU && back.MaxAnisotropy == 8 && back.MaxLOD == 12.0f);
}

} // namespace

int main()
{
    test_filters();
    test_levels();
    test_bounds();
    return lt_test::finish("samplers");
}
