#include "pipelines.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <string_view>

#include <d3dcompiler.h>

namespace lt::graphics::host {

namespace {

using Microsoft::WRL::ComPtr;

constexpr std::uint32_t user_data_space = 0;
constexpr std::uint32_t sampler_space = 0;
constexpr std::uint32_t root_view_space = 1;

template <typename T>
T read_as(const std::uint8_t* at)
{
    T out;
    std::memcpy(&out, at, sizeof(T));
    return out;
}

std::string code_text(const char* what, HRESULT code)
{
    char text[200];
    std::snprintf(text, sizeof(text), "%s (código %#lx)", what, static_cast<unsigned long>(code));
    return text;
}

bool integer_format(DXGI_FORMAT format)
{
    switch (format) {
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_SINT:
    case DXGI_FORMAT_R32G32B32_UINT:
    case DXGI_FORMAT_R32G32B32_SINT:
    case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R32G32_UINT:
    case DXGI_FORMAT_R32G32_SINT:
    case DXGI_FORMAT_R10G10B10A2_UINT:
    case DXGI_FORMAT_R8G8B8A8_UINT:
    case DXGI_FORMAT_R8G8B8A8_SINT:
    case DXGI_FORMAT_R16G16_UINT:
    case DXGI_FORMAT_R16G16_SINT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_SINT:
    case DXGI_FORMAT_R8G8_UINT:
    case DXGI_FORMAT_R8G8_SINT:
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_SINT:
    case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R8_SINT:
        return true;
    default:
        return false;
    }
}

bool second_source(D3D12_BLEND factor)
{
    return factor == D3D12_BLEND_SRC1_COLOR || factor == D3D12_BLEND_INV_SRC1_COLOR || factor == D3D12_BLEND_SRC1_ALPHA ||
           factor == D3D12_BLEND_INV_SRC1_ALPHA;
}

bool dual_source(const D3D12_RENDER_TARGET_BLEND_DESC& target)
{
    return target.BlendEnable && (second_source(target.SrcBlend) || second_source(target.DestBlend) ||
                                     second_source(target.SrcBlendAlpha) || second_source(target.DestBlendAlpha));
}

// La mezcla y los destinos como la tarjeta los admite: la consola mezcla en destinos de
// enteros y con doble fuente en varios destinos; en PC lo primero no existe y lo segundo
// solo vale para el destino 0.
void host_blend(D3D12_BLEND_DESC& blend, D3D12_RT_FORMAT_ARRAY& targets)
{
    const unsigned count = std::min<unsigned>(targets.NumRenderTargets, 8);
    // Un destino que no mezcla no debe nombrar factores (la tarjeta los valida igual), y
    // la doble fuente en un destino que no sea el 0 no existe en PC: ese no mezcla.
    for (unsigned index = 0; index < 8; ++index) {
        D3D12_RENDER_TARGET_BLEND_DESC& target = blend.RenderTarget[index];
        if (index != 0 && blend.IndependentBlendEnable && dual_source(target)) {
            target.BlendEnable = FALSE;
        }
        if (!target.BlendEnable) {
            target.SrcBlend = target.SrcBlendAlpha = D3D12_BLEND_ONE;
            target.DestBlend = target.DestBlendAlpha = D3D12_BLEND_ZERO;
            target.BlendOp = target.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        }
    }
    const bool per_target = blend.IndependentBlendEnable;
    bool integer_blends = false;
    for (unsigned index = 0; index < count; ++index) {
        integer_blends = integer_blends ||
                         (integer_format(targets.RTFormats[index]) && blend.RenderTarget[per_target ? index : 0].BlendEnable);
    }
    if (integer_blends) {
        if (!per_target) {
            blend.IndependentBlendEnable = TRUE;
            std::fill(blend.RenderTarget + 1, blend.RenderTarget + 8, blend.RenderTarget[0]);
        }
        for (unsigned index = 0; index < count; ++index) {
            if (integer_format(targets.RTFormats[index])) {
                blend.RenderTarget[index].BlendEnable = FALSE;
            }
        }
    }
    if (dual_source(blend.RenderTarget[0])) {
        if (count > 1 && !blend.IndependentBlendEnable) {
            blend.IndependentBlendEnable = TRUE;
            std::fill(blend.RenderTarget + 1, blend.RenderTarget + 8, blend.RenderTarget[0]);
        }
        for (unsigned index = 1; index < 8; ++index) {
            D3D12_RENDER_TARGET_BLEND_DESC& target = blend.RenderTarget[index];
            target.BlendEnable = FALSE;
            target.SrcBlend = target.SrcBlendAlpha = D3D12_BLEND_ONE;
            target.DestBlend = target.DestBlendAlpha = D3D12_BLEND_ZERO;
            target.RenderTargetWriteMask = 0;
            targets.RTFormats[index] = DXGI_FORMAT_UNKNOWN;
        }
        targets.NumRenderTargets = std::min<UINT>(targets.NumRenderTargets, 1);
    }
}

D3D12_TEXTURE_ADDRESS_MODE address_mode(std::uint32_t mode)
{
    return mode >= 1 && mode <= 5 ? static_cast<D3D12_TEXTURE_ADDRESS_MODE>(mode) : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
}

// Una descripción por piezas para la tarjeta: cada pieza, su tipo y su valor, alineada
// como un puntero.
class Stream {
public:
    template <typename T>
    void put(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type, const T& value)
    {
        const std::size_t value_at = (sizeof(type) + alignof(T) - 1) & ~(alignof(T) - 1);
        const std::size_t size = (value_at + sizeof(T) + alignof(void*) - 1) & ~(alignof(void*) - 1);
        const std::size_t at = bytes_.size();
        bytes_.resize(at + size);
        std::memcpy(bytes_.data() + at, &type, sizeof(type));
        std::memcpy(bytes_.data() + at + value_at, &value, sizeof(T));
    }

