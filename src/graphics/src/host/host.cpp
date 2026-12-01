#include "host.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include "../resource.h"
#include "../resource_types.h"
#include "pipelines.h"

namespace lt::graphics::host {

namespace {

using Microsoft::WRL::ComPtr;

// La pareja en la tarjeta de una textura del juego.
struct Texture {
    ComPtr<ID3D12Resource> resource;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t samples = 1;
    std::uint64_t bytes = 0;
    bool target = false;
    bool cleared = false;
    float last_clear[4] = {};
};

constexpr std::uint32_t sample_points = 5;
constexpr std::uint32_t sample_stride = 512; // cada muestra, en su trozo alineado del búfer de lectura
constexpr std::uint64_t sample_every = 32;   // cada cuántos fotogramas se mira qué se presentó

struct State {
    std::mutex mutex;
    bool started = false;
    std::string adapter;
    std::string failure; // por qué dejó de funcionar, si dejó

    ComPtr<IDXGIFactory4> factory;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    std::uint64_t fence_value = 0;
    HANDLE fence_event = nullptr;
    ComPtr<ID3D12DescriptorHeap> view_heap; // una sola vista de destino, de usar y tirar
    ComPtr<ID3D12Resource> readback;
    bool pending = false; // hay órdenes en la lista sin enviar

    std::map<This, Texture> textures;
    // Las operaciones de dibujo que alguna lista ha puesto: creada, o por qué no.
    struct Made {
        HostPipeline pipeline;
        bool usable = false;
    };
    std::map<const PipelineDescription*, Made> pipelines;
    std::uint64_t pipelines_made = 0;
    std::uint64_t pipelines_mesh = 0;
    std::uint64_t pipelines_compute = 0;
    std::uint64_t pipelines_rectangles = 0;
    std::uint64_t pipelines_failed = 0;
    std::uint64_t pipeline_sets = 0;
    double pipeline_ms = 0;
    double pipeline_slowest_ms = 0;
    std::map<std::string, std::uint64_t> pipeline_failures; // por motivo

    ComPtr<IDXGISwapChain3> swap_chain;
    HWND window = nullptr;
    std::uint32_t shown_width = 0;
    std::uint32_t shown_height = 0;
    DXGI_FORMAT shown_format = DXGI_FORMAT_UNKNOWN;

    // Cuentas para el informe.
    std::uint64_t textures_made = 0;
    std::uint64_t texture_bytes = 0;
    std::uint64_t clears = 0;
    std::uint64_t clears_skipped = 0;
    std::uint64_t presents = 0;
    std::uint64_t presents_shown = 0;
    std::uint64_t presents_no_window = 0;
    std::uint64_t presents_not_shown = 0;
    std::uint64_t submissions = 0;
    bool sampled = false;
    std::uint8_t samples[sample_points][4] = {};
    std::uint64_t sampled_frame = 0;
};

State& state()
{
    static State all;
    return all;
}

std::atomic<bool> g_active{false};

std::string narrow(const wchar_t* text)
{
    char out[256] = {};
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out, sizeof(out) - 1, nullptr, nullptr);
    return out;
}

void fail(State& s, const char* what, HRESULT code)
{
    char text[160];
    std::snprintf(text, sizeof(text), "%s (código %#lx)", what, static_cast<unsigned long>(code));
    s.failure = text;
    g_active.store(false, std::memory_order_release);
}

// El formato con tipo de una familia sin tipo, para verla como color o enseñarla.
DXGI_FORMAT typed(DXGI_FORMAT format)
{
    switch (format) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case DXGI_FORMAT_R16G16_TYPELESS:
        return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R32_TYPELESS:
        return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R16_TYPELESS:
        return DXGI_FORMAT_R16_UNORM;
    case DXGI_FORMAT_R8_TYPELESS:
        return DXGI_FORMAT_R8_UNORM;
    default:
        return format;
    }
}

