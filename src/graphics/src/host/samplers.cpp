#include "samplers.h"

#include <cmath>
#include <cstring>

namespace lt::graphics::host {

namespace {

float as_float(std::uint32_t bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

// Un límite de nivel que la tarjeta admita: sin NaN ni infinitos.
float finite_lod(float value, float fallback)
{
    if (std::isnan(value)) {
        return fallback;
    }
    return value < -D3D12_FLOAT32_MAX ? -D3D12_FLOAT32_MAX : value > D3D12_FLOAT32_MAX ? D3D12_FLOAT32_MAX : value;
}

D3D12_TEXTURE_ADDRESS_MODE address_mode(std::uint32_t mode)
{
    return mode >= 1 && mode <= 5 ? static_cast<D3D12_TEXTURE_ADDRESS_MODE>(mode) : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
}

} // namespace

D3D12_SAMPLER_DESC console_sampler(const std::uint32_t words[27])
{
    // Ampliación y reducción: 0 punto, 1 bilineal, 2 y 3 anisótropos. Niveles: 0 sin,
    // 1 punto, 2 lineal. Modo: 0 normal, 1 mínimo, 2 máximo.
    const std::uint32_t mag = words[1];
    const std::uint32_t min = words[2];
    const std::uint32_t mip = words[3];
    const std::uint32_t mode = words[5];
    const std::uint32_t compare = words[16];
    const auto linear = [](std::uint32_t filter) { return filter == 1 || filter == 3 ? 1u : 0u; };
    const bool anisotropic = mag >= 2 || min >= 2;
    const bool compares = compare >= D3D12_COMPARISON_FUNC_LESS && compare <= D3D12_COMPARISON_FUNC_GREATER_EQUAL;
    const std::uint32_t reduction = mode == 1 ? 2u : mode == 2 ? 3u : compares ? 1u : 0u;
    const std::uint32_t filter = anisotropic ? 0x55u : linear(min) << 4 | linear(mag) << 2 | (mip == 2 ? 1u : 0u);

    D3D12_SAMPLER_DESC out{};
    out.Filter = static_cast<D3D12_FILTER>(reduction << 7 | filter);
    out.AddressU = address_mode(words[6]);
    out.AddressV = address_mode(words[7]);
    out.AddressW = address_mode(words[8]);
    const float bias = as_float(words[11]);
    out.MipLODBias = std::isnan(bias) ? 0.0f
                     : bias < D3D12_MIP_LOD_BIAS_MIN ? D3D12_MIP_LOD_BIAS_MIN
                     : bias > D3D12_MIP_LOD_BIAS_MAX ? D3D12_MIP_LOD_BIAS_MAX
                                                     : bias;
    out.MaxAnisotropy = anisotropic ? (words[13] < 1 ? 1 : words[13] > 16 ? 16 : words[13]) : 1;
    out.ComparisonFunc = reduction == 1 ? static_cast<D3D12_COMPARISON_FUNC>(compare) : D3D12_COMPARISON_FUNC_NEVER;
    for (unsigned channel = 0; channel < 4; ++channel) {
        out.BorderColor[channel] = as_float(words[17 + channel]);
    }
    out.MinLOD = finite_lod(as_float(words[9]), 0.0f);
    if (mip == 0) {
        out.MaxLOD = out.MinLOD;
    } else {
        const float max_lod = finite_lod(as_float(words[10]), out.MinLOD);
        out.MaxLOD = max_lod < out.MinLOD ? out.MinLOD : max_lod;
    }
    return out;
}

D3D12_SAMPLER_DESC plain_sampler(const std::uint32_t words[13])
{
    D3D12_SAMPLER_DESC out;
    static_assert(sizeof(out) == 13 * sizeof(std::uint32_t));
    std::memcpy(&out, words, sizeof(out));
    return out;
}

} // namespace lt::graphics::host