    D3D12_PIPELINE_STATE_STREAM_DESC description()
    {
        return D3D12_PIPELINE_STATE_STREAM_DESC{bytes_.size(), bytes_.data()};
    }

private:
    std::vector<std::uint8_t> bytes_;
};

D3D12_SHADER_BYTECODE code_of(const Translated& shader)
{
    return D3D12_SHADER_BYTECODE{shader.code.data(), shader.code.size()};
}

// --- operaciones precompiladas: su estado sale de registros de la tarjeta de la consola ---

// Dónde guarda el bloque de registros lo que hace falta.
constexpr std::size_t reg_colour_format = 0x70;
constexpr std::size_t reg_shader_mask = 0x78;
constexpr std::size_t reg_depth = 0xb8;
constexpr std::size_t reg_stencil = 0xbc;
constexpr std::size_t reg_stencil_masks = 0xc0;
constexpr std::size_t reg_target_mask = 0xcc;
constexpr std::size_t reg_blend = 0xd0;

std::uint32_t dword(std::span<const std::uint8_t> bytes, std::size_t at)
{
    std::uint32_t out = 0;
    if (at + 4 <= bytes.size()) {
        std::memcpy(&out, bytes.data() + at, 4);
    }
    return out;
}

D3D12_COMPARISON_FUNC console_compare(std::uint32_t function)
{
    return static_cast<D3D12_COMPARISON_FUNC>((function & 7) + 1);
}

D3D12_STENCIL_OP console_stencil(std::uint32_t operation)
{
    switch (operation & 0xf) {
    case 1: return D3D12_STENCIL_OP_ZERO;
    case 3:
    case 4: return D3D12_STENCIL_OP_REPLACE;
    case 5: return D3D12_STENCIL_OP_INCR_SAT;
    case 6: return D3D12_STENCIL_OP_DECR_SAT;
    case 7: return D3D12_STENCIL_OP_INVERT;
    case 8: return D3D12_STENCIL_OP_INCR;
    case 9: return D3D12_STENCIL_OP_DECR;
    default: return D3D12_STENCIL_OP_KEEP;
    }
}

D3D12_BLEND console_factor(std::uint32_t factor)
{
    switch (factor) {
    case 0: return D3D12_BLEND_ZERO;
    case 2: return D3D12_BLEND_SRC_COLOR;
    case 3: return D3D12_BLEND_INV_SRC_COLOR;
    case 4: return D3D12_BLEND_SRC_ALPHA;
    case 5: return D3D12_BLEND_INV_SRC_ALPHA;
    case 6: return D3D12_BLEND_DEST_ALPHA;
    case 7: return D3D12_BLEND_INV_DEST_ALPHA;
    case 8: return D3D12_BLEND_DEST_COLOR;
    case 9: return D3D12_BLEND_INV_DEST_COLOR;
    case 10: return D3D12_BLEND_SRC_ALPHA_SAT;
    case 13:
    case 19: return D3D12_BLEND_BLEND_FACTOR;
    case 14:
    case 20: return D3D12_BLEND_INV_BLEND_FACTOR;
    case 15: return D3D12_BLEND_SRC1_COLOR;
    case 16: return D3D12_BLEND_INV_SRC1_COLOR;
    case 17: return D3D12_BLEND_SRC1_ALPHA;
    case 18: return D3D12_BLEND_INV_SRC1_ALPHA;
    default: return D3D12_BLEND_ONE;
    }
}

D3D12_BLEND_OP console_blend(std::uint32_t function)
{
    switch (function) {
    case 1: return D3D12_BLEND_OP_SUBTRACT;
    case 2: return D3D12_BLEND_OP_MIN;
    case 3: return D3D12_BLEND_OP_MAX;
    case 4: return D3D12_BLEND_OP_REV_SUBTRACT;
    default: return D3D12_BLEND_OP_ADD;
    }
}

// Un factor de color no vale para el canal alfa: su pareja de alfa.
D3D12_BLEND alpha_factor(D3D12_BLEND factor)
{
    switch (factor) {
    case D3D12_BLEND_SRC_COLOR: return D3D12_BLEND_SRC_ALPHA;
    case D3D12_BLEND_INV_SRC_COLOR: return D3D12_BLEND_INV_SRC_ALPHA;
    case D3D12_BLEND_DEST_COLOR: return D3D12_BLEND_DEST_ALPHA;
    case D3D12_BLEND_INV_DEST_COLOR: return D3D12_BLEND_INV_DEST_ALPHA;
    case D3D12_BLEND_SRC1_COLOR: return D3D12_BLEND_SRC1_ALPHA;
    case D3D12_BLEND_INV_SRC1_COLOR: return D3D12_BLEND_INV_SRC1_ALPHA;
    default: return factor;
    }
}

// Dónde está la traducción de un sombreador. La de uno que está en un fichero se busca
// la primera vez (hay que leerlo entero para saber su nombre en la caché).
std::filesystem::path translation_of(const ShaderSource& source, bool& left_out)
{
    left_out = source.left_out;
    if (!source.entry.empty() || source.container.empty()) {
        return source.entry;
    }
    static std::mutex mutex;
    static std::map<const ShaderSource*, std::pair<std::filesystem::path, bool>> known;
    {
        const std::lock_guard<std::mutex> lock(mutex);
        const auto found = known.find(&source);
        if (found != known.end()) {
            left_out = found->second.second;
            return found->second.first;
        }
    }
    std::filesystem::path entry;
    std::ifstream file(source.container, std::ios::binary);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    left_out = ray_tracing_only(bytes);
    const ShaderStore* const cache = store();
    if (!left_out && !bytes.empty() && cache != nullptr) {
        const int translation = cache->has(bytes);
        if (translation >= 0) {
            entry = cache->path_of(bytes, static_cast<std::size_t>(translation));
        }
    }
    const std::lock_guard<std::mutex> lock(mutex);
    known[&source] = {entry, left_out};
    return entry;
}

const char* const stage_words[stage_count] = {"vértices", "píxeles", "dominio", "casco", "geometría", "cálculo",
    "amplificación", "mallas"};

} // namespace

DXGI_FORMAT pc_format(std::uint32_t console_format)
{
    switch (console_format) {
    case 118:
        return DXGI_FORMAT_R24G8_TYPELESS;
    case 119:
        return DXGI_FORMAT_D24_UNORM_S8_UINT;
    case 120:
        return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    default:
        return static_cast<DXGI_FORMAT>(console_format);
    }
}

// La consola dibuja en formatos de color de 16 bits y en R9G9B9E5; las tarjetas de PC
// no (o no todas): en su lugar, 8 bits por canal o coma flotante de 16.
DXGI_FORMAT target_format(DXGI_FORMAT format)
{
    switch (format) {
    case DXGI_FORMAT_B5G5R5A1_UNORM:
    case DXGI_FORMAT_B4G4R4A4_UNORM:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default:
        return format;
    }
}

GraphicsState::GraphicsState()
{
    D3D12_RENDER_TARGET_BLEND_DESC target{};
    target.SrcBlend = target.SrcBlendAlpha = D3D12_BLEND_ONE;
    target.DestBlend = target.DestBlendAlpha = D3D12_BLEND_ZERO;
    target.BlendOp = target.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    target.LogicOp = D3D12_LOGIC_OP_NOOP;
    target.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    std::fill(std::begin(blend.RenderTarget), std::end(blend.RenderTarget), target);

    rasterizer.FillMode = D3D12_FILL_MODE_SOLID;
    rasterizer.CullMode = D3D12_CULL_MODE_BACK;
    rasterizer.DepthClipEnable = TRUE;

    const D3D12_DEPTH_STENCILOP_DESC keep{D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
        D3D12_COMPARISON_FUNC_ALWAYS};
    depth.DepthEnable = TRUE;
    depth.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    depth.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    depth.StencilReadMask = 0xff;
    depth.StencilWriteMask = 0xff;
    depth.FrontFace = keep;
    depth.BackFace = keep;
}

// Las piezas son las de Direct3D 12 de PC: el tipo, y el valor alineado como pida (a 4
// casi todos, a 8 los que llevan punteros). Los formatos son los de la consola.
void GraphicsState::read(std::uint32_t kind, const std::uint8_t* piece)
{
    const std::uint8_t* value = piece + 4;
    switch (kind) {
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND:
        blend = read_as<D3D12_BLEND_DESC>(value);
        break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK:
        sample_mask = read_as<std::uint32_t>(value);
        break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER:
        rasterizer = read_as<D3D12_RASTERIZER_DESC>(value);
        break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL: {
        const D3D12_DEPTH_STENCIL_DESC old = read_as<D3D12_DEPTH_STENCIL_DESC>(value);
        depth = D3D12_DEPTH_STENCIL_DESC1{};
        depth.DepthEnable = old.DepthEnable;
        depth.DepthWriteMask = old.DepthWriteMask;
        depth.DepthFunc = old.DepthFunc;
        depth.StencilEnable = old.StencilEnable;
        depth.StencilReadMask = old.StencilReadMask;
        depth.StencilWriteMask = old.StencilWriteMask;
        depth.FrontFace = old.FrontFace;
        depth.BackFace = old.BackFace;
        break;
    }
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1:
        depth = read_as<D3D12_DEPTH_STENCIL_DESC1>(value);
        break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT: {
        const D3D12_INPUT_LAYOUT_DESC layout = read_as<D3D12_INPUT_LAYOUT_DESC>(piece + 8);
        inputs.clear();
        if (layout.pInputElementDescs == nullptr) {
            break;
        }
        for (UINT index = 0; index < layout.NumElements; ++index) {
            const D3D12_INPUT_ELEMENT_DESC& from = layout.pInputElementDescs[index];
            InputElement element;
            element.name = from.SemanticName != nullptr ? from.SemanticName : "";
            element.index = from.SemanticIndex;
            element.format = pc_format(static_cast<std::uint32_t>(from.Format));
            element.slot = from.InputSlot;
            element.offset = from.AlignedByteOffset;
            element.per = from.InputSlotClass;
            element.step = from.InstanceDataStepRate;
            inputs.push_back(std::move(element));
        }
        break;
    }
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE:
        strip_cut = read_as<D3D12_INDEX_BUFFER_STRIP_CUT_VALUE>(value);
        break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY:
        topology = read_as<std::int32_t>(value);
        break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS:
        targets = read_as<D3D12_RT_FORMAT_ARRAY>(value);
        for (DXGI_FORMAT& format : targets.RTFormats) {
            format = target_format(pc_format(static_cast<std::uint32_t>(format)));
        }
        break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT:
        depth_format = pc_format(read_as<std::uint32_t>(value));
        break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC:
        samples = read_as<DXGI_SAMPLE_DESC>(value);
        break;
    default:
        break;
    }
}

// El bloque de la disposición de vértices: una cabecera con la cuenta de elementos en
// 0x4c y, desde 0x50, por elemento: largo del nombre (con su cero), el nombre, índice,
// formato, ranura, posición, clase y paso.
GraphicsState precompiled_state(std::span<const std::uint8_t> registers, std::span<const std::uint8_t> layout,
    const BoundTargets& bound)
{
    GraphicsState out;
    const std::uint32_t count = std::min<std::uint32_t>(dword(layout, 0x4c), 32);
    std::size_t at = 0x50;
    for (std::uint32_t index = 0; index < count; ++index) {
        const std::size_t length = dword(layout, at);
        const std::size_t fields = at + 4 + length;
        if (length == 0 || length > 64 || fields + 24 > layout.size()) {
            break;
        }
        InputElement element;
        element.name.assign(reinterpret_cast<const char*>(layout.data() + at + 4), length);
        element.name.resize(std::strlen(element.name.c_str()));
        element.index = dword(layout, fields);
        element.format = pc_format(dword(layout, fields + 4));
        element.slot = dword(layout, fields + 8);
        element.offset = dword(layout, fields + 12);
        element.per = static_cast<D3D12_INPUT_CLASSIFICATION>(dword(layout, fields + 16));
        element.step = dword(layout, fields + 20);
        out.inputs.push_back(std::move(element));
        at = fields + 24;
    }

    // Un canal se escribe si el programa de píxeles lo saca y la mezcla lo deja pasar.
    const std::uint32_t written = dword(registers, reg_shader_mask) & dword(registers, reg_target_mask);
    const std::uint32_t exported = dword(registers, reg_colour_format);
    out.blend.IndependentBlendEnable = TRUE;
    for (unsigned index = 0; index < 8; ++index) {
        D3D12_RENDER_TARGET_BLEND_DESC& target = out.blend.RenderTarget[index];
        const std::uint32_t control = dword(registers, reg_blend + 4 * index);
        target.RenderTargetWriteMask = static_cast<UINT8>((written >> (4 * index)) & 0xf);
        target.BlendEnable = (control & (1u << 30)) != 0;
        target.SrcBlend = console_factor(control & 0x1f);
        target.BlendOp = console_blend((control >> 5) & 7);
        target.DestBlend = console_factor((control >> 8) & 0x1f);
        if ((control & (1u << 29)) != 0) {
            target.SrcBlendAlpha = console_factor((control >> 16) & 0x1f);
            target.BlendOpAlpha = console_blend((control >> 21) & 7);
            target.DestBlendAlpha = console_factor((control >> 24) & 0x1f);
        } else {
            target.SrcBlendAlpha = target.SrcBlend;
            target.BlendOpAlpha = target.BlendOp;
            target.DestBlendAlpha = target.DestBlend;
        }
        target.SrcBlendAlpha = alpha_factor(target.SrcBlendAlpha);
        target.DestBlendAlpha = alpha_factor(target.DestBlendAlpha);
        // Un destino al que el programa no saca nada conserva su formato y no se escribe.
        if (((exported >> (4 * index)) & 0xf) == 0) {
            target.RenderTargetWriteMask = 0;
            target.BlendEnable = FALSE;
        }
    }

    const std::uint32_t depth = dword(registers, reg_depth);
    const std::uint32_t stencil = dword(registers, reg_stencil);
    const std::uint32_t masks = dword(registers, reg_stencil_masks);
    out.depth.DepthEnable = (depth & 2) != 0;
    out.depth.DepthWriteMask = (depth & 4) != 0 ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    out.depth.DepthFunc = console_compare(depth >> 4);
    out.depth.StencilEnable = (depth & 1) != 0;
    out.depth.StencilReadMask = static_cast<UINT8>(masks >> 8);
    out.depth.StencilWriteMask = static_cast<UINT8>(masks >> 16);
    const auto face = [](std::uint32_t function, std::uint32_t operations) {
        return D3D12_DEPTH_STENCILOP_DESC{console_stencil(operations), console_stencil(operations >> 8),
            console_stencil(operations >> 4), console_compare(function)};
    };
    out.depth.FrontFace = face(depth >> 8, stencil);
    out.depth.BackFace = (depth & 0x80) != 0 ? face(depth >> 20, stencil >> 12) : out.depth.FrontFace;
    // El registro que guarda el descarte de caras no está confirmado: no se descarta nada.
    out.rasterizer.CullMode = D3D12_CULL_MODE_NONE;
    out.topology = bound.rectangles ? topology_rectangles : static_cast<std::int32_t>(bound.kind);
    out.targets.NumRenderTargets = std::min<std::uint32_t>(bound.colours, 8);
    std::copy(std::begin(bound.colour), std::end(bound.colour), std::begin(out.targets.RTFormats));
    out.depth_format = bound.depth;
    out.samples.Count = std::max<std::uint32_t>(bound.samples, 1);
    return out;
}

bool ray_tracing_only(std::span<const std::uint8_t> console_code)
{
    for (const std::string_view name : {std::string_view("CS_RaytracingResolve"), std::string_view("CS_ScreenProbes_ActivateRays")}) {
        if (std::search(console_code.begin(), console_code.end(), name.begin(), name.end()) != console_code.end()) {
            return true;
        }
    }
    return false;
}

bool screen_pass(const PipelineDescription& description, const BoundTargets& bound)
{
    if (description.stages[stage_compute] != nullptr || description.stages[stage_mesh] != nullptr || bound.colours == 0 ||
        bound.kind != D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE || uses_depth(description)) {
        return false;
    }
    return description.per_targets ? dword(description.layout, 0x4c) == 0 : description.state.inputs.empty();
}

bool uses_depth(const PipelineDescription& description)
{
    if (description.per_targets) {
        GraphicsState changed;
        bool any = false;
        for (const auto& [kind, piece] : description.overrides) {
            if (kind == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL) {
                changed.read(kind, piece.data());
                any = true;
            }
        }
        return any ? changed.depth.DepthEnable || changed.depth.StencilEnable
                   : (dword(description.registers, reg_depth) & 3) != 0;
    }
    return description.state.depth_format != DXGI_FORMAT_UNKNOWN &&
           (description.state.depth.DepthEnable || description.state.depth.StencilEnable);
}

RootLayout root_layout(const std::vector<StageShader>& stages, bool compute, bool anisotropic_point_mip)
{
    RootLayout out;
    out.flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
                D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;
    if (!compute) {
        out.flags |= D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    }
    for (const StageShader& stage : stages) {
        const Translated& shader = *stage.shader;
        StageBinding binding;
        binding.stage = shader.stage;
        binding.user_data = shader.user_data;
        std::uint32_t dwords = 0;
        for (const UserData& data : shader.user_data) {
            dwords = std::max(dwords, data.index + 1);
        }
        dwords = (dwords + 3) & ~3u;
        if (dwords != 0) {
            binding.user_data_parameter = static_cast<int>(out.parameters.size());
            binding.user_data_dwords = dwords;
            D3D12_ROOT_PARAMETER1 parameter{};
            parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            parameter.Constants = D3D12_ROOT_CONSTANTS{0, user_data_space, dwords};
            parameter.ShaderVisibility = stage.visibility;
            out.parameters.push_back(parameter);
        }
        const auto views = [&](const std::vector<std::uint8_t>& slots, D3D12_ROOT_PARAMETER_TYPE type,
                               std::vector<std::pair<std::uint8_t, std::uint32_t>>& placed) {
            for (const std::uint8_t slot : slots) {
                placed.emplace_back(slot, static_cast<std::uint32_t>(out.parameters.size()));
                D3D12_ROOT_PARAMETER1 parameter{};
                parameter.ParameterType = type;
                parameter.Descriptor = D3D12_ROOT_DESCRIPTOR1{slot, root_view_space, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE};
                parameter.ShaderVisibility = stage.visibility;
                out.parameters.push_back(parameter);
            }
        };
        views(shader.root_cbvs, D3D12_ROOT_PARAMETER_TYPE_CBV, binding.root_cbvs);
        views(shader.root_srvs, D3D12_ROOT_PARAMETER_TYPE_SRV, binding.root_srvs);
        views(shader.root_uavs, D3D12_ROOT_PARAMETER_TYPE_UAV, binding.root_uavs);

        for (std::size_t index = 0; index < shader.static_samplers.size(); ++index) {
            const StaticSampler& from = shader.static_samplers[index];
            D3D12_STATIC_SAMPLER_DESC sampler{};
            // El filtro anisótropo con mip por punto es opcional en la tarjeta: sin él,
            // mip lineal.
            const std::uint32_t filter =
                !anisotropic_point_mip && (from.filter & ~0x180u) == 0x54 ? from.filter | 1 : from.filter;
            sampler.Filter = static_cast<D3D12_FILTER>(filter);
            sampler.AddressU = address_mode(from.address[0]);
            sampler.AddressV = address_mode(from.address[1]);
            sampler.AddressW = address_mode(from.address[2]);
            sampler.MipLODBias = from.mip_bias;
            sampler.MaxAnisotropy = from.max_anisotropy;
            sampler.ComparisonFunc = static_cast<D3D12_COMPARISON_FUNC>(from.comparison);
            sampler.BorderColor = static_cast<D3D12_STATIC_BORDER_COLOR>(from.border);
            sampler.MinLOD = from.min_lod;
            sampler.MaxLOD = from.max_lod;
            sampler.ShaderRegister = static_cast<UINT>(index);
            sampler.RegisterSpace = sampler_space;
            sampler.ShaderVisibility = stage.visibility;
            out.samplers.push_back(sampler);
        }
        out.stages.push_back(std::move(binding));
    }
    return out;
}

bool make_pipeline(ID3D12Device* device, const PipelineDescription& description, const BoundTargets& bound,
    HostPipeline& out, std::string& why)
{
    const ShaderSource* const compute = description.stages[stage_compute];
    const ShaderSource* const mesh = description.stages[stage_mesh];
    const ShaderSource* const vertex = description.stages[stage_vertex];
    const ShaderSource* const pixel = description.stages[stage_pixel];
    for (const unsigned stage : {stage_domain, stage_hull, stage_geometry, stage_amplification}) {
        if (description.stages[stage] != nullptr) {
            why = std::string("lleva una etapa de ") + stage_words[stage] + ", que no se traduce";
            return false;
        }
    }

    // Las etapas que cuentan, con quién las ve en la raíz.
    struct Wanted {
        const ShaderSource* source;
        D3D12_SHADER_VISIBILITY visibility;
        Stage expected;
    };
    std::vector<Wanted> wanted;
    if (compute != nullptr) {
        wanted.push_back({compute, D3D12_SHADER_VISIBILITY_ALL, Stage::cs});
    } else {
        if (mesh != nullptr) {
            wanted.push_back({mesh, D3D12_SHADER_VISIBILITY_MESH, Stage::ms});
        } else if (vertex != nullptr) {
            wanted.push_back({vertex, D3D12_SHADER_VISIBILITY_VERTEX, Stage::vs});
        } else {
            why = "no lleva sombreador de vértices ni de mallas";
            return false;
        }
        if (pixel != nullptr) {
            wanted.push_back({pixel, D3D12_SHADER_VISIBILITY_PIXEL, Stage::ps});
        }
        if (!description.has_state && !description.per_targets) {
            why = "no se guardó su estado de dibujo";
            return false;
        }
    }

    std::vector<Translated> shaders(wanted.size());
    std::vector<StageShader> staged;
    for (std::size_t index = 0; index < wanted.size(); ++index) {
        bool left_out = false;
        const std::filesystem::path entry = translation_of(*wanted[index].source, left_out);
        if (left_out) {
            why = "es de trazado de rayos, que aquí no se hace";
            return false;
        }
        if (entry.empty()) {
            why = "un sombreador suyo no está en la caché de traducciones";
            return false;
        }
        std::string reason;
        const Found found = read_entry(entry, shaders[index], reason);
        if (found != Found::translated) {
            why = found == Found::refused ? "el traductor rechazó un sombreador suyo: " + reason
                                          : "la traducción de un sombreador suyo no se deja leer";
            return false;
        }
        if (shaders[index].stage != wanted[index].expected) {
            why = "la traducción de un sombreador suyo es de otra etapa";
            return false;
        }
        // Los que leen la memoria del juego por dirección son el constructor de
        // estructuras de trazado de rayos y quienes las recorren.
        if (std::find(shaders[index].root_srvs.begin(), shaders[index].root_srvs.end(), slot_memory) !=
            shaders[index].root_srvs.end()) {
            why = "lee la memoria del juego por dirección (trazado de rayos), que aquí no se hace";
            return false;
        }
        staged.push_back({&shaders[index], wanted[index].visibility});
    }

    RootLayout layout = root_layout(staged, compute != nullptr, false);
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC versioned{};
    versioned.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    versioned.Desc_1_1.NumParameters = static_cast<UINT>(layout.parameters.size());
    versioned.Desc_1_1.pParameters = layout.parameters.data();
    versioned.Desc_1_1.NumStaticSamplers = static_cast<UINT>(layout.samplers.size());
    versioned.Desc_1_1.pStaticSamplers = layout.samplers.data();
    versioned.Desc_1_1.Flags = layout.flags;
    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> problem;
    HRESULT result = D3D12SerializeVersionedRootSignature(&versioned, &blob, &problem);
    if (FAILED(result)) {
        why = code_text("la firma de raíz no se deja escribir", result);
        if (problem != nullptr) {
            why += ": " + std::string(static_cast<const char*>(problem->GetBufferPointer()), problem->GetBufferSize());
        }
        return false;
    }
    result = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&out.root));
    if (FAILED(result)) {
        why = code_text("la tarjeta rechazó la firma de raíz", result);
        return false;
    }

    ComPtr<ID3D12Device2> device2;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&device2)))) {
        why = "el Direct3D 12 de esta máquina no crea operaciones por piezas";
        return false;
    }
    // Los rectángulos de consola: una etapa de geometría propia detrás del sombreador de
    // vértices dibuja el rectángulo entero. Si no se deja escribir o la tarjeta no la
    // admite con estos sombreadores, la operación se crea sin ella y de cada rectángulo
    // se ve la mitad.
    GraphicsState made_state;
    if (description.per_targets) {
        made_state = precompiled_state(description.registers, description.layout, bound);
        for (const auto& [kind, piece] : description.overrides) {
            made_state.read(kind, piece.data());
        }
    }
    const GraphicsState& state = description.per_targets ? made_state : description.state;
    const bool wants_rectangles = compute == nullptr && mesh == nullptr && state.topology == topology_rectangles;
    ComPtr<ID3DBlob> rectangle_stage;
    if (wants_rectangles) {
        std::string source;
        ComPtr<ID3DBlob> problem_text;
        if (!rectangle_stage_source(shaders[0].code, source) ||
            FAILED(D3DCompile(source.data(), source.size(), "rectangulos", nullptr, nullptr, "main", "gs_5_0",
                D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &rectangle_stage, &problem_text))) {
            rectangle_stage.Reset();
        }
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
    Stream stream;
    stream.put(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, out.root.Get());
    std::vector<D3D12_INPUT_ELEMENT_DESC> elements;
    if (compute != nullptr) {
        stream.put(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS, code_of(shaders[0]));
    } else {
        stream.put(mesh != nullptr ? D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS : D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS,
            code_of(shaders[0]));
        if (pixel != nullptr) {
            stream.put(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, code_of(shaders[1]));
        }
        if (rectangle_stage != nullptr) {
            stream.put(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS,
                D3D12_SHADER_BYTECODE{rectangle_stage->GetBufferPointer(), rectangle_stage->GetBufferSize()});
        }
        D3D12_BLEND_DESC blend = state.blend;
        D3D12_RT_FORMAT_ARRAY targets = state.targets;
        host_blend(blend, targets);
        stream.put(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, blend);
        stream.put(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, state.sample_mask);
        D3D12_RASTERIZER_DESC rasterizer = state.rasterizer;
        if (wants_rectangles) {
            rasterizer.CullMode = D3D12_CULL_MODE_NONE; // las dos mitades giran distinto
        }
        stream.put(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, rasterizer);
        D3D12_DEPTH_STENCIL_DESC1 depth = state.depth;
        if (depth.DepthBoundsTestEnable) {
            D3D12_FEATURE_DATA_D3D12_OPTIONS2 options{};
            if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS2, &options, sizeof(options))) ||
                !options.DepthBoundsTestSupported) {
                depth.DepthBoundsTestEnable = FALSE;
            }
        }
        stream.put(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1, depth);
        out.depth_used = state.depth_format != DXGI_FORMAT_UNKNOWN && (depth.DepthEnable || depth.StencilEnable);
        stream.put(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, targets);
        stream.put(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, state.depth_format);
        stream.put(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, state.samples);
        // Los rectángulos y cuadrados de la consola se dibujan con triángulos.
        out.rectangles = wants_rectangles && rectangle_stage == nullptr;
        out.completes_rectangles = rectangle_stage != nullptr;
        const bool console_shape = state.topology == topology_rectangles || state.topology == topology_quads;
        if (mesh != nullptr) {
            stream.put(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
        } else {
            for (const InputElement& input : state.inputs) {
                elements.push_back(D3D12_INPUT_ELEMENT_DESC{input.name.c_str(), input.index, input.format, input.slot,
                    input.offset, input.per, input.step});
            }
            stream.put(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT,
                D3D12_INPUT_LAYOUT_DESC{elements.data(), static_cast<UINT>(elements.size())});
            stream.put(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE, state.strip_cut);
            stream.put(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY,
                console_shape ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE
                              : static_cast<D3D12_PRIMITIVE_TOPOLOGY_TYPE>(state.topology));
        }
    }
    const D3D12_PIPELINE_STATE_STREAM_DESC stream_description = stream.description();
    result = device2->CreatePipelineState(&stream_description, IID_PPV_ARGS(&out.state));
    if (FAILED(result) && rectangle_stage != nullptr) {
        rectangle_stage.Reset(); // otra vez, sin la etapa de los rectángulos
        continue;
    }
    break;
    }
    if (FAILED(result)) {
        why = code_text("la tarjeta rechazó la operación", result);
        out.root.Reset();
        return false;
    }
    out.stages = std::move(layout.stages);
    out.compute = compute != nullptr;
    out.mesh = mesh != nullptr;
    return true;
}

} // namespace lt::graphics::host