// El formato en que se puede enseñar en la ventana; desconocido si no se puede tal cual.
DXGI_FORMAT shown(DXGI_FORMAT format)
{
    switch (typed(format)) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
        return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

// Envía lo pendiente, espera a que la tarjeta termine y deja la lista lista para grabar.
void flush(State& s)
{
    if (!s.pending) {
        return;
    }
    HRESULT result = s.list->Close();
    if (FAILED(result)) {
        fail(s, "la tarjeta no admitió la lista de órdenes", result);
        return;
    }
    ID3D12CommandList* lists[] = {s.list.Get()};
    s.queue->ExecuteCommandLists(1, lists);
    ++s.fence_value;
    s.queue->Signal(s.fence.Get(), s.fence_value);
    if (s.fence->GetCompletedValue() < s.fence_value) {
        s.fence->SetEventOnCompletion(s.fence_value, s.fence_event);
        WaitForSingleObject(s.fence_event, INFINITE);
    }
    result = s.allocator->Reset();
    if (SUCCEEDED(result)) {
        result = s.list->Reset(s.allocator.Get(), nullptr);
    }
    if (FAILED(result)) {
        const HRESULT removed = s.device->GetDeviceRemovedReason();
        fail(s, "la tarjeta dejó de responder", FAILED(removed) ? removed : result);
        return;
    }
    s.pending = false;
    ++s.submissions;
}

void transition(State& s, ID3D12Resource* resource, D3D12_RESOURCE_STATES& current, D3D12_RESOURCE_STATES wanted)
{
    if (current == wanted) {
        return;
    }
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = current;
    barrier.Transition.StateAfter = wanted;
    s.list->ResourceBarrier(1, &barrier);
    current = wanted;
    s.pending = true;
}

// La pareja en la tarjeta de una textura del juego, creada la primera vez que hace falta.
Texture* texture_for(State& s, This title)
{
    const auto found = s.textures.find(title);
    if (found != s.textures.end()) {
        return &found->second;
    }
    ResourceDescription description;
    if (!resource_describe(title, description) || description.dimension != resource_dimension::texture_2d ||
        description.width == 0 || description.width > 16384 || description.height == 0) {
        return nullptr;
    }
    constexpr std::uint32_t allow_render_target = 1;
    constexpr std::uint32_t allow_depth_stencil = 2;
    if ((description.flags & allow_depth_stencil) != 0) {
        return nullptr; // las de profundidad, cuando haya dibujos
    }
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = description.width;
    desc.Height = description.height;
    desc.DepthOrArraySize = description.depth_or_array_size == 0 ? 1 : description.depth_or_array_size;
    desc.MipLevels = description.mip_levels == 0 ? 1 : description.mip_levels;
    desc.Format = static_cast<DXGI_FORMAT>(description.format);
    desc.SampleDesc.Count = description.sample_count == 0 ? 1 : description.sample_count;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    const bool target = (description.flags & allow_render_target) != 0;
    desc.Flags = target ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET : D3D12_RESOURCE_FLAG_NONE;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    Texture made;
    made.state = target ? D3D12_RESOURCE_STATE_RENDER_TARGET : D3D12_RESOURCE_STATE_COMMON;
    const HRESULT result = s.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, made.state, nullptr,
        IID_PPV_ARGS(&made.resource));
    if (FAILED(result)) {
        return nullptr;
    }
    made.format = desc.Format;
    made.width = static_cast<std::uint32_t>(desc.Width);
    made.height = desc.Height;
    made.samples = desc.SampleDesc.Count;
    made.target = target;
    made.bytes = s.device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
    ++s.textures_made;
    s.texture_bytes += made.bytes;
    return &s.textures.emplace(title, std::move(made)).first->second;
}

