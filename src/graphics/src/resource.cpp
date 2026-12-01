// Recursos: los búferes y texturas que el juego crea en la tarjeta.
//
// En la consola un recurso es memoria con una descripción. El juego crea casi todos
// sobre memoria que ha colocado él mismo; unos pocos piden que la memoria la ponga el
// dispositivo. Este dispositivo solo escucha: guarda la descripción y dónde está la
// memoria, y da memoria de verdad a los recursos que la piden, porque el juego la
// escribe y la lee por su dirección.
//
// Formas y orden de la tabla, de `crates/victory-gpu/src/resource.rs` de la capa de
// referencia. El tamaño de una textura es el de su orden de memoria en la consola; si
// su formato no tiene orden conocido se calcula sin reordenar y se cuenta cuántas veces.
#include "resource.h"

#include "lt/graphics/graphics.h"
#include "host/host.h"
#include "resource_types.h"

#include <cstdio>
#include <cstring>
#include <mutex>

namespace lt::graphics {

namespace {

constexpr std::uint64_t kib_64 = 64ull << 10;
constexpr std::uint64_t mib_4 = 4ull << 20;
constexpr std::uint32_t buffer_dimension = 1;
constexpr std::uint32_t texture_3d = 4;

struct HeapProperties {
    std::uint32_t kind;
    std::uint32_t processor_pages;
    std::uint32_t pool;
    std::uint32_t creation_nodes;
    std::uint32_t visible_nodes;
};
static_assert(sizeof(HeapProperties) == 20);

// La descripción nueva: la simple y, detrás, una región de tres palabras.
struct ResourceDescription1 {
    ResourceDescription description;
    std::uint32_t mip_region[3];
};
static_assert(sizeof(ResourceDescription1) == 72);

struct AllocationInfo {
    std::uint64_t size;
    std::uint64_t alignment;
};

struct AllocationInfo1 {
    std::uint64_t offset;
    std::uint64_t alignment;
    std::uint64_t size;
};

struct Resource {
    Object object;
    ResourceDescription description{};
    HeapProperties heap{};
    std::uint32_t heap_flags = 0;
    std::uint64_t address = 0; // dónde está su memoria
    void* owned = nullptr;     // si la memoria la puso el dispositivo
    std::uint64_t owned_attributes = 0;
    This placed_in = nullptr;  // el montón del que toma un trozo, con una referencia

    ~Resource();
};

// La descripción de un montón de la tarjeta.
struct HeapDescription {
    std::uint64_t size;
    HeapProperties properties;
    std::uint64_t alignment;
    std::uint32_t flags;
};
static_assert(sizeof(HeapDescription) == 48);

// Un montón: memoria que el juego pide al dispositivo para colocar después recursos
// dentro, cada uno en su desplazamiento.
struct Heap {
    Object object;
    HeapDescription description{};
    void* memory = nullptr;
    std::uint64_t attributes = 0;

