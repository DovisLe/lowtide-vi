// Los dibujos que son nuestros y no del juego: llevar una textura a otra.
//
// - La presentación con varios planos. La consola deja presentar una escena y, encima,
//   un plano de interfaz de otro tamaño (el juego dibuja la escena a su resolución y la
//   interfaz a 4K); su salida de vídeo los estira y los mezcla. Aquí lo hace un dibujo
//   por plano sobre el búfer de la ventana: el de abajo tal cual, los de encima
//   mezclados por su transparencia.
// - La ampliación que el juego pide a su reescalador (fidelityfx.cpp): por ahora, la
//   parte dibujada de la imagen pequeña estirada al destino con filtro lineal.
#include "state.h"

#include <cstring>

#include <d3dcompiler.h>

namespace lt::graphics::host {

inline namespace internal {

namespace {

using Microsoft::WRL::ComPtr;

constexpr std::uint32_t heap_slots = 128;
constexpr std::uint32_t plane_slots = 4; // los primeros, para los planos presentados

const char* const vertex_text = R"(
struct Out { float4 position : SV_Position; float2 uv : TEXCOORD0; };
Out main(uint id : SV_VertexID)
{
    Out o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.position = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
)";

// `part`: qué parte de la textura de origen se lleva al destino (1, 1 = entera).
const char* const pixel_text = R"(
cbuffer Parameters : register(b0) { float2 part; float2 unused; };
Texture2D source : register(t0);
SamplerState smooth : register(s0);
float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    return source.Sample(smooth, uv * part);
}
)";

bool compile(const char* text, const char* profile, ComPtr<ID3DBlob>& out)
{
    ComPtr<ID3DBlob> errors;
    return SUCCEEDED(D3DCompile(text, std::strlen(text), nullptr, nullptr, nullptr, "main", profile, 0, 0, &out, &errors));
}

// La firma de raíz, el montón de vistas y los dos sombreadores: una vez.
bool basics(State& s)
{
    if (s.compose_failed) {
        return false;
    }
    if (s.compose_root != nullptr) {
        return true;
    }
    s.compose_failed = true;
    if (!compile(vertex_text, "vs_5_0", s.compose_vertex) || !compile(pixel_text, "ps_5_0", s.compose_pixel)) {
        return false;
    }
    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = 1;
    D3D12_ROOT_PARAMETER parameters[2] = {};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[0].DescriptorTable.NumDescriptorRanges = 1;
    parameters[0].DescriptorTable.pDescriptorRanges = &range;
    parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[1].Constants.Num32BitValues = 4;
    parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC description{};
    description.NumParameters = 2;
    description.pParameters = parameters;
    description.NumStaticSamplers = 1;
    description.pStaticSamplers = &sampler;
    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> errors;
    D3D12_DESCRIPTOR_HEAP_DESC heap{};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap.NumDescriptors = heap_slots;
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &errors)) ||
        FAILED(s.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&s.compose_root))) ||
        FAILED(s.device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&s.compose_heap)))) {
        s.compose_root.Reset();
        return false;
    }
    s.compose_failed = false;
    return true;
}