void clear_colour(State& s, const Op& op)
{
    Texture* texture = texture_for(s, op.resource);
    if (texture == nullptr || !texture->target) {
        ++s.clears_skipped;
        return;
    }
    transition(s, texture->resource.Get(), texture->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    D3D12_RENDER_TARGET_VIEW_DESC view{};
    view.Format = typed(op.view_format != 0 ? static_cast<DXGI_FORMAT>(op.view_format) : texture->format);
    view.ViewDimension = texture->samples > 1 ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
    const D3D12_CPU_DESCRIPTOR_HANDLE handle = s.view_heap->GetCPUDescriptorHandleForHeapStart();
    s.device->CreateRenderTargetView(texture->resource.Get(), &view, handle);
    s.list->ClearRenderTargetView(handle, op.colour, 0, nullptr);
    s.pending = true;
    std::memcpy(texture->last_clear, op.colour, sizeof(texture->last_clear));
    texture->cleared = true;
    ++s.clears;
}

struct WindowSearch {
    DWORD process = 0;
    HWND found = nullptr;
};

BOOL CALLBACK window_seen(HWND window, LPARAM parameter)
{
    WindowSearch* search = reinterpret_cast<WindowSearch*>(parameter);
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    RECT client{};
    if (process == search->process && IsWindowVisible(window) && GetWindow(window, GW_OWNER) == nullptr &&
        GetClientRect(window, &client) && client.right > 0 && client.bottom > 0) {
        search->found = window;
        return FALSE;
    }
    return TRUE;
}

// La ventana del juego: la crea él mismo, con su propio código.
HWND title_window()
{
    WindowSearch search;
    search.process = GetCurrentProcessId();
    EnumWindows(&window_seen, reinterpret_cast<LPARAM>(&search));
    return search.found;
}

// La cadena de presentación tiene el tamaño de lo que se presenta; Windows la estira a
// la ventana, así que no hace falta un sombreador nuestro para escalar.
bool swap_chain_for(State& s, const Texture& source, DXGI_FORMAT format)
{
    if (s.swap_chain != nullptr && s.shown_width == source.width && s.shown_height == source.height &&
        s.shown_format == format) {
        return true;
    }
    if (s.window == nullptr) {
        s.window = title_window();
        if (s.window == nullptr) {
            return false;
        }
    }
    flush(s);
    if (s.swap_chain != nullptr) {
        const HRESULT resized = s.swap_chain->ResizeBuffers(2, source.width, source.height, format, 0);
        if (FAILED(resized)) {
            s.swap_chain.Reset();
            return false;
        }
    } else {
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = source.width;
        desc.Height = source.height;
        desc.Format = format;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        ComPtr<IDXGISwapChain1> made;
        const HRESULT result = s.factory->CreateSwapChainForHwnd(s.queue.Get(), s.window, &desc, nullptr, nullptr, &made);
        if (FAILED(result) || FAILED(made.As(&s.swap_chain))) {
            s.window = nullptr; // puede que la ventana haya cambiado: se busca otra vez
            return false;
        }
        s.factory->MakeWindowAssociation(s.window, DXGI_MWA_NO_ALT_ENTER);
    }
    s.shown_width = source.width;
    s.shown_height = source.height;
    s.shown_format = format;
    return true;
}

// Copia a un búfer de lectura un píxel de la textura, en el trozo `index`.
void queue_sample(State& s, Texture& texture, std::uint32_t x, std::uint32_t y, std::uint32_t index)
{
    transition(s, texture.resource.Get(), texture.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION from{};
    from.pResource = texture.resource.Get();
    from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION to{};
    to.pResource = s.readback.Get();
    to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    to.PlacedFootprint.Offset = static_cast<UINT64>(index) * sample_stride;
    to.PlacedFootprint.Footprint.Format = typed(texture.format);
    to.PlacedFootprint.Footprint.Width = 1;
    to.PlacedFootprint.Footprint.Height = 1;
    to.PlacedFootprint.Footprint.Depth = 1;
    to.PlacedFootprint.Footprint.RowPitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
    const D3D12_BOX box{x, y, 0, x + 1, y + 1, 1};
    s.list->CopyTextureRegion(&to, 0, 0, 0, &from, &box);
    s.pending = true;
}

bool read_samples(State& s, std::uint32_t count, std::uint8_t out[][4])
{
    std::uint8_t* data = nullptr;
    const D3D12_RANGE range{0, static_cast<SIZE_T>(count) * sample_stride};
    if (FAILED(s.readback->Map(0, &range, reinterpret_cast<void**>(&data)))) {
        return false;
    }
    for (std::uint32_t index = 0; index < count; ++index) {
        std::memcpy(out[index], data + static_cast<std::size_t>(index) * sample_stride, 4);
    }
    const D3D12_RANGE none{0, 0};
    s.readback->Unmap(0, &none);
    return true;
}

bool samplable(const Texture& texture)
{
    return texture.samples == 1 && shown(texture.format) != DXGI_FORMAT_UNKNOWN &&
        shown(texture.format) != DXGI_FORMAT_R16G16B16A16_FLOAT;
}

} // namespace

bool start(const Options& options, std::string& error)
{
    State& s = state();
    const std::lock_guard<std::mutex> lock(s.mutex);
    if (s.started) {
        return true;
    }
    HRESULT result = CreateDXGIFactory2(0, IID_PPV_ARGS(&s.factory));
    if (FAILED(result)) {
        error = "no se puede hablar con el sistema gráfico de Windows";
        return false;
    }
    ComPtr<IDXGIAdapter1> adapter;
    if (options.software) {
        result = s.factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter));
    } else {
        result = DXGI_ERROR_NOT_FOUND;
        ComPtr<IDXGIAdapter1> candidate;
        for (UINT index = 0; s.factory->EnumAdapters1(index, &candidate) != DXGI_ERROR_NOT_FOUND; ++index) {
            DXGI_ADAPTER_DESC1 desc{};
            candidate->GetDesc1(&desc);
            if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0 &&
                SUCCEEDED(D3D12CreateDevice(candidate.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr))) {
                adapter = candidate;
                result = S_OK;
                break;
            }
            candidate.Reset();
        }
    }
    if (FAILED(result) || adapter == nullptr) {
        error = options.software ? "no hay adaptador por software" : "no hay ninguna tarjeta que admita Direct3D 12";
        s.factory.Reset();
        return false;
    }
    DXGI_ADAPTER_DESC1 desc{};
    adapter->GetDesc1(&desc);
    s.adapter = narrow(desc.Description);
    result = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&s.device));
    D3D12_COMMAND_QUEUE_DESC queue{};
    queue.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (SUCCEEDED(result)) {
        result = s.device->CreateCommandQueue(&queue, IID_PPV_ARGS(&s.queue));
    }
    if (SUCCEEDED(result)) {
        result = s.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&s.allocator));
    }
    if (SUCCEEDED(result)) {
        result = s.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, s.allocator.Get(), nullptr,
            IID_PPV_ARGS(&s.list));
    }
    if (SUCCEEDED(result)) {
        result = s.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&s.fence));
    }
    D3D12_DESCRIPTOR_HEAP_DESC views{};
    views.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    views.NumDescriptors = 1;
    if (SUCCEEDED(result)) {
        result = s.device->CreateDescriptorHeap(&views, IID_PPV_ARGS(&s.view_heap));
    }
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = static_cast<UINT64>(sample_points) * sample_stride;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (SUCCEEDED(result)) {
        result = s.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
            nullptr, IID_PPV_ARGS(&s.readback));
    }
    if (FAILED(result)) {
        error = "la tarjeta no dejó crear el dispositivo y sus piezas";
        s.readback.Reset();
        s.view_heap.Reset();
        s.fence.Reset();
        s.list.Reset();
        s.allocator.Reset();
        s.queue.Reset();
        s.device.Reset();
        s.factory.Reset();
        return false;
    }
    s.fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    s.started = true;
    g_active.store(true, std::memory_order_release);
    return true;
}