    ~Heap();
};

std::atomic<std::uint64_t> g_heaps{0};
std::atomic<std::uint64_t> g_heap_bytes{0};
std::atomic<std::uint64_t> g_placed{0};

std::atomic<std::uint64_t> g_buffers{0};
std::atomic<std::uint64_t> g_textures{0};
std::atomic<std::uint64_t> g_at_address{0};
std::atomic<std::uint64_t> g_committed{0};
std::atomic<std::uint64_t> g_committed_bytes{0};
std::atomic<std::uint64_t> g_texture_sizes_estimated{0};
std::atomic<std::uint64_t> g_page_pools{0};
std::atomic<std::uint64_t> g_page_pool_pages{0};

std::atomic<AllocateRoutine> g_allocate{nullptr};
std::atomic<ReleaseRoutine> g_release{nullptr};

// Devuelve memoria puesta por el dispositivo por donde vino.
void release_card_memory(void* memory, std::uint64_t attributes)
{
    if (memory == nullptr) {
        return;
    }
    const ReleaseRoutine release = g_release.load(std::memory_order_acquire);
    if (release != nullptr && attributes != 0) {
        release(memory, attributes);
    } else {
        VirtualFree(memory, 0, MEM_RELEASE);
    }
}

Resource::~Resource()
{
    host::forget(&object); // su pareja en la tarjeta, si la tenía
    release_card_memory(owned, owned_attributes);
    if (placed_in != nullptr) {
        using ReleaseFn = ULONG(WINAPI*)(This);
        reinterpret_cast<ReleaseFn>(placed_in->table[2])(placed_in);
    }
}

Heap::~Heap()
{
    release_card_memory(memory, attributes);
}

std::mutex g_committed_mutex;
std::vector<std::string> g_committed_list;

std::uint64_t round_up(std::uint64_t value, std::uint64_t alignment)
{
    return (value + alignment - 1) / alignment * alignment;
}

bool power_of_two(std::uint64_t value)
{
    return value != 0 && (value & (value - 1)) == 0;
}

// Bytes por elemento y ancho del elemento en píxeles (4 en los formatos comprimidos por
// bloques), por número de formato. La consola añade unos pocos a los de PC.
bool element_of(std::uint32_t format, std::uint64_t& bytes, std::uint64_t& block)
{
    const auto in = [format](std::uint32_t first, std::uint32_t last) { return format >= first && format <= last; };
    block = 1;
    if (in(1, 4)) {
        bytes = 16;
    } else if (in(5, 8)) {
        bytes = 12;
    } else if (in(9, 22)) {
        bytes = 8;
    } else if (in(23, 47) || format == 67 || in(87, 93) || format == 116 || format == 117 || format == 189 ||
               format == 191) {
        bytes = 4;
    } else if (in(118, 120)) {
        bytes = 3;
    } else if (in(48, 59) || format == 68 || format == 69 || format == 85 || format == 86 || format == 115) {
        bytes = 2;
    } else if (in(60, 65) || format == 190) {
        bytes = 1;
    } else if (in(70, 72) || in(79, 81)) {
        bytes = 8;
        block = 4;
    } else if (in(73, 78) || in(82, 84) || in(94, 99)) {
        bytes = 16;
        block = 4;
    } else {
        return false;
    }
    return true;
}

std::uint32_t mip_count(const ResourceDescription& description)
{
    if (description.mip_levels != 0) {
        return description.mip_levels;
    }
    std::uint64_t largest = description.width > description.height ? description.width : description.height;
    if (description.dimension == texture_3d && description.depth_or_array_size > largest) {
        largest = description.depth_or_array_size;
    }
    std::uint32_t levels = 0;
    for (largest = largest == 0 ? 1 : largest; largest != 0; largest >>= 1) {
        ++levels;
    }
    return levels;
}

// Bytes y alineación que ocupa un recurso.
bool footprint(const ResourceDescription& description, AllocationInfo& out)
{
    std::uint64_t bytes = 0;
    texture::Texture ordered;
    if (description.dimension != buffer_dimension && console_texture(description, ordered)) {
        // Como la consola: la alineación del propio orden, salvo que se pida más. El juego
        // guarda estos tamaños en sus tablas de texturas y los compara con lo que carga.
        const std::uint64_t alignment =
            description.alignment > ordered.alignment ? description.alignment : ordered.alignment;
        if (!power_of_two(alignment)) {
            return false;
        }
        out = AllocationInfo{round_up(ordered.size, alignment), alignment};
        return true;
    }
    if (description.dimension == buffer_dimension) {
        bytes = description.width;
    } else {
        std::uint64_t element = 0;
        std::uint64_t block = 1;
        if (!element_of(description.format, element, block)) {
            return false;
        }
        const bool volume = description.dimension == texture_3d;
        const std::uint64_t depth = volume ? description.depth_or_array_size : 1;
        const std::uint64_t slices = volume ? 1 : description.depth_or_array_size;
        const std::uint32_t mips = mip_count(description);
        for (std::uint32_t mip = 0; mip < mips && mip < 64; ++mip) {
            const std::uint64_t w = ((description.width >> mip) > 1 ? (description.width >> mip) : 1) + block - 1;
            const std::uint64_t h =
                ((static_cast<std::uint64_t>(description.height) >> mip) > 1 ? (description.height >> mip) : 1) +
                block - 1;
            const std::uint64_t d = (depth >> mip) > 1 ? (depth >> mip) : 1;
            bytes += (w / block) * (h / block) * d * element;
        }
        bytes *= slices == 0 ? 1 : slices;
        bytes *= description.sample_count == 0 ? 1 : description.sample_count;
        g_texture_sizes_estimated.fetch_add(1, std::memory_order_relaxed);
    }
    if (bytes == 0) {
        return false;
    }
    const std::uint64_t minimum = description.sample_count > 1 ? mib_4 : kib_64;
    const std::uint64_t alignment = description.alignment > minimum ? description.alignment : minimum;
    if (!power_of_two(alignment)) {
        return false;
    }
    out = AllocationInfo{round_up(bytes, kib_64), alignment};
    return true;
}

template <typename Description, typename Each>
AllocationInfo place(const Description* descriptions, std::uint32_t count, Each each)
{
    AllocationInfo total{0, kib_64};
    for (std::uint32_t index = 0; descriptions != nullptr && index < count; ++index) {
        ResourceDescription description;
        std::memcpy(&description, &descriptions[index], sizeof(description));
        AllocationInfo one;
        if (!footprint(description, one)) {
            each(index, AllocationInfo1{~0ull, 0, ~0ull});
            return AllocationInfo{~0ull, 0};
        }
        const std::uint64_t offset = round_up(total.size, one.alignment);
        each(index, AllocationInfo1{offset, one.alignment, one.size});
        total.size = offset + one.size;
        total.alignment = total.alignment > one.alignment ? total.alignment : one.alignment;
    }
    return total;
}

// Lo que ocupan varios recursos puestos uno detrás de otro. Devuelve 16 bytes por un
// primer argumento oculto.
AllocationInfo* WINAPI allocation_info(AllocationInfo* out, This, std::uint32_t, std::uint32_t count,
    const ResourceDescription* descriptions)
{
    tally(Kind::device, 25);
    *out = place(descriptions, count, [](std::uint32_t, const AllocationInfo1&) {});
    return out;
}

// Lo mismo para la descripción nueva, diciendo además dónde va cada uno.
AllocationInfo* WINAPI allocation_info_each(AllocationInfo* out, This, std::uint32_t, std::uint32_t count,
    const ResourceDescription1* descriptions, AllocationInfo1* each)
{
    tally(Kind::device, 108);
    *out = place(descriptions, count, [each](std::uint32_t index, const AllocationInfo1& info) {
        if (each != nullptr) {
            each[index] = info;
        }
    });
    return out;
}

// El objeto recurso ---------------------------------------------------------------

Resource& resource_of(This self)
{
    return *reinterpret_cast<Resource*>(self);
}

// La memoria está siempre a la vista: no se distinguen subrecursos.
HRESULT WINAPI map(This self, std::uint32_t, const void*, void** out)
{
    tally(Kind::resource, 8);
    if (out != nullptr) {
        *out = reinterpret_cast<void*>(resource_of(self).address);
    }
    return S_OK;
}

void WINAPI describe(This self, ResourceDescription* out)
{
    if (out != nullptr) {
        *out = resource_of(self).description;
    }
}

std::uint64_t WINAPI card_address(This self)
{
    tally(Kind::resource, 11);
    return resource_of(self).address;
}

HRESULT WINAPI heap_properties(This self, HeapProperties* properties, std::uint32_t* flags)
{
    if (properties != nullptr) {
        *properties = resource_of(self).heap;
    }
    if (flags != nullptr) {
        *flags = resource_of(self).heap_flags;
    }
    return S_OK;
}

const Table& resource_table()
{
    static const Table built = [] {
        Table made = missing_table<Kind::resource>();
        fill_object_methods(made);
        made[0] = slot(&query_created<Kind::resource>);
        made[2] = slot(&release_owned<Resource>);
        made[7] = slot(&parent_device);
        made[8] = slot(&map);
        made[9] = heard<Kind::resource, 9>(); // dejar de mirar la memoria
        made[10] = slot(&describe);
        made[11] = slot(&card_address);
        made[14] = slot(&heap_properties);
        return made;
    }();
    return built;
}

Resource* new_resource(const ResourceDescription& description, const HeapProperties& heap, std::uint32_t heap_flags)
{
    Resource* resource = new Resource;
    resource->object.table = resource_table().data();
    resource->description = description;
    resource->heap = heap;
    resource->heap_flags = heap_flags;
    (description.dimension == buffer_dimension ? g_buffers : g_textures).fetch_add(1, std::memory_order_relaxed);
    return resource;
}

// Memoria para un recurso que la pide al dispositivo. Las direcciones de tarjeta de la
// consola caben en 40 bits y hay código del juego que rechaza las que no: se busca
// sitio por debajo de ese límite.
void* card_memory(std::uint64_t size)
{
    static std::mutex mutex;
    static std::uint64_t hint = 0x40'0000'0000ull;
    const std::lock_guard<std::mutex> lock(mutex);
    const std::uint64_t bytes = round_up(size, kib_64);
    for (int attempt = 0; attempt < 64 && hint + bytes < (1ull << 40); ++attempt) {
        void* at = VirtualAlloc(reinterpret_cast<void*>(hint), static_cast<SIZE_T>(bytes), MEM_RESERVE | MEM_COMMIT,
            PAGE_READWRITE);
        hint += bytes + kib_64;
        if (at != nullptr) {
            return at;
        }
    }
    return VirtualAlloc(nullptr, static_cast<SIZE_T>(bytes), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}

// Atributos de reparto para la memoria de un recurso: quién la pide, tamaño de página
// (bits 14 y 15: de 2 MiB a partir de 2 MiB, si no de 64 KiB), alineación como potencia
// de dos (bits 24 a 28) y clase de memoria (bits 29 a 32: escritura combinada para los
// montones que solo usa la tarjeta, normal para los que ve el procesador). Qué elige la
// consola de verdad no se sabe: es lo que usa la capa de referencia.
std::uint64_t resource_attributes(const AllocationInfo& info, std::uint32_t heap_kind)
{
    const std::uint64_t graphics_allocator = 128ull << 16;
    const std::uint64_t pages = info.size >= (2ull << 20) ? 2 : 1;
    const std::uint64_t memory = heap_kind == 1 ? 1 : 3;
    std::uint64_t log2 = 0;
    for (std::uint64_t alignment = info.alignment; alignment > 1; alignment >>= 1) {
        ++log2;
    }
    return graphics_allocator | pages << 14 | log2 << 24 | memory << 29;
}

// Como en la consola: del reparto general, que el juego desvía y contabiliza. A ceros.
void* card_allocation(const AllocationInfo& info, std::uint32_t heap_kind, std::uint64_t& attributes)
{
    attributes = 0;
    const AllocateRoutine allocate = g_allocate.load(std::memory_order_acquire);
    if (allocate == nullptr) {
        return card_memory(info.size);
    }
    attributes = resource_attributes(info, heap_kind);
    void* memory = allocate(static_cast<std::size_t>(info.size), attributes);
    if (memory != nullptr) {
        std::memset(memory, 0, static_cast<std::size_t>(info.size));
    }
    return memory;
}

HRESULT WINAPI create_committed(This, const HeapProperties* heap, std::uint32_t heap_flags,
    const ResourceDescription* description, std::uint32_t, const void*, const Guid* asked, This* out)
{
    if (heap == nullptr || description == nullptr) {
        return E_INVALIDARG;
    }
    AllocationInfo info;
    if (!footprint(*description, info)) {
        return E_INVALIDARG;
    }
    std::uint64_t attributes = 0;
    void* memory = card_allocation(info, heap->kind, attributes);
    if (memory == nullptr) {
        return E_OUTOFMEMORY;
    }
    Resource* resource = new_resource(*description, *heap, heap_flags);
    resource->owned = memory;
    resource->owned_attributes = attributes;
    resource->address = reinterpret_cast<std::uint64_t>(memory);
    g_committed.fetch_add(1, std::memory_order_relaxed);
    {
        const std::lock_guard<std::mutex> lock(g_committed_mutex);
        if (g_committed_list.size() < 24) {
            char text[200];
            std::snprintf(text, sizeof(text),
                "con memoria del dispositivo: dimensión %u, %llu x %u x %u, %u niveles, formato %u, %u muestras, disposición %#x, indicadores %#x, montón %u: %llu bytes",
                description->dimension, static_cast<unsigned long long>(description->width), description->height,
                description->depth_or_array_size, description->mip_levels, description->format, description->sample_count,
                description->layout, description->flags, heap->kind, static_cast<unsigned long long>(info.size));
            g_committed_list.emplace_back(text);
        }
    }
    g_committed_bytes.fetch_add(info.size, std::memory_order_relaxed);
    return hand_out(Kind::resource, resource, asked, out);
}

HRESULT WINAPI create_committed_older(This self, const HeapProperties* heap, std::uint32_t heap_flags,
    const ResourceDescription* description, std::uint32_t state, const void* clear, const Guid* asked, This* out)
{
    tally(Kind::device, 27);
    return create_committed(self, heap, heap_flags, description, state, clear, asked, out);
}

// La de la consola: la descripción trae además opciones que aquí no se usan.
HRESULT WINAPI create_committed_x(This self, const HeapProperties* heap, std::uint32_t heap_flags,
    const ResourceDescription* description, std::uint32_t state, const void* clear, const Guid* asked, This* out)
{
    tally(Kind::device, 76);
    return create_committed(self, heap, heap_flags, description, state, clear, asked, out);
}

// La de las interfaces nuevas: (montón, indicadores, descripción, disposición inicial,
// valor de borrado, sesión, número de formatos, formatos, interfaz, salida).
HRESULT WINAPI create_committed_newer(This self, const HeapProperties* heap, std::uint32_t heap_flags,
    const ResourceDescription* description, std::uint32_t, const void* clear, This, std::uint32_t,
    const std::uint32_t*, const Guid* asked, This* out)
{
    tally(Kind::device, 127);
    return create_committed(self, heap, heap_flags, description, 0, clear, asked, out);
}

// Montones y recursos colocados en ellos ---------------------------------------------

HeapDescription* WINAPI heap_describe(This self, HeapDescription* out)
{
    if (out != nullptr) {
        *out = reinterpret_cast<Heap*>(self)->description;
    }
    return out;
}

const Table& heap_table()
{
    static const Table built = [] {
        Table made = missing_table<Kind::heap>();
        fill_object_methods(made);
        made[0] = slot(&query_created<Kind::heap>);
        made[2] = slot(&release_owned<Heap>);
        made[7] = slot(&parent_device);
        made[8] = slot(&heap_describe);
        return made;
    }();
    return built;
}

// (descripción, interfaz, salida). La memoria, como la de los recursos con memoria
// propia, sale del reparto general de la consola.
HRESULT WINAPI create_heap(This, const HeapDescription* description, const Guid* asked, This* out)
{
    tally(Kind::device, 28);
    if (description == nullptr || description->size == 0 ||
        (description->alignment != 0 && !power_of_two(description->alignment))) {
        return E_INVALIDARG;
    }
    const AllocationInfo info{round_up(description->size, kib_64),
        description->alignment > kib_64 ? description->alignment : kib_64};
    std::uint64_t attributes = 0;
    void* memory = card_allocation(info, description->properties.kind, attributes);
    if (memory == nullptr) {
        return E_OUTOFMEMORY;
    }
    Heap* heap = new Heap;
    heap->object.table = heap_table().data();
    heap->description = *description;
    heap->memory = memory;
    heap->attributes = attributes;
    g_heaps.fetch_add(1, std::memory_order_relaxed);
    g_heap_bytes.fetch_add(info.size, std::memory_order_relaxed);
    return hand_out(Kind::heap, heap, asked, out);
}

// (montón, desplazamiento, descripción, disposición inicial, valor de borrado,
// interfaz, salida). El recurso guarda una referencia a su montón mientras viva.
HRESULT WINAPI create_placed(This, This heap_object, std::uint64_t offset, const ResourceDescription* description,
    std::uint32_t, const void*, const Guid* asked, This* out)
{
    tally(Kind::device, 29);
    if (heap_object == nullptr || description == nullptr) {
        return E_INVALIDARG;
    }
    const Heap& heap = *reinterpret_cast<const Heap*>(heap_object);
    AllocationInfo info;
    if (!footprint(*description, info) || offset % info.alignment != 0 || offset + info.size < offset ||
        offset + info.size > heap.description.size) {
        return E_INVALIDARG;
    }
    Resource* resource = new_resource(*description, heap.description.properties, heap.description.flags);
    resource->address = reinterpret_cast<std::uint64_t>(heap.memory) + offset;
    if (out != nullptr) {
        add_reference(heap_object);
        resource->placed_in = heap_object;
    }
    g_placed.fetch_add(1, std::memory_order_relaxed);
    return hand_out(Kind::resource, resource, asked, out);
}

// Dónde va cada subrecurso al copiarlo a un búfer de subida.
struct PlacedFootprint {
    std::uint64_t offset;
    std::uint32_t format;
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t depth;
    std::uint32_t row_pitch;
};
static_assert(sizeof(PlacedFootprint) == 32);

// La huella de un subrecurso (desplazamiento 0), su número de filas y el tamaño de una
// fila sin relleno. Profundidad y plantilla van en planos aparte, con filas de 512.
bool subresource(const ResourceDescription& description, std::uint32_t index, PlacedFootprint& out,
    std::uint32_t& rows, std::uint64_t& row_size)
{
    constexpr std::uint64_t pitch = 256;
    if (description.dimension == buffer_dimension) {
        if (index != 0 || description.width > UINT32_MAX) {
            return false;
        }
        out = PlacedFootprint{0, 0, static_cast<std::uint32_t>(description.width), 1, 1,
            static_cast<std::uint32_t>(round_up(description.width, pitch))};
        rows = 1;
        row_size = description.width;
        return true;
    }
    const std::uint32_t mips = mip_count(description);
    const bool volume = description.dimension == texture_3d;
    const std::uint32_t slices = volume || description.depth_or_array_size == 0 ? 1 : description.depth_or_array_size;
    const std::uint32_t mip = index % mips;
    const std::uint32_t plane = index / mips / slices;
    const bool depth_stencil =
        (description.format >= 19 && description.format <= 22) || (description.format >= 44 && description.format <= 47);
    std::uint32_t format = description.format;
    std::uint64_t alignment = pitch;
    if (depth_stencil && plane <= 1) {
        format = plane == 0 ? 39 : 60;
        alignment = 512;
    } else if (plane != 0) {
        return false;
    }
    std::uint64_t element = 0;
    std::uint64_t block = 1;
    if (!element_of(format, element, block)) {
        return false;
    }
    const std::uint64_t width = round_up((description.width >> mip) > 1 ? (description.width >> mip) : 1, block);
    const std::uint64_t full_height = description.height;
    const std::uint64_t height = round_up((full_height >> mip) > 1 ? (full_height >> mip) : 1, block);
    const std::uint32_t depth =
        volume ? ((description.depth_or_array_size >> mip) > 1 ? (description.depth_or_array_size >> mip) : 1u) : 1u;
    const std::uint64_t row = width / block * element;
    const std::uint64_t row_pitch = round_up(row, alignment);
    if (width > UINT32_MAX || height > UINT32_MAX || row_pitch > UINT32_MAX) {
        return false;
    }
    out = PlacedFootprint{0, format, static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), depth,
        static_cast<std::uint32_t>(row_pitch)};
    rows = static_cast<std::uint32_t>(height / block);
    row_size = row;
    return true;
}

// (descripción, primer subrecurso, cuántos, desplazamiento base, huellas, filas, tamaños
// de fila, total): cada subrecurso empieza en múltiplo de 512. Sin tamaño conocido, los
// valores «todo unos» que documenta la interfaz.
void WINAPI copyable_footprints(This, const ResourceDescription* description, std::uint32_t first,
    std::uint32_t count, std::uint64_t base, PlacedFootprint* layouts, std::uint32_t* rows,
    std::uint64_t* row_sizes, std::uint64_t* total)
{
    tally(Kind::device, 38);
    constexpr std::uint64_t placement = 512;
    std::uint64_t end = base;
    bool known = description != nullptr;
    for (std::uint32_t i = 0; i < count; ++i) {
        PlacedFootprint layout{~0ull, 0, 0, 0, 0, 0};
        std::uint32_t row_count = UINT32_MAX;
        std::uint64_t row_size = ~0ull;
        if (description != nullptr && subresource(*description, first + i, layout, row_count, row_size)) {
            layout.offset = round_up(end, placement);
            const std::uint64_t lines = std::uint64_t{row_count} * layout.depth;
            end = layout.offset + std::uint64_t{layout.row_pitch} * (lines > 0 ? lines - 1 : 0) + row_size;
        } else {
            known = false;
            layout = PlacedFootprint{~0ull, 0, 0, 0, 0, 0};
            row_count = UINT32_MAX;
            row_size = ~0ull;
        }
        if (layouts != nullptr) {
            layouts[i] = layout;
        }
        if (rows != nullptr) {
            rows[i] = row_count;
        }
        if (row_sizes != nullptr) {
            row_sizes[i] = row_size;
        }
    }
    if (total != nullptr) {
        *total = known ? end - base : ~0ull;
    }
}

// Un recurso sobre memoria que el juego ha colocado él mismo: (dirección, descripción,
// disposición inicial, valor de borrado, interfaz, salida).
HRESULT WINAPI create_at_address(This, std::uint64_t address, const ResourceDescription* description, std::uint32_t,
    const void*, const Guid* asked, This* out)
{
    tally(Kind::device, 133);
    if (description == nullptr || address == 0) {
        return E_INVALIDARG;
    }
    const HeapProperties standard{1, 0, 0, 1, 1};
    Resource* resource = new_resource(*description, standard, 0);
    resource->address = address;
    g_at_address.fetch_add(1, std::memory_order_relaxed);
    return hand_out(Kind::resource, resource, asked, out);
}

// Almacenes de páginas de 64 KiB que el juego pone luego en sus recursos por número de
// página: (dirección, páginas, salida del identificador).
HRESULT WINAPI register_page_pool(This, std::uint64_t address, std::uint32_t pages, std::uint64_t* out)
{
    tally(Kind::device, 74);
    if (out == nullptr || pages == 0 || address % kib_64 != 0) {
        return E_INVALIDARG;
    }
    g_page_pool_pages.fetch_add(pages, std::memory_order_relaxed);
    *out = g_page_pools.fetch_add(1, std::memory_order_relaxed) + 1;
    return S_OK;
}

HRESULT WINAPI unregister_page_pool(This, std::uint64_t handle)
{
    tally(Kind::device, 75);
    return handle != 0 && handle <= g_page_pools.load(std::memory_order_relaxed) ? S_OK : E_INVALIDARG;
}

} // namespace

void fill_resource_methods(Table& device)
{
    device[25] = slot(&allocation_info);
    device[27] = slot(&create_committed_older);
    device[28] = slot(&create_heap);
    device[29] = slot(&create_placed);
    device[38] = slot(&copyable_footprints);
    device[74] = slot(&register_page_pool);
    device[75] = slot(&unregister_page_pool);
    device[76] = slot(&create_committed_x);
    device[108] = slot(&allocation_info_each);
    device[127] = slot(&create_committed_newer);
    device[133] = slot(&create_at_address);
}

void set_card_allocator(AllocateRoutine allocate, ReleaseRoutine release)
{
    g_allocate.store(allocate, std::memory_order_release);
    g_release.store(release, std::memory_order_release);
}

bool resource_describe(This resource, ResourceDescription& out)
{
    if (resource == nullptr) {
        return false;
    }
    out = resource_of(resource).description;
    return true;
}

std::uint64_t resource_address(This resource)
{
    return resource != nullptr ? resource_of(resource).address : 0;
}

bool resource_bytes(This resource, std::uint8_t*& data, std::uint64_t& size)
{
    if (resource == nullptr) {
        return false;
    }
    const Resource& found = resource_of(resource);
    if (found.description.dimension != buffer_dimension || found.address == 0) {
        return false;
    }
    data = reinterpret_cast<std::uint8_t*>(found.address);
    size = found.description.width;
    return true;
}

std::vector<std::string> resource_summary()
{
    std::vector<std::string> out;
    const auto value = [](const std::atomic<std::uint64_t>& counter) { return counter.load(std::memory_order_relaxed); };
    if (value(g_buffers) + value(g_textures) != 0) {
        out.push_back("recursos creados: " + std::to_string(value(g_buffers)) + " búferes y " +
                      std::to_string(value(g_textures)) + " texturas; " + std::to_string(value(g_at_address)) +
                      " sobre memoria del juego y " + std::to_string(value(g_committed)) +
                      " con memoria puesta por el dispositivo (" + std::to_string(value(g_committed_bytes) >> 20) +
                      " MiB)");
    }
    {
        const std::lock_guard<std::mutex> lock(g_committed_mutex);
        out.insert(out.end(), g_committed_list.begin(), g_committed_list.end());
    }
    if (value(g_heaps) != 0) {
        out.push_back("montones creados: " + std::to_string(value(g_heaps)) + " (" +
                      std::to_string(value(g_heap_bytes) >> 20) + " MiB), recursos colocados en ellos: " +
                      std::to_string(value(g_placed)));
    }
    if (value(g_page_pools) != 0) {
        out.push_back("almacenes de páginas registrados: " + std::to_string(value(g_page_pools)) + ", con " +
                      std::to_string(value(g_page_pool_pages)) + " páginas de 64 KiB");
    }
    if (value(g_texture_sizes_estimated) != 0) {
        out.push_back("tamaños de textura de formato sin orden conocido, calculados sin reordenar: " +
                      std::to_string(value(g_texture_sizes_estimated)));
    }
    return out;
}

} // namespace lt::graphics