// La operación que escribe en un destino de ese formato, con mezcla o sin ella.
ID3D12PipelineState* pipeline(State& s, DXGI_FORMAT format, bool blended)
{
    auto& cache = blended ? s.compose_blended : s.compose_plain;
    const auto found = cache.find(format);
    if (found != cache.end()) {
        return found->second.Get();
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC description{};
    description.pRootSignature = s.compose_root.Get();
    description.VS = {s.compose_vertex->GetBufferPointer(), s.compose_vertex->GetBufferSize()};
    description.PS = {s.compose_pixel->GetBufferPointer(), s.compose_pixel->GetBufferSize()};
    description.SampleMask = ~0u;
    description.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    description.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    description.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    description.NumRenderTargets = 1;
    description.RTVFormats[0] = format;
    description.SampleDesc.Count = 1;
    D3D12_RENDER_TARGET_BLEND_DESC& blend = description.BlendState.RenderTarget[0];
    blend.BlendEnable = blended ? TRUE : FALSE;
    blend.SrcBlend = blended ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_ONE;
    blend.DestBlend = blended ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_ZERO;
    blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlendAlpha = blended ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_ZERO;
    blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    ComPtr<ID3D12PipelineState> made;
    if (FAILED(s.device->CreateGraphicsPipelineState(&description, IID_PPV_ARGS(&made)))) {
        cache[format] = nullptr; // no se intenta otra vez
        return nullptr;
    }
    return (cache[format] = made).Get();
}

// Una vista de lectura de la textura en la posición `slot` del montón nuestro.
D3D12_GPU_DESCRIPTOR_HANDLE source_view(State& s, Texture& texture, std::uint32_t slot)
{
    const UINT step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = typed(texture.format);
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = 1;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = s.compose_heap->GetCPUDescriptorHandleForHeapStart();
    cpu.ptr += static_cast<SIZE_T>(slot) * step;
    s.device->CreateShaderResourceView(texture.resource.Get(), &view, cpu);
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = s.compose_heap->GetGPUDescriptorHandleForHeapStart();
    gpu.ptr += static_cast<UINT64>(slot) * step;
    return gpu;
}

void begin(State& s, D3D12_CPU_DESCRIPTOR_HANDLE target, std::uint32_t width, std::uint32_t height)
{
    ID3D12GraphicsCommandList* list = s.list.Get();
    list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    ID3D12DescriptorHeap* heaps[] = {s.compose_heap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(s.compose_root.Get());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

} // namespace

bool compose(State& s, ID3D12Resource* back, DXGI_FORMAT format, std::uint32_t width, std::uint32_t height, Texture* planes[],
    std::uint32_t count)
{
    if (!basics(s) || count > plane_slots) {
        return false;
    }
    ID3D12PipelineState* const plain = pipeline(s, format, false);
    ID3D12PipelineState* const blended = pipeline(s, format, true);
    if (plain == nullptr || blended == nullptr) {
        return false;
    }
    D3D12_GPU_DESCRIPTOR_HANDLE views[plane_slots];
    for (std::uint32_t index = 0; index < count; ++index) {
        transition(s, planes[index]->resource.Get(), planes[index]->state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        views[index] = source_view(s, *planes[index], index);
    }
    D3D12_RESOURCE_STATES back_state = D3D12_RESOURCE_STATE_PRESENT;
    transition(s, back, back_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const D3D12_CPU_DESCRIPTOR_HANDLE target = s.view_heap->GetCPUDescriptorHandleForHeapStart();
    s.device->CreateRenderTargetView(back, nullptr, target);
    begin(s, target, width, height);
    const float whole[4] = {1, 1, 0, 0};
    for (std::uint32_t index = 0; index < count; ++index) {
        s.list->SetPipelineState(index == 0 ? plain : blended);
        s.list->SetGraphicsRootDescriptorTable(0, views[index]);
        s.list->SetGraphicsRoot32BitConstants(1, 4, whole, 0);
        s.list->DrawInstanced(3, 1, 0, 0);
    }
    transition(s, back, back_state, D3D12_RESOURCE_STATE_PRESENT);
    s.pending = true;
    return true;
}

bool stretch(State& s, Texture& from, Texture& to, float part_x, float part_y)
{
    if (!basics(s) || !to.target || to.depth || to.samples != 1 || from.samples != 1 || &from == &to) {
        return false;
    }
    const DXGI_FORMAT format = typed(to.format);
    ID3D12PipelineState* const plain = pipeline(s, format, false);
    if (plain == nullptr) {
        return false;
    }
    transition(s, from.resource.Get(), from.state,
        from.depth ? D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
                   : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    transition(s, to.resource.Get(), to.state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    // Las vistas se leen cuando la tarjeta ejecuta, así que cada ampliación de un mismo
    // envío necesita su propia posición: van en rueda detrás de las de los planos.
    const std::uint32_t slot = plane_slots + s.compose_next++ % (heap_slots - plane_slots);
    const D3D12_GPU_DESCRIPTOR_HANDLE view = source_view(s, from, slot);
    D3D12_RENDER_TARGET_VIEW_DESC target_view{};
    target_view.Format = format;
    target_view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    const D3D12_CPU_DESCRIPTOR_HANDLE target = s.view_heap->GetCPUDescriptorHandleForHeapStart();
    s.device->CreateRenderTargetView(to.resource.Get(), &target_view, target);
    begin(s, target, to.width, to.height);
    const float part[4] = {part_x, part_y, 0, 0};
    s.list->SetPipelineState(plain);
    s.list->SetGraphicsRootDescriptorTable(0, view);
    s.list->SetGraphicsRoot32BitConstants(1, 4, part, 0);
    s.list->DrawInstanced(3, 1, 0, 0);
    s.pending = true;
    return true;
}

void compose_stop(State& s)
{
    s.compose_plain.clear();
    s.compose_blended.clear();
    s.compose_vertex.Reset();
    s.compose_pixel.Reset();
    s.compose_root.Reset();
    s.compose_heap.Reset();
    s.compose_failed = false;
}

} // namespace internal

} // namespace lt::graphics::host