void stop()
{
    State& s = state();
    const std::lock_guard<std::mutex> lock(s.mutex);
    g_active.store(false, std::memory_order_release);
    if (!s.started) {
        return;
    }
    flush(s);
    if (s.fence_event != nullptr) {
        CloseHandle(s.fence_event);
    }
    s.textures.clear();
    s.pipelines.clear();
    s.swap_chain.Reset();
    s.readback.Reset();
    s.view_heap.Reset();
    s.list.Reset();
    s.allocator.Reset();
    s.fence.Reset();
    s.queue.Reset();
    s.device.Reset();
    s.factory.Reset();
    s.fence_event = nullptr;
    s.window = nullptr;
    s.started = false;
    s.pending = false;
}

bool active()
{
    return g_active.load(std::memory_order_acquire);
}

// La operación de la tarjeta para una del juego: se crea la primera vez que una lista
// enviada la pone. Nulo si no se pudo (el motivo queda contado).
const HostPipeline* pipeline_for(State& s, const PipelineDescription* description)
{
    ++s.pipeline_sets;
    const auto found = s.pipelines.find(description);
    if (found != s.pipelines.end()) {
        return found->second.usable ? &found->second.pipeline : nullptr;
    }
    State::Made& made = s.pipelines[description];
    std::string why;
    LARGE_INTEGER before;
    LARGE_INTEGER after;
    LARGE_INTEGER rate;
    QueryPerformanceCounter(&before);
    made.usable = make_pipeline(s.device.Get(), *description, made.pipeline, why);
    QueryPerformanceCounter(&after);
    QueryPerformanceFrequency(&rate);
    const double ms = 1000.0 * static_cast<double>(after.QuadPart - before.QuadPart) / static_cast<double>(rate.QuadPart);
    s.pipeline_ms += ms;
    s.pipeline_slowest_ms = ms > s.pipeline_slowest_ms ? ms : s.pipeline_slowest_ms;
    if (!made.usable) {
        ++s.pipelines_failed;
        ++s.pipeline_failures[why];
        return nullptr;
    }
    ++s.pipelines_made;
    s.pipelines_mesh += made.pipeline.mesh ? 1 : 0;
    s.pipelines_compute += made.pipeline.compute ? 1 : 0;
    s.pipelines_rectangles += made.pipeline.rectangles ? 1 : 0;
    return &made.pipeline;
}

