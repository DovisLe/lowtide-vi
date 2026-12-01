// Los dibujos del juego, ejecutados en la tarjeta.
//
// Cada dibujo se hace con lo que el juego dejó puesto en su lista: la operación, los
// destinos, los búferes de vértices y de índices y los argumentos de raíz. De ahí sale
// lo que el sombreador traducido espera (pipelines.h):
// - sus datos de usuario, compuestos palabra a palabra de las constantes y las tablas
//   que puso el juego;
// - las vistas de las tablas que nombra, copiadas al espejo del montón del juego en su
//   misma posición. Solo se miran los huecos de esas tablas, y una vista ya copiada se
//   reconoce por su número: no se vuelve a crear;
// - los búferes, leídos en la memoria del juego (memory.h).
//
// Todo el estado se vuelve a poner en cada dibujo. Es lo más simple y lo más seguro
// mientras se llega a la imagen correcta; ahorrar órdenes repetidas viene después.
#include "state.h"

#include <cstdio>
#include <cstring>

#include "../descriptor.h"
#include "../resource.h"
#include "../resource_types.h"
#include "samplers.h"

namespace lt::graphics::host {

inline namespace internal {

namespace {

using Microsoft::WRL::ComPtr;

constexpr std::uint32_t null_view_slot = host_views - 1;
constexpr std::uint32_t strides_count = 1u << 21;
constexpr std::uint32_t table_cap = 1024; // huecos que se miran como mucho por tabla

bool note(State& s, const char* what)
{
    ++s.draw_notes[what];
    return false;
}

D3D12_CPU_DESCRIPTOR_HANDLE at(const ComPtr<ID3D12DescriptorHeap>& heap, std::uint32_t index, std::uint32_t step)
{
    D3D12_CPU_DESCRIPTOR_HANDLE handle = heap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index) * step;
    return handle;
}

DXGI_FORMAT depth_view_format(DXGI_FORMAT format)
{
    switch (format) {
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT:
        return DXGI_FORMAT_D32_FLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        return DXGI_FORMAT_D24_UNORM_S8_UINT;
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_R16_UNORM:
        return DXGI_FORMAT_D16_UNORM;
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    default:
        return format;
    }
}

// Cómo se lee como textura lo que se creó para profundidad o sin tipo.
DXGI_FORMAT read_format(DXGI_FORMAT format)
{
    switch (format) {
    case DXGI_FORMAT_D32_FLOAT:
        return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
        return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_D16_UNORM:
        return DXGI_FORMAT_R16_UNORM;
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    default:
        return typed(format);
    }
}

D3D12_CPU_DESCRIPTOR_HANDLE target_view(State& s, const Texture& texture, std::uint32_t view_format)
{
    D3D12_RENDER_TARGET_VIEW_DESC view{};
    view.Format = typed(view_format != 0 ? target_format(pc_format(view_format)) : texture.format);
    view.ViewDimension = texture.samples > 1 ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
    const D3D12_CPU_DESCRIPTOR_HANDLE handle = at(s.target_views, s.target_next++ % target_ring, s.target_step);
    s.device->CreateRenderTargetView(texture.resource.Get(), &view, handle);
    return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE depth_view(State& s, const Texture& texture, std::uint32_t view_format)
{
    D3D12_DEPTH_STENCIL_VIEW_DESC view{};
    view.Format = depth_view_format(view_format != 0 ? pc_format(view_format) : texture.format);
    view.ViewDimension = texture.samples > 1 ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
    const D3D12_CPU_DESCRIPTOR_HANDLE handle = at(s.depth_views, s.depth_next++ % depth_ring, s.depth_step);
    s.device->CreateDepthStencilView(texture.resource.Get(), &view, handle);
    return handle;
}

void null_view(State& s, std::uint32_t index)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = 1;
    s.device->CreateShaderResourceView(nullptr, &view, at(s.views, index, s.view_step));
}

// La tabla auxiliar de pasos: una palabra por posición del montón de vistas.
bool strides_ready(State& s)
{
    if (s.strides != nullptr) {
        return true;
    }
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC description{};
    description.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    description.Width = std::uint64_t{strides_count} * 4;
    description.Height = 1;
    description.DepthOrArraySize = 1;
    description.MipLevels = 1;
    description.SampleDesc.Count = 1;
    description.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    void* mapped = nullptr;
    if (FAILED(s.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description, D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr, IID_PPV_ARGS(&s.strides))) ||
        FAILED(s.strides->Map(0, nullptr, &mapped))) {
        s.strides.Reset();
        return false;
    }
    s.strides_mapped = static_cast<std::uint32_t*>(mapped);
    std::memset(mapped, 0, std::size_t{strides_count} * 4);
    return true;
}

// Deshace el orden de consola de un nivel hacia filas; la memoria del juego puede no
// estar, y entonces no se trae nada.
// Devuelve 0 si fue bien; 1 a 3, el motivo que da el orden de memoria; 9, que la memoria
// del juego no estaba.
int detile_guarded(const texture::Layout* layout, const std::uint8_t* tiled, std::size_t tiled_size, std::uint32_t mip,
    std::uint32_t slice, std::uint8_t* rows, std::size_t rows_size, std::size_t row_pitch)
{
    __try {
        return static_cast<int>(layout->detile(tiled, tiled_size, mip, slice, rows, rows_size, row_pitch, rows_size));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 9;
    }
}

// Trae a la tarjeta el contenido de una textura del juego: cada nivel se pasa del orden
// de la consola a filas, en un búfer de paso, y de ahí a la textura. Una sola vez.
// `first`: el primer nivel que enseña la vista. De lo que el juego carga por partes solo
// están en memoria ese nivel y los menores (van primero, los grandes detrás), así que no
// se lee más allá. Regla de `first_mip_for` y `read_from` en la capa de referencia.
void fill(State& s, std::uint64_t address, const ResourceDescription& description, Texture& texture,
    std::uint32_t first = 0)
{
    texture.filled = true;
    texture::Texture console;
    if (address == 0 || !console_texture(description, console) || console.planes.empty()) {
        note(s, "textura sin contenido que traer (sin memoria o sin orden conocido)");
        return;
    }
    const texture::Plane& plane = console.planes.front();
    const texture::Layout& layout = plane.layout;
    if (!layout.addressable()) {
        note(s, "textura con un orden de memoria que no se sabe deshacer");
        return;
    }
    transition(s, texture.resource.Get(), texture.state, D3D12_RESOURCE_STATE_COPY_DEST);
    const std::uint8_t* tiled = reinterpret_cast<const std::uint8_t*>(address + plane.offset);
    const std::uint32_t mips = texture.mips < layout.mips.size() ? texture.mips : static_cast<std::uint32_t>(layout.mips.size());
    // Los niveles más pequeños comparten un bloque y se leen juntos; y si los grandes no
    // van detrás de los pequeños (varias capas), se lee la textura entera.
    std::uint32_t base = 0;
    if (first != 0 && layout.slices == 1 && mips != 0) {
        base = first < layout.first_tail_mip ? first : layout.first_tail_mip;
        base = base < mips - 1 ? base : mips - 1;
        base = layout.bytes_from(base) < layout.size ? base : 0;
    }
    const std::size_t held = static_cast<std::size_t>(layout.bytes_from(base));
    std::uint64_t brought = 0;
    for (std::uint32_t layer = 0; layer < texture.depth_or_layers; ++layer) {
        for (std::uint32_t mip = base; mip < mips; ++mip) {
            const texture::Mip& level = layout.mips[mip];
            const std::size_t row_bytes = std::size_t{level.width} * layout.desc.element_bytes;
            const std::size_t row_pitch = (row_bytes + 255) & ~std::size_t{255};
            const std::size_t rows_size = row_pitch * level.height;
            Place place;
            void* mapped = nullptr;
            if (rows_size == 0 || !s.memory.scratch(rows_size, place, mapped)) {
                note(s, "nivel de textura sin sitio de paso");
                continue;
            }
            const int failed = detile_guarded(&layout, tiled, held, mip, layer,
                static_cast<std::uint8_t*>(mapped), rows_size, row_pitch);
            if (failed != 0) {
                static const char* const why[] = {"", "nivel de textura que el orden de memoria da por inválido",
                    "nivel de textura con un orden de memoria sin escribir", "nivel de textura al que le falta memoria"};
                note(s, failed == 9 ? "nivel de textura ilegible en la memoria del juego" : why[failed < 4 ? failed : 1]);
                static int shown = 0;
                if (shown++ < 6) {
                    std::printf("diagnóstico: nivel %u capa %u falla (%d): dimensión %u, %llu x %u x %u, %u niveles, formato %u, "
                                "disposición %#x, indicadores %#x; orden: %zu niveles, %u capas, %llu bytes\n",
                        mip, layer, failed, description.dimension, static_cast<unsigned long long>(description.width),
                        description.height, description.depth_or_array_size, description.mip_levels, description.format,
                        description.layout, description.flags, layout.mips.size(), layout.slices,
                        static_cast<unsigned long long>(layout.size));
                    MEMORY_BASIC_INFORMATION info{};
                    VirtualQuery(tiled, &info, sizeof(info));
                    std::printf("diagnóstico:   en %p: estado %#lx, protección %#lx, tipo %#lx, tramo de %zu bytes\n",
                        static_cast<const void*>(tiled), info.State, info.Protect, info.Type, info.RegionSize);
                }
                continue;
            }
            D3D12_TEXTURE_COPY_LOCATION from{};
            from.pResource = place.buffer;
            from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            from.PlacedFootprint.Offset = place.offset;
            from.PlacedFootprint.Footprint.Format = texture.format;
            from.PlacedFootprint.Footprint.Width = level.width * layout.desc.block;
            from.PlacedFootprint.Footprint.Height = level.height * layout.desc.block;
            from.PlacedFootprint.Footprint.Depth = 1;
            from.PlacedFootprint.Footprint.RowPitch = static_cast<UINT>(row_pitch);
            D3D12_TEXTURE_COPY_LOCATION to{};
            to.pResource = texture.resource.Get();
            to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            to.SubresourceIndex = mip + layer * texture.mips;
            s.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            s.pending = true;
            brought += rows_size;
        }
    }
    s.draw_notes["texturas traídas de la memoria del juego"] += 1;
    s.draw_notes["bytes de texturas traídos a la tarjeta"] += brought;
}

// La pareja de una textura del juego con su contenido ya en la tarjeta.
Texture* texture_with_contents(State& s, This title)
{
    Texture* texture = texture_for(s, title);
    ResourceDescription description;
    if (texture != nullptr && !texture->target && !texture->depth && !texture->filled && resource_describe(title, description)) {
        fill(s, resource_address(title), description, *texture);
    }
    return texture;
}

// Una vista de lectura de búfer sobre los bytes del juego que empiezan en `address`.
// Falso si no se pudo poner (queda una vista nula).
bool put_buffer_view(State& s, std::uint32_t index, std::uint64_t address, std::uint64_t size,
    D3D12_SHADER_RESOURCE_VIEW_DESC view)
{
    const bool raw = (view.Buffer.Flags & D3D12_BUFFER_SRV_FLAG_RAW) != 0;
    texture::Format format;
    const std::uint64_t stride = view.Buffer.StructureByteStride != 0 ? view.Buffer.StructureByteStride
                                 : raw ? 4
                                 : texture::format_of(static_cast<std::uint32_t>(view.Format), format) ? format.bytes
                                                                                                       : 0;
    // Lo que la vista alcanza a leer manda sobre el tamaño que diga el recurso.
    const std::uint64_t reach = (view.Buffer.FirstElement + view.Buffer.NumElements) * stride;
    if (reach != 0) {
        size = reach;
    }
    Place place;
    bool readable = stride != 0 && size != 0 && size <= (std::uint64_t{1} << 30) && s.memory.view(address, size, place);
    if (readable && place.offset % stride != 0) {
        // En su sitio no cae en un múltiplo de su elemento: por copia, que sí.
        readable = s.memory.copy(address, size, place, stride);
    }
    if (!readable) {
        null_view(s, index);
        note(s, "vista de lectura de un búfer sin memoria legible o sin paso");
        return false;
    }
    view.Buffer.FirstElement += place.offset / stride;
    s.device->CreateShaderResourceView(place.buffer, &view, at(s.views, index, s.view_step));
    ++s.draw_notes[place.in_place ? "vistas de búfer puestas, en su sitio" : "vistas de búfer puestas, por copia"];
    if (s.strides_mapped != nullptr && index < strides_count) {
        s.strides_mapped[index] = view.Buffer.StructureByteStride;
    }
    if (!place.in_place) {
        s.view_serial[index] = 0;
    }
    return true;
}

// Una vista de lectura sobre la pareja de una textura.
void put_texture_view(State& s, std::uint32_t index, Texture& texture, This key, bool described,
    D3D12_SHADER_RESOURCE_VIEW_DESC view)
{
    if (described) {
        // En un destino de dibujo, el formato de la vista pasa por las mismas
        // sustituciones que el de la textura (los de 16 bits de la consola).
        const DXGI_FORMAT asked = texture.target ? target_format(view.Format) : view.Format;
        view.Format = read_format(asked == DXGI_FORMAT_UNKNOWN ? texture.format : asked);
    } else {
        view = D3D12_SHADER_RESOURCE_VIEW_DESC{};
        view.Format = read_format(texture.format);
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture2D.MipLevels = texture.mips;
    }
    s.device->CreateShaderResourceView(texture.resource.Get(), &view, at(s.views, index, s.view_step));
    s.view_texture[index] = key;
}

// Pone en la posición `index` del espejo la vista del juego `slot`.
void make_view(State& s, std::uint32_t index, const ViewSlot& slot)
{
    const D3D12_CPU_DESCRIPTOR_HANDLE handle = at(s.views, index, s.view_step);
    s.view_serial[index] = slot.serial;
    s.view_texture.erase(index);
    if (s.strides_mapped != nullptr && index < strides_count) {
        s.strides_mapped[index] = 0;
    }
    if (slot.kind == view_kind::constants) {
        Place place;
        // Entre 256 bytes y 64 KiB, que es lo más que mide una vista de constantes en PC
        // (un tamaño disparatado en el hueco no debe pedir un búfer de paso gigante).
        const std::uint64_t size = slot.extra < 256 ? 256 : slot.extra > 65536 ? 65536 : slot.extra;
        // En su sitio si empieza en un múltiplo de 256, que es lo que exige PC; si no,
        // por copia (son pocos bytes).
        const bool readable = slot.subject % 256 == 0 ? s.memory.view(slot.subject, size, place)
                                                       : s.memory.copy(slot.subject, size, place);
        if (!readable || place.address % 256 != 0) {
            null_view(s, index);
            note(s, "vista de constantes sobre memoria ilegible");
            return;
        }
        const D3D12_CONSTANT_BUFFER_VIEW_DESC view{place.address, static_cast<UINT>((size + 255) & ~std::uint64_t{255})};
        s.device->CreateConstantBufferView(&view, handle);
        ++s.draw_notes[place.in_place ? "vistas de constantes puestas, en su sitio" : "vistas de constantes puestas, por copia"];
        if (!place.in_place) {
            s.view_serial[index] = 0; // la copia dura lo que este envío: la próxima vez se rehace
        }
        return;
    }
    ViewDetail detail;
    const bool described = view_detail(slot.serial, detail) && detail.description_bytes >= 40;
    if (slot.kind == view_kind::shader) {
        const This resource = reinterpret_cast<This>(slot.subject);
        ResourceDescription description;
        if (!resource_describe(resource, description)) {
            null_view(s, index);
            note(s, "vista de lectura sin recurso");
            return;
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        if (described) {
            std::memcpy(&view, detail.description, sizeof(view));
            view.Format = pc_format(static_cast<std::uint32_t>(view.Format));
        }
        if (description.dimension == resource_dimension::buffer) {
            std::uint8_t* data = nullptr;
            std::uint64_t size = 0;
            if (!described || !resource_bytes(resource, data, size)) {
                null_view(s, index);
                note(s, "vista de lectura de un búfer sin descripción o sin memoria");
                return;
            }
            put_buffer_view(s, index, reinterpret_cast<std::uint64_t>(data), size, view);
            return;
        }
        Texture* texture = texture_with_contents(s, resource);
        if (texture == nullptr) {
            null_view(s, index);
            note(s, "vista de lectura de una textura sin pareja (forma que aún no se crea)");
            return;
        }
        put_texture_view(s, index, *texture, resource, described, view);
        ++s.draw_notes[texture->target || texture->depth ? "vistas de textura puestas, sobre un destino de dibujo"
                                                         : "vistas de textura puestas, sobre una textura del juego"];
        return;
    }
    if (slot.kind == view_kind::placed_shader && described && detail.placed) {
        // Memoria que el juego ha colocado él mismo, sin objeto recurso: su descripción
        // de recurso y la de la vista vienen con la vista, y la dirección en el hueco.
        ResourceDescription description;
        std::memcpy(&description, detail.placed_resource, sizeof(description));
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        std::memcpy(&view, detail.description, sizeof(view));
        view.Format = pc_format(static_cast<std::uint32_t>(view.Format));
        if (description.dimension == resource_dimension::buffer) {
            if (put_buffer_view(s, index, slot.subject, description.width, view)) {
                ++s.draw_notes["vistas sobre un búfer colocado por el juego, puestas"];
            }
            return;
        }
        // Una textura: su pareja lleva por clave la dirección. Si en esa dirección
        // había otra de otra forma, se sustituye; el contenido se trae cada vez que el
        // juego crea la vista de nuevo, que es cuando lo ha cambiado.
        const This key = reinterpret_cast<This>(slot.subject);
        const auto old = s.textures.find(key);
        if (old != s.textures.end() &&
            (old->second.width != description.width || old->second.height != description.height ||
                old->second.format != pc_format(description.format))) {
            flush(s);
            s.texture_bytes -= old->second.bytes;
            s.textures.erase(old);
        }
        Texture* texture = texture_described(s, key, description);
        if (texture == nullptr || texture->target || texture->depth) {
            null_view(s, index);
            note(s, "vista sobre una textura colocada por el juego de una forma que aún no se crea");
            return;
        }
        // El primer nivel de la vista (su quinta palabra), en las vistas 2D y en las de
        // lista de una sola capa.
        std::uint32_t words[10];
        std::memcpy(words, detail.description, sizeof(words));
        const bool single = description.dimension == resource_dimension::texture_2d && description.depth_or_array_size <= 1;
        const std::uint32_t first = words[1] == D3D12_SRV_DIMENSION_TEXTURE2D || (words[1] == D3D12_SRV_DIMENSION_TEXTURE2DARRAY && single)
                                        ? (words[4] < 15 ? words[4] : 15)
                                        : 0;
        fill(s, slot.subject, description, *texture, first);
        put_texture_view(s, index, *texture, key, true, view);
        ++s.draw_notes["vistas sobre una textura colocada por el juego, puestas"];
        return;
    }
    null_view(s, index);
    note(s, slot.kind == view_kind::unordered ? "vista de escritura, todavía sin poner"
                                              : "vista sobre memoria colocada por el juego, de escritura o sin descripción");
}

// Las vistas de una tabla del juego, puestas en el espejo. Devuelve la posición de su
// primer hueco en el montón, en bytes de consola.
std::uint32_t sync_table(State& s, Binding& binding, const BindingSide& side, std::uint32_t parameter,
    std::uint64_t handle)
{
    HeapSpan heap;
    if (handle >= binding.views.start && handle < binding.views.start + binding.views.bytes) {
        heap = binding.views;
    } else if (handle >= binding.samplers.start && handle < binding.samplers.start + binding.samplers.bytes) {
        heap = binding.samplers;
    } else if (!heap_containing(handle, heap)) {
        note(s, "tabla fuera de todo montón");
        return 0;
    }
    const std::uint32_t offset = static_cast<std::uint32_t>(handle - heap.start);
    std::uint32_t count = 16;
    if (side.root != nullptr && parameter < side.root->parameters.size()) {
        const TitleRootParameter& described = side.root->parameters[parameter];
        count = described.descriptors;
        if (described.unbounded) {
            note(s, "tabla con un tramo sin límite: solo se miran sus huecos acotados");
        }
    } else {
        note(s, "tabla sin firma de raíz del juego: se miran 16 huecos");
    }
    if (count > table_cap) {
        count = table_cap;
        note(s, "tabla recortada a 1024 huecos");
    }
    if (heap.kind == 1) {
        if (s.mirrored_samplers_start == 0) {
            s.mirrored_samplers_start = heap.start;
        } else if (s.mirrored_samplers_start != heap.start) {
            note(s, "tabla de otro montón de muestreadores que el reflejado");
            return offset;
        }
        const std::uint32_t first = offset / 16;
        for (std::uint32_t index = first; index < first + count && index < host_samplers; ++index) {
            std::uint64_t serial = 0;
            bool console = false;
            if (!read_sampler(handle + std::uint64_t{index - first} * 16, serial, console) || s.sampler_serial[index] == serial) {
                continue;
            }
            // Con la descripción que dio el juego, de consola (27 palabras) o de PC (13).
            D3D12_SAMPLER_DESC sampler{};
            ViewDetail detail;
            std::uint32_t words[27] = {};
            if (view_detail(serial, detail) && (detail.description_bytes == 108 || detail.description_bytes == 52)) {
                std::memcpy(words, detail.description, detail.description_bytes);
                sampler = detail.description_bytes == 108 ? console_sampler(words) : plain_sampler(words);
                ++s.draw_notes["muestreadores del juego puestos"];
            } else {
                sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
                sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
                sampler.MaxLOD = D3D12_FLOAT32_MAX;
                sampler.MaxAnisotropy = 1;
                sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
                note(s, "muestreador sin descripción: uno por omisión (lineal, repetido)");
            }
            s.device->CreateSampler(&sampler, at(s.samplers, index, s.sampler_step));
            s.sampler_serial[index] = serial;
        }
        return offset;
    }
    if (s.mirrored_views_start == 0) {
        s.mirrored_views_start = heap.start;
    } else if (s.mirrored_views_start != heap.start) {
        note(s, "tabla de otro montón de vistas que el reflejado");
        return offset;
    }
    const std::uint32_t first = offset / 32;
    ++s.draw_notes["tablas de vistas miradas"];
    s.draw_notes["huecos de tablas de vistas mirados"] += count;
    for (std::uint32_t index = first; index < first + count && index < null_view_slot; ++index) {
        ViewSlot slot;
        if (!read_view(handle + std::uint64_t{index - first} * 32, slot)) {
            ++s.draw_notes["huecos de tabla sin una vista nuestra"];
            continue;
        }
        if (s.view_serial[index] != slot.serial) {
            make_view(s, index, slot);
        }
        // Una textura que se va a leer tiene que estar en estado de lectura, salvo que
        // este mismo dibujo la tenga de destino.
        const auto textured = s.view_texture.find(index);
        if (textured != s.view_texture.end()) {
            bool is_target = textured->second == binding.depth;
            for (std::uint32_t colour = 0; colour < binding.colours; ++colour) {
                is_target = is_target || binding.colour[colour].resource == textured->second;
            }
            const auto found = s.textures.find(textured->second);
            if (!is_target && found != s.textures.end()) {
                transition(s, found->second.resource.Get(), found->second.state,
                    found->second.depth ? D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE
                                        : D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
            }
        }
    }
    return offset;
}

// Los bytes del juego que empiezan en `address`, sin saber cuántos son: en su sitio no
// hace falta saberlo; si hay que copiar, lo más que se deje leer. `aligned`: tienen que
// empezar en un múltiplo de 256 (constantes).
bool view_open(State& s, std::uint64_t address, Place& place, bool aligned = false)
{
    for (const std::uint64_t size : {std::uint64_t{65536}, std::uint64_t{4096}, std::uint64_t{256}}) {
        if (aligned && address % 256 != 0 ? s.memory.copy(address, size, place) : s.memory.view(address, size, place)) {
            return !aligned || place.address % 256 == 0;
        }
    }
    return false;
}

// Pone en la raíz de la tarjeta lo que cada etapa espera. Falso si el dibujo no se
// puede hacer.
bool bind_stages(State& s, Binding& binding, const HostPipeline& pipeline, BindingSide& side, bool compute)
{
    ID3D12GraphicsCommandList* list = s.list.Get();
    for (const StageBinding& stage : pipeline.stages) {
        if (stage.user_data_parameter >= 0) {
            std::uint32_t values[256] = {};
            const std::uint32_t dwords = stage.user_data_dwords < 256 ? stage.user_data_dwords : 256;
            for (const UserData& data : stage.user_data) {
                if (data.index >= dwords || data.slot >= 64) {
                    continue;
                }
                const RootArgument& argument = side.arguments[data.slot];
                if (data.root == 0) {
                    if (argument.type == RootArgument::constants && data.dword < argument.dwords.size()) {
                        values[data.index] = argument.dwords[data.dword];
                    } else {
                        note(s, "el sombreador lee una constante que el juego no puso");
                    }
                } else if (data.root == 2) {
                    if (argument.type == RootArgument::table) {
                        values[data.index] = sync_table(s, binding, side, data.slot, argument.value);
                    } else {
                        note(s, "el sombreador lee una tabla que el juego no puso");
                    }
                } else if (data.root >= 6) {
                    note(s, "palabra propia del traductor, puesta a cero");
                } else {
                    note(s, "dato de usuario de otra clase, puesto a cero");
                }
            }
            if (compute) {
                list->SetComputeRoot32BitConstants(static_cast<UINT>(stage.user_data_parameter), dwords, values, 0);
            } else {
                list->SetGraphicsRoot32BitConstants(static_cast<UINT>(stage.user_data_parameter), dwords, values, 0);
            }
        }
        for (const auto& [slot, parameter] : stage.root_cbvs) {
            Place place;
            if (slot >= 64 || side.arguments[slot].type != RootArgument::view ||
                !view_open(s, side.arguments[slot].value, place, true)) {
                return note(s, "dibujo sin hacer: constantes por raíz que el juego no puso o ilegibles");
            }
            if (compute) {
                list->SetComputeRootConstantBufferView(parameter, place.address);
            } else {
                list->SetGraphicsRootConstantBufferView(parameter, place.address);
            }
        }
        for (const auto& [slot, parameter] : stage.root_srvs) {
            D3D12_GPU_VIRTUAL_ADDRESS address = 0;
            if (slot == slot_strides || slot == slot_table_strides) {
                if (!strides_ready(s)) {
                    return note(s, "dibujo sin hacer: no hay tabla de pasos");
                }
                address = s.strides->GetGPUVirtualAddress();
            } else if (slot == slot_memory || slot == slot_addresses) {
                return note(s, "dibujo sin hacer: pide el directorio de memoria del traductor");
            } else {
                Place place;
                if (slot >= 64 || side.arguments[slot].type != RootArgument::view ||
                    !view_open(s, side.arguments[slot].value, place)) {
                    return note(s, "dibujo sin hacer: búfer por raíz que el juego no puso o ilegible");
                }
                if (!place.in_place) {
                    note(s, "búfer por raíz copiado sin saber su tamaño (64 KiB como mucho)");
                }
                address = place.address;
            }
            if (compute) {
                list->SetComputeRootShaderResourceView(parameter, address);
            } else {
                list->SetGraphicsRootShaderResourceView(parameter, address);
            }
        }
        if (!stage.root_uavs.empty()) {
            return note(s, "dibujo sin hacer: escribe en un búfer por raíz");
        }
    }
    return true;
}

bool do_draw(State& s, Binding& binding, const std::uint32_t* arguments, bool indexed)
{
    ++s.draws;
    if (s.views == nullptr) {
        return note(s, "dibujo sin hacer: la tarjeta no dio los montones espejo");
    }
    if (binding.pipeline == nullptr) {
        return note(s, "dibujo sin hacer: sin operación puesta");
    }
    const HostPipeline* pipeline = pipeline_for(s, binding.pipeline);
    if (pipeline == nullptr) {
        return note(s, "dibujo sin hacer: su operación no se pudo crear");
    }
    if (pipeline->compute || pipeline->mesh) {
        return note(s, "dibujo sin hacer: la operación puesta no es de vértices");
    }
    ID3D12GraphicsCommandList* list = s.list.Get();

    // Destinos.
    D3D12_CPU_DESCRIPTOR_HANDLE colours[8];
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    for (std::uint32_t index = 0; index < binding.colours; ++index) {
        Texture* texture = binding.colour[index].resource != nullptr ? texture_for(s, binding.colour[index].resource) : nullptr;
        if (texture == nullptr || !texture->target) {
            return note(s, "dibujo sin hacer: un destino de color sin pareja en la tarjeta");
        }
        transition(s, texture->resource.Get(), texture->state, D3D12_RESOURCE_STATE_RENDER_TARGET);
        colours[index] = target_view(s, *texture, binding.colour[index].view_format);
        width = texture->width;
        height = texture->height;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE depth{};
    bool has_depth = false;
    if (binding.depth != nullptr) {
        Texture* texture = texture_for(s, binding.depth);
        if (texture == nullptr || !texture->depth) {
            return note(s, "dibujo sin hacer: el destino de profundidad no tiene pareja en la tarjeta");
        }
        transition(s, texture->resource.Get(), texture->state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        depth = depth_view(s, *texture, binding.depth_format);
        has_depth = true;
        width = width != 0 ? width : texture->width;
        height = height != 0 ? height : texture->height;
    }
    if (binding.colours == 0 && !has_depth) {
        return note(s, "dibujo sin hacer: sin destinos");
    }
    list->OMSetRenderTargets(binding.colours, binding.colours != 0 ? colours : nullptr, FALSE, has_depth ? &depth : nullptr);
    if (!binding.viewports.empty()) {
        list->RSSetViewports(static_cast<UINT>(binding.viewports.size()), binding.viewports.data());
    } else {
        const D3D12_VIEWPORT whole{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
        list->RSSetViewports(1, &whole);
    }
    if (!binding.scissors.empty()) {
        list->RSSetScissorRects(static_cast<UINT>(binding.scissors.size()), binding.scissors.data());
    } else {
        const D3D12_RECT whole{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
        list->RSSetScissorRects(1, &whole);
    }
    list->OMSetBlendFactor(binding.blend);
    list->OMSetStencilRef(binding.stencil);

    ID3D12DescriptorHeap* heaps[2] = {s.views.Get(), s.samplers.Get()};
    list->SetDescriptorHeaps(2, heaps);
    list->SetPipelineState(pipeline->state.Get());
    list->SetGraphicsRootSignature(pipeline->root.Get());

    // Las topologías de la consola que PC no tiene (rectángulos de tres vértices) se
    // dibujan como triángulos: falta la mitad de cada rectángulo hasta que haya una
    // etapa que lo complete.
    D3D_PRIMITIVE_TOPOLOGY topology = static_cast<D3D_PRIMITIVE_TOPOLOGY>(binding.topology);
    if (pipeline->rectangles || binding.topology == 0 || (binding.topology > 13 && binding.topology < 33)) {
        topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
        if (pipeline->rectangles) {
            note(s, "rectángulos de consola dibujados como triángulos");
        }
    }
    list->IASetPrimitiveTopology(topology);

    D3D12_VERTEX_BUFFER_VIEW vertices[32] = {};
    for (std::uint32_t slot = 0; slot < binding.vertex_slots; ++slot) {
        const VertexView& from = binding.vertex[slot];
        Place place;
        if (from.address != 0 && from.bytes != 0 && s.memory.view(from.address, from.bytes, place)) {
            vertices[slot] = D3D12_VERTEX_BUFFER_VIEW{place.address, from.bytes, from.stride};
        } else if (from.address != 0) {
            note(s, "búfer de vértices ilegible");
        }
    }
    if (binding.vertex_slots != 0) {
        list->IASetVertexBuffers(0, binding.vertex_slots, vertices);
    }
    if (indexed) {
        Place place;
        if (binding.index_address == 0 || binding.index_bytes == 0 ||
            !s.memory.view(binding.index_address, binding.index_bytes, place)) {
            return note(s, "dibujo sin hacer: sin búfer de índices");
        }
        const D3D12_INDEX_BUFFER_VIEW indices{place.address, binding.index_bytes, static_cast<DXGI_FORMAT>(binding.index_format)};
        list->IASetIndexBuffer(&indices);
    }
    if (!bind_stages(s, binding, *pipeline, binding.graphics, false)) {
        return false;
    }
    if (indexed) {
        list->DrawIndexedInstanced(arguments[0], arguments[1], arguments[2], static_cast<INT>(arguments[3]), arguments[4]);
    } else {
        list->DrawInstanced(arguments[0], arguments[1], arguments[2], arguments[3]);
    }
    s.pending = true;
    ++s.draws_done;
    return true;
}

void clear_depth(State& s, const Op& op)
{
    Texture* texture = texture_for(s, op.resource);
    if (texture == nullptr || !texture->depth || s.depth_views == nullptr) {
        note(s, "borrado de profundidad sin pareja en la tarjeta");
        return;
    }
    transition(s, texture->resource.Get(), texture->state, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    const D3D12_CPU_DESCRIPTOR_HANDLE view = depth_view(s, *texture, op.view_format);
    const bool has_stencil = depth_view_format(texture->format) == DXGI_FORMAT_D24_UNORM_S8_UINT ||
                             depth_view_format(texture->format) == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    D3D12_CLEAR_FLAGS flags = static_cast<D3D12_CLEAR_FLAGS>(op.a & (has_stencil ? 3u : 1u));
    if (flags == 0) {
        return;
    }
    s.list->ClearDepthStencilView(view, flags, op.colour[0], static_cast<UINT8>(op.b), 0, nullptr);
    s.pending = true;
    ++s.draw_notes["borrados de profundidad hechos"];
}

void set_argument(BindingSide& side, const Recording& recording, const Op& op, RootArgument::Type type)
{
    if (op.a >= 64) {
        return;
    }
    RootArgument& argument = side.arguments[op.a];
    if (type == RootArgument::constants) {
        // Las palabras se ponen a partir de la que dice `b`, sin tocar las demás.
        if (argument.type != RootArgument::constants) {
            argument.dwords.clear();
        }
        argument.type = RootArgument::constants;
        const std::size_t first = static_cast<std::size_t>(op.b);
        const std::size_t count = op.data_bytes / 4;
        if (argument.dwords.size() < first + count) {
            argument.dwords.resize(first + count, 0);
        }
        std::memcpy(argument.dwords.data() + first, recording.data.data() + op.data_at, count * 4);
        return;
    }
    argument.type = type;
    argument.value = op.b;
}

} // namespace

bool draw_start(State& s)
{
    D3D12_DESCRIPTOR_HEAP_DESC views{};
    views.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    views.NumDescriptors = host_views;
    views.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    D3D12_DESCRIPTOR_HEAP_DESC samplers{};
    samplers.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    samplers.NumDescriptors = host_samplers;
    samplers.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    D3D12_DESCRIPTOR_HEAP_DESC targets{};
    targets.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    targets.NumDescriptors = target_ring;
    D3D12_DESCRIPTOR_HEAP_DESC depths{};
    depths.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    depths.NumDescriptors = depth_ring;
    if (FAILED(s.device->CreateDescriptorHeap(&views, IID_PPV_ARGS(&s.views))) ||
        FAILED(s.device->CreateDescriptorHeap(&samplers, IID_PPV_ARGS(&s.samplers))) ||
        FAILED(s.device->CreateDescriptorHeap(&targets, IID_PPV_ARGS(&s.target_views))) ||
        FAILED(s.device->CreateDescriptorHeap(&depths, IID_PPV_ARGS(&s.depth_views)))) {
        draw_stop(s);
        return false;
    }
    s.view_step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    s.sampler_step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    s.target_step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    s.depth_step = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    s.view_serial.assign(host_views, 0);
    s.sampler_serial.assign(host_samplers, 0);
    null_view(s, null_view_slot);
    return true;
}

void draw_stop(State& s)
{
    s.strides.Reset();
    s.strides_mapped = nullptr;
    s.views.Reset();
    s.samplers.Reset();
    s.target_views.Reset();
    s.depth_views.Reset();
    s.view_serial.clear();
    s.sampler_serial.clear();
    s.view_texture.clear();
    s.mirrored_views_start = 0;
    s.mirrored_samplers_start = 0;
}

void apply(State& s, Binding& binding, const Recording& recording, const Op& op)
{
    const std::uint8_t* data = recording.data.data() + op.data_at;
    switch (op.kind) {
    case OpKind::clear_depth:
        clear_depth(s, op);
        break;
    case OpKind::heaps:
        for (std::uint32_t index = 0; index < op.data_bytes / sizeof(HeapSpan); ++index) {
            HeapSpan span;
            std::memcpy(&span, data + index * sizeof(HeapSpan), sizeof(span));
            (span.kind == 1 ? binding.samplers : binding.views) = span;
        }
        break;
    case OpKind::graphics_root:
        binding.graphics.root = op.root;
        break;
    case OpKind::compute_root:
        binding.compute.root = op.root;
        break;
    case OpKind::graphics_table:
        set_argument(binding.graphics, recording, op, RootArgument::table);
        break;
    case OpKind::compute_table:
        set_argument(binding.compute, recording, op, RootArgument::table);
        break;
    case OpKind::graphics_constants:
        set_argument(binding.graphics, recording, op, RootArgument::constants);
        break;
    case OpKind::compute_constants:
        set_argument(binding.compute, recording, op, RootArgument::constants);
        break;
    case OpKind::graphics_view:
        set_argument(binding.graphics, recording, op, RootArgument::view);
        break;
    case OpKind::compute_view:
        set_argument(binding.compute, recording, op, RootArgument::view);
        break;
    case OpKind::topology:
        binding.topology = op.a;
        break;
    case OpKind::viewports:
        binding.viewports.resize(op.data_bytes / sizeof(D3D12_VIEWPORT));
        std::memcpy(binding.viewports.data(), data, binding.viewports.size() * sizeof(D3D12_VIEWPORT));
        break;
    case OpKind::scissors:
        binding.scissors.resize(op.data_bytes / sizeof(D3D12_RECT));
        std::memcpy(binding.scissors.data(), data, binding.scissors.size() * sizeof(D3D12_RECT));
        break;
    case OpKind::blend_factor:
        std::memcpy(binding.blend, op.colour, sizeof(binding.blend));
        break;
    case OpKind::stencil_ref:
        binding.stencil = op.a;
        break;
    case OpKind::index_buffer:
        binding.index_address = op.b;
        binding.index_bytes = op.a;
        binding.index_format = static_cast<std::uint32_t>(op.c);
        break;
    case OpKind::vertex_buffers: {
        const std::uint32_t count = op.data_bytes != 0 ? op.data_bytes / sizeof(VertexView) : static_cast<std::uint32_t>(op.b);
        for (std::uint32_t index = 0; index < count && op.a + index < 32; ++index) {
            VertexView view;
            if (op.data_bytes != 0) {
                std::memcpy(&view, data + index * sizeof(VertexView), sizeof(view));
            }
            binding.vertex[op.a + index] = view;
            if (op.a + index + 1 > binding.vertex_slots) {
                binding.vertex_slots = op.a + index + 1;
            }
        }
        break;
    }
    case OpKind::targets:
        binding.colours = op.data_bytes / sizeof(TargetRef);
        std::memcpy(binding.colour, data, binding.colours * sizeof(TargetRef));
        binding.depth = op.resource;
        binding.depth_format = op.view_format;
        break;
    case OpKind::draw:
    case OpKind::draw_indexed: {
        std::uint32_t arguments[5] = {};
        std::memcpy(arguments, data, op.data_bytes < sizeof(arguments) ? op.data_bytes : sizeof(arguments));
        do_draw(s, binding, arguments, op.kind == OpKind::draw_indexed);
        break;
    }
    case OpKind::dispatch:
        ++s.dispatches;
        break;
    case OpKind::upscale: {
        // La ampliación que el juego pide a su reescalador: por ahora, la parte dibujada
        // de la imagen pequeña estirada al destino.
        std::uint32_t sizes[4] = {};
        std::memcpy(sizes, data, op.data_bytes < sizeof(sizes) ? op.data_bytes : sizeof(sizes));
        Texture* from = texture_for(s, reinterpret_cast<This>(op.b));
        Texture* to = texture_for(s, op.resource);
        if (from == nullptr || from->width == 0 || from->height == 0) {
            note(s, "ampliación sin hacer: la imagen de origen no tiene pareja en la tarjeta");
            break;
        }
        if (to == nullptr) {
            ResourceDescription wanted{};
            static int shown = 0;
            if (resource_describe(op.resource, wanted) && shown++ < 3) {
                std::printf("diagnóstico: destino de la ampliación sin pareja: dimensión %u, %llu x %u x %u, %u niveles, formato %u, "
                            "indicadores %#x\n",
                    wanted.dimension, static_cast<unsigned long long>(wanted.width), wanted.height, wanted.depth_or_array_size,
                    wanted.mip_levels, wanted.format, wanted.flags);
            }
            note(s, "ampliación sin hacer: el destino no tiene pareja en la tarjeta");
            break;
        }
        const float part_x = sizes[0] != 0 && sizes[0] < from->width ? static_cast<float>(sizes[0]) / static_cast<float>(from->width) : 1.0f;
        const float part_y = sizes[1] != 0 && sizes[1] < from->height ? static_cast<float>(sizes[1]) / static_cast<float>(from->height) : 1.0f;
        if (stretch(s, *from, *to, part_x, part_y)) {
            ++s.draw_notes["ampliaciones hechas (simple, lineal)"];
        } else {
            note(s, "ampliación sin hacer: en el destino no se puede dibujar");
        }
        break;
    }
    default:
        break;
    }
}

std::vector<std::string> draw_summary(const State& s)
{
    std::vector<std::string> out;
    if (s.draws + s.dispatches == 0) {
        return out;
    }
    out.push_back("tarjeta, dibujos: " + std::to_string(s.draws_done) + " hechos de " + std::to_string(s.draws) +
                  " pedidos; cálculos pedidos (todavía sin ejecutar): " + std::to_string(s.dispatches));
    for (const auto& [what, count] : s.draw_notes) {
        out.push_back("tarjeta, " + what + ": " + std::to_string(count));
    }
    return out;
}

} // namespace internal

} // namespace lt::graphics::host
