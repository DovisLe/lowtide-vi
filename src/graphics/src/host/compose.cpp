// La presentación con varios planos. La consola deja presentar una escena y, encima,
// un plano de interfaz de otro tamaño (el juego dibuja la escena a su resolución y la
// interfaz a 4K); su salida de vídeo los estira y los mezcla. Aquí lo hace un dibujo
// nuestro por plano sobre el búfer de la ventana: el de abajo tal cual, los de encima
// mezclados por su transparencia.
#include "state.h"

#include <cstring>

#include <d3dcompiler.h>

namespace lt::graphics::host {

inline namespace internal {

namespace {

using Microsoft::WRL::ComPtr;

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

const char* const pixel_text = R"(
Texture2D source : register(t0);
SamplerState smooth : register(s0);
float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    return source.Sample(smooth, uv);
}
)";

bool compile(const char* text, const char* profile, ComPtr<ID3DBlob>& out)
{
    ComPtr<ID3DBlob> errors;
    return SUCCEEDED(D3DCompile(text, std::strlen(text), nullptr, nullptr, nullptr, "main", profile, 0, 0, &out, &errors));
}

bool ready(State& s, DXGI_FORMAT format)
{
    if (s.compose_failed) {
        return false;
    }
    if (s.compose_opaque != nullptr && s.compose_format == format) {
        return true;
    }
    s.compose_failed = true;
    s.compose_opaque.Reset();
    s.compose_blend.Reset();
    ComPtr<ID3DBlob> vertex;
    ComPtr<ID3DBlob> pixel;
    if (!compile(vertex_text, "vs_5_0", vertex) || !compile(pixel_text, "ps_5_0", pixel)) {
        return false;
    }
    if (s.compose_root == nullptr) {
        D3D12_DESCRIPTOR_RANGE range{};
        range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        range.NumDescriptors = 1;
        D3D12_ROOT_PARAMETER parameter{};
        parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameter.DescriptorTable.NumDescriptorRanges = 1;
        parameter.DescriptorTable.pDescriptorRanges = &range;
        parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_STATIC_SAMPLER_DESC sampler{};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC description{};
        description.NumParameters = 1;
        description.pParameters = &parameter;
        description.NumStaticSamplers = 1;
        description.pStaticSamplers = &sampler;
        ComPtr<ID3DBlob> blob;
        ComPtr<ID3DBlob> errors;
        D3D12_DESCRIPTOR_HEAP_DESC heap{};
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heap.NumDescriptors = 4;
        heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &errors)) ||
            FAILED(s.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&s.compose_root))) ||
            FAILED(s.device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&s.compose_heap)))) {
            s.compose_root.Reset();
            return false;
        }
    }
    D3D12_GRAPHICS_PIPELINE_STATE_DESC description{};
    description.pRootSignature = s.compose_root.Get();
    description.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
    description.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
    description.SampleMask = ~0u;
    description.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    description.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    description.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    description.NumRenderTargets = 1;
    description.RTVFormats[0] = format;
    description.SampleDesc.Count = 1;
    D3D12_RENDER_TARGET_BLEND_DESC& blend = description.BlendState.RenderTarget[0];
    blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
    blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(s.device->CreateGraphicsPipelineState(&description, IID_PPV_ARGS(&s.compose_opaque)))) {
        return false;
    }
    blend.BlendEnable = TRUE;
    blend.SrcBlend = D3D12_BLEND_SRC_ALPHA;
    blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    if (FAILED(s.device->CreateGraphicsPipelineState(&description, IID_PPV_ARGS(&s.compose_blend)))) {
        s.compose_opaque.Reset();
        return false;
    }
    s.compose_format = format;
    s.compose_failed = false;
    return true;
}

} // namespace

bool compose(State& s, ID3D12Resource* back, DXGI_FORMAT format, std::uint32_t width, std::uint32_t height, Texture* planes[],
    std::uint32_t count)
{
    if (!ready(s, format)) {
        return false;
    }
    ID3D12GraphicsCommandList* list = s.list.Get();
    const UINT step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (std::uint32_t index = 0; index < count; ++index) {
        Texture& plane = *planes[index];
        transition(s, plane.resource.Get(), plane.state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = typed(plane.format);
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture2D.MipLevels = 1;
        D3D12_CPU_DESCRIPTOR_HANDLE handle = s.compose_heap->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += static_cast<SIZE_T>(index) * step;
        s.device->CreateShaderResourceView(plane.resource.Get(), &view, handle);
    }
    D3D12_RESOURCE_STATES back_state = D3D12_RESOURCE_STATE_PRESENT;
    transition(s, back, back_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const D3D12_CPU_DESCRIPTOR_HANDLE target = s.view_heap->GetCPUDescriptorHandleForHeapStart();
    s.device->CreateRenderTargetView(back, nullptr, target);
    list->OMSetRenderTargets(1, &target, FALSE, nullptr);
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    ID3D12DescriptorHeap* heaps[] = {s.compose_heap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(s.compose_root.Get());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    for (std::uint32_t index = 0; index < count; ++index) {
        D3D12_GPU_DESCRIPTOR_HANDLE handle = s.compose_heap->GetGPUDescriptorHandleForHeapStart();
        handle.ptr += static_cast<UINT64>(index) * step;
        list->SetPipelineState(index == 0 ? s.compose_opaque.Get() : s.compose_blend.Get());
        list->SetGraphicsRootDescriptorTable(0, handle);
        list->DrawInstanced(3, 1, 0, 0);
    }
    transition(s, back, back_state, D3D12_RESOURCE_STATE_PRESENT);
    s.pending = true;
    return true;
}

void compose_stop(State& s)
{
    s.compose_opaque.Reset();
    s.compose_blend.Reset();
    s.compose_root.Reset();
    s.compose_heap.Reset();
    s.compose_failed = false;
}

} // namespace internal

} // namespace lt::graphics::host