void replay(const Recording& recording)
{
    if (!active() || recording.empty()) {
        return;
    }
    State& s = state();
    const std::lock_guard<std::mutex> lock(s.mutex);
    if (!active()) {
        return;
    }
    for (const Op& op : recording) {
        switch (op.kind) {
        case OpKind::clear_colour:
            clear_colour(s, op);
            break;
        case OpKind::set_pipeline:
            pipeline_for(s, op.pipeline);
            break;
        }
    }
}

void forget_pipeline(const PipelineDescription* description)
{
    if (!active()) {
        return;
    }
    State& s = state();
    const std::lock_guard<std::mutex> lock(s.mutex);
    const auto found = s.pipelines.find(description);
    if (found == s.pipelines.end()) {
        return;
    }
    flush(s); // puede haber órdenes pendientes que la usan
    s.pipelines.erase(found);
}

void present(This source)
{
    if (!active()) {
        return;
    }
    State& s = state();
    const std::lock_guard<std::mutex> lock(s.mutex);
    if (!active()) {
        return;
    }
    ++s.presents;
    Texture* texture = texture_for(s, source);
    const DXGI_FORMAT format = texture != nullptr ? shown(texture->format) : DXGI_FORMAT_UNKNOWN;
    if (texture == nullptr || texture->samples != 1 || format == DXGI_FORMAT_UNKNOWN) {
        ++s.presents_not_shown;
        flush(s);
        return;
    }
    const bool sample = samplable(*texture) && s.presents % sample_every == 1;
    if (sample) {
        const std::uint32_t points[sample_points][2] = {
            {texture->width / 2, texture->height / 2},
            {texture->width / 4, texture->height / 4},
            {texture->width * 3 / 4, texture->height / 4},
            {texture->width / 4, texture->height * 3 / 4},
            {texture->width * 3 / 4, texture->height * 3 / 4},
        };
        for (std::uint32_t index = 0; index < sample_points; ++index) {
            queue_sample(s, *texture, points[index][0], points[index][1], index);
        }
    }
    const bool window = swap_chain_for(s, *texture, format);
    if (window) {
        ComPtr<ID3D12Resource> back;
        if (SUCCEEDED(s.swap_chain->GetBuffer(s.swap_chain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&back)))) {
            transition(s, texture->resource.Get(), texture->state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            D3D12_RESOURCE_STATES back_state = D3D12_RESOURCE_STATE_PRESENT;
            transition(s, back.Get(), back_state, D3D12_RESOURCE_STATE_COPY_DEST);
            D3D12_TEXTURE_COPY_LOCATION from{};
            from.pResource = texture->resource.Get();
            from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            D3D12_TEXTURE_COPY_LOCATION to{};
            to.pResource = back.Get();
            to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            s.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            transition(s, back.Get(), back_state, D3D12_RESOURCE_STATE_PRESENT);
            s.pending = true;
        }
    } else {
        ++s.presents_no_window;
    }
    flush(s);
    if (!active()) {
        return;
    }
    if (window) {
        // Sin esperar al refresco de la pantalla: el ritmo lo pone el juego.
        const HRESULT result = s.swap_chain->Present(0, 0);
        if (FAILED(result)) {
            fail(s, "la tarjeta no admitió la presentación", result);
            return;
        }
        ++s.presents_shown;
    }
    if (sample && read_samples(s, sample_points, s.samples)) {
        s.sampled = true;
        s.sampled_frame = s.presents;
    }
}

void forget(This resource)
{
    if (!active()) {
        return;
    }
    State& s = state();
    const std::lock_guard<std::mutex> lock(s.mutex);
    const auto found = s.textures.find(resource);
    if (found == s.textures.end()) {
        return;
    }
    flush(s); // puede haber órdenes pendientes que la nombran
    s.texture_bytes -= found->second.bytes;
    s.textures.erase(found);
}

bool read_pixel(This resource, std::uint32_t x, std::uint32_t y, std::uint8_t rgba[4])
{
    if (!active()) {
        return false;
    }
    State& s = state();
    const std::lock_guard<std::mutex> lock(s.mutex);
    const auto found = s.textures.find(resource);
    if (found == s.textures.end() || !samplable(found->second) || x >= found->second.width ||
        y >= found->second.height) {
        return false;
    }
    queue_sample(s, found->second, x, y, 0);
    flush(s);
    std::uint8_t out[1][4];
    if (!active() || !read_samples(s, 1, out)) {
        return false;
    }
    std::memcpy(rgba, out[0], 4);
    return true;
}

std::vector<std::string> summary()
{
    State& s = state();
    const std::lock_guard<std::mutex> lock(s.mutex);
    std::vector<std::string> out;
    if (!s.started) {
        return out;
    }
    out.push_back("tarjeta: " + s.adapter + (s.failure.empty() ? "" : "; DEJÓ DE FUNCIONAR: " + s.failure));
    out.push_back("tarjeta, texturas con pareja: " + std::to_string(s.textures.size()) + " vivas (" +
                  std::to_string(s.texture_bytes >> 20) + " MiB), " + std::to_string(s.textures_made) +
                  " creadas en total");
    out.push_back("tarjeta, borrados de color hechos: " + std::to_string(s.clears) + "; sin hacer por no ser destino de color: " +
                  std::to_string(s.clears_skipped));
    out.push_back("tarjeta, fotogramas: " + std::to_string(s.presents) + " presentados por el juego, " +
                  std::to_string(s.presents_shown) + " enseñados en la ventana, " + std::to_string(s.presents_no_window) +
                  " sin ventana, " + std::to_string(s.presents_not_shown) + " de un formato que no se enseña; " +
                  std::to_string(s.submissions) + " envíos a la tarjeta");
    if (s.pipeline_sets != 0) {
        char text[320];
        std::snprintf(text, sizeof(text),
            "tarjeta, operaciones de dibujo: %llu creadas (%llu de mallas, %llu de cálculo, %llu de rectángulos) y %llu que no "
            "se pudieron, en %.0f ms (la más lenta, %.0f ms); puestas por las listas %llu veces",
            static_cast<unsigned long long>(s.pipelines_made), static_cast<unsigned long long>(s.pipelines_mesh),
            static_cast<unsigned long long>(s.pipelines_compute), static_cast<unsigned long long>(s.pipelines_rectangles),
            static_cast<unsigned long long>(s.pipelines_failed), s.pipeline_ms, s.pipeline_slowest_ms,
            static_cast<unsigned long long>(s.pipeline_sets));
        out.emplace_back(text);
        std::size_t reasons = 0;
        for (const auto& [why, count] : s.pipeline_failures) {
            if (reasons++ < 12) {
                out.push_back("tarjeta, operación no creada (" + std::to_string(count) + "): " + why);
            }
        }
    }
    if (s.swap_chain != nullptr) {
        out.push_back("tarjeta, lo presentado mide " + std::to_string(s.shown_width) + " x " +
                      std::to_string(s.shown_height) + " (formato " + std::to_string(static_cast<unsigned>(s.shown_format)) +
                      ")");
    }
    if (s.sampled) {
        std::string text = "tarjeta, color de lo presentado en el fotograma " + std::to_string(s.sampled_frame) +
            " (centro y cuatro cuartos, rojo verde azul alfa):";
        for (const std::uint8_t* sample : s.samples) {
            char one[40];
            std::snprintf(one, sizeof(one), " %u,%u,%u,%u;", sample[0], sample[1], sample[2], sample[3]);
            text += one;
        }
        out.push_back(text);
    }
    std::size_t listed = 0;
    for (const auto& entry : s.textures) {
        const Texture& texture = entry.second;
        if (texture.cleared && listed < 8) {
            char one[160];
            std::snprintf(one, sizeof(one),
                "tarjeta, último borrado de la textura de %u x %u (formato %u): %.3f, %.3f, %.3f, %.3f", texture.width,
                texture.height, static_cast<unsigned>(texture.format), texture.last_clear[0], texture.last_clear[1],
                texture.last_clear[2], texture.last_clear[3]);
            out.emplace_back(one);
            ++listed;
        }
    }
    return out;
}

} // namespace lt::graphics::host
