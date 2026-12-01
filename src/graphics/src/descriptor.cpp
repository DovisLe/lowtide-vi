// Montones de descriptores y las vistas que el juego apunta en ellos.
//
// Un descriptor es un hueco de memoria de tamaño fijo. El juego pide que se escriba en
// él una vista (de una textura, de un búfer, un muestreador...) y luego copia esos
// huecos por su cuenta, como bytes, para componer sus tablas de recursos. Lo que se
// escribe en cada hueco es nuestro: basta con que identifique la vista.
//
// Tamaños, orden de la tabla y forma de los argumentos, de
// `crates/victory-gpu/src/descriptor.rs` de la capa de referencia.
#include "descriptor.h"

#include <cstring>
#include <map>
#include <mutex>
#include <unordered_map>

#include <malloc.h>

namespace lt::graphics {

namespace {

struct HeapDescription {
    std::uint32_t kind;
    std::uint32_t count;
    std::uint32_t flags;
    std::uint32_t nodes;
};

// El juego pasa, detrás de la descripción, memoria suya para los descriptores: una
// dirección y su tamaño en bytes.
struct Placement {
    std::uint64_t address;
    std::uint64_t size;
};

// Los montones vivos, por dónde empieza su memoria, y la descripción de cada vista
// creada, por su número.
std::mutex g_registry_mutex;
std::map<std::uint64_t, host::HeapSpan> g_heaps;
std::unordered_map<std::uint64_t, ViewDetail> g_details;

struct Heap {
    Object object;
    HeapDescription description{};
    std::uint64_t start = 0; // el primer descriptor
    void* memory = nullptr;  // si la memoria es nuestra

    ~Heap()
    {
        {
            const std::lock_guard<std::mutex> lock(g_registry_mutex);
            g_heaps.erase(start);
        }
        _aligned_free(memory);
    }
};

// Bytes por descriptor según el tipo de montón: vistas, muestreadores, destinos, profundidad.
constexpr std::uint32_t increments[] = {32, 16, 128, 128};

std::uint32_t increment_of(std::uint32_t kind)
{
    return kind < 4 ? increments[kind] : 0;
}

// Lo que se escribe en un hueco de vistas (32 bytes) o de muestreadores (16).
constexpr std::uint32_t view_tag = 0x5756544c;   // "LTVW"
constexpr std::uint32_t target_tag = 0x5452544c; // "LTRT"
constexpr std::uint32_t depth_tag = 0x5344544c;  // "LTDS"

enum class ViewKind : std::uint32_t {
    constants = 1,
    shader = 2,
    unordered = 3,
    placed_shader = 4,
    placed_unordered = 5,
    sampler = 6,
    console_sampler = 7,
    count,
};

struct ViewRecord {
    std::uint32_t tag;
    std::uint32_t kind;
    std::uint64_t subject; // el recurso, o la dirección que mira
    std::uint64_t extra;   // tamaño, recurso contador...
    std::uint64_t serial;  // orden de creación
};
static_assert(sizeof(ViewRecord) == 32);

struct SamplerRecord {
    std::uint32_t tag;
    std::uint32_t kind;
    std::uint64_t serial;
};
static_assert(sizeof(SamplerRecord) == 16);

// Vista de destino de dibujo o de profundidad: el recurso y la descripción que dio el juego.
struct TargetRecord {
    std::uint32_t tag;
    std::uint32_t described;
    This resource;
    std::uint32_t description[6];
};
static_assert(sizeof(TargetRecord) <= 128);

std::atomic<std::uint64_t> g_serial{0};
std::atomic<std::uint64_t> g_views[static_cast<unsigned>(ViewKind::count)];
std::atomic<std::uint64_t> g_targets{0};
std::atomic<std::uint64_t> g_copied{0};

void record_view(std::uint64_t handle, ViewKind kind, std::uint64_t subject, std::uint64_t extra,
    const void* description = nullptr, std::size_t description_bytes = 0, const void* placed_resource = nullptr)
{
    g_views[static_cast<unsigned>(kind)].fetch_add(1, std::memory_order_relaxed);
    if (handle == 0) {
        return;
    }
    const std::uint64_t serial = g_serial.fetch_add(1, std::memory_order_relaxed) + 1;
    if (kind != ViewKind::constants) {
        ViewDetail detail;
        if (description != nullptr && description_bytes <= sizeof(detail.description)) {
            detail.description_bytes = static_cast<std::uint32_t>(description_bytes);
            std::memcpy(detail.description, description, description_bytes);
        }
        if (placed_resource != nullptr) {
            detail.placed = true;
            std::memcpy(detail.placed_resource, placed_resource, sizeof(detail.placed_resource));
        }
        const std::lock_guard<std::mutex> lock(g_registry_mutex);
        g_details[serial] = detail;
    }
    if (kind == ViewKind::sampler || kind == ViewKind::console_sampler) {
        const SamplerRecord record{view_tag, static_cast<std::uint32_t>(kind), serial};
        std::memcpy(reinterpret_cast<void*>(handle), &record, sizeof(record));
        return;
    }
    const ViewRecord record{view_tag, static_cast<std::uint32_t>(kind), subject, extra, serial};
    std::memcpy(reinterpret_cast<void*>(handle), &record, sizeof(record));
}

void WINAPI create_constants_view(This, const std::uint32_t* description, std::uint64_t handle)
{
    tally(Kind::device, 17);
    if (description == nullptr) {
        return;
    }
    const std::uint64_t address = description[0] | static_cast<std::uint64_t>(description[1]) << 32;
    record_view(handle, ViewKind::constants, address, description[2]);
}

// Las descripciones de vistas de lectura y de escritura miden 40 bytes, como en PC.
constexpr std::size_t view_description_bytes = 40;

void WINAPI create_shader_view(This, This resource, const void* description, std::uint64_t handle)
{
    tally(Kind::device, 18);
    record_view(handle, ViewKind::shader, reinterpret_cast<std::uint64_t>(resource), 0, description,
        view_description_bytes);
}

void WINAPI create_unordered_view(This, This resource, This counter, const void* description, std::uint64_t handle)
{
    tally(Kind::device, 19);
    record_view(handle, ViewKind::unordered, reinterpret_cast<std::uint64_t>(resource),
        reinterpret_cast<std::uint64_t>(counter), description, view_description_bytes);
}

void record_target(This resource, const std::uint32_t* description, std::uint64_t handle, std::uint32_t tag)
{
    g_targets.fetch_add(1, std::memory_order_relaxed);
    if (handle == 0) {
        return;
    }
    TargetRecord record{tag, description != nullptr ? 1u : 0u, resource, {}};
    if (description != nullptr) {
        std::memcpy(record.description, description, sizeof(record.description));
    }
    std::memcpy(reinterpret_cast<void*>(handle), &record, sizeof(record));
}

void WINAPI create_target_view(This, This resource, const std::uint32_t* description, std::uint64_t handle)
{
    tally(Kind::device, 20);
    record_target(resource, description, handle, target_tag);
}

void WINAPI create_depth_view(This, This resource, const std::uint32_t* description, std::uint64_t handle)
{
    tally(Kind::device, 21);
    record_target(resource, description, handle, depth_tag);
}

void WINAPI create_sampler(This, const void* description, std::uint64_t handle)
{
    tally(Kind::device, 22);
    if (description != nullptr) {
        record_view(handle, ViewKind::sampler, 0, 0, description, 52); // trece palabras, como en PC
    }
}

void WINAPI create_sampler_x(This, const void* description, std::uint64_t handle)
{
    tally(Kind::device, 61);
    if (description != nullptr) {
        record_view(handle, ViewKind::console_sampler, 0, 0, description, 108); // veintisiete palabras
    }
}

// Vistas de memoria que el juego ha colocado él mismo, sin objeto recurso: descripción
// del recurso, descripción de la vista (con la dirección en los bytes 0x28 a 0x2f) y hueco.
void record_placed(const void* resource, const void* description, std::uint64_t handle, ViewKind kind)
{
    if (resource == nullptr || description == nullptr) {
        return;
    }
    std::uint64_t address = 0;
    std::memcpy(&address, static_cast<const std::uint8_t*>(description) + 0x28, sizeof(address));
    record_view(handle, kind, address, 0, description, 0x30, resource);
}

void WINAPI create_placed_shader_view(This, const void* resource, const void* description, std::uint64_t handle)
{
    tally(Kind::device, 70);
    record_placed(resource, description, handle, ViewKind::placed_shader);
}

void WINAPI create_placed_unordered_view(This, const void* resource, const void* description, std::uint64_t handle)
{
    tally(Kind::device, 71);
    record_placed(resource, description, handle, ViewKind::placed_unordered);
}

void copy_descriptors(std::uint32_t count, std::uint64_t destination, std::uint64_t source, std::uint32_t kind)
{
    const std::uint64_t step = increment_of(kind);
    if (step == 0 || destination == 0 || source == 0) {
        return;
    }
    std::memmove(reinterpret_cast<void*>(destination), reinterpret_cast<const void*>(source),
        static_cast<std::size_t>(count * step));
    g_copied.fetch_add(count, std::memory_order_relaxed);
}

void WINAPI copy_simple(This, std::uint32_t count, std::uint64_t destination, std::uint64_t source, std::uint32_t kind)
{
    tally(Kind::device, 24);
    copy_descriptors(count, destination, source, kind);
}

// Tramos de descriptores (inicio y cuenta cada uno) recogidos de los orígenes y
// repartidos a los destinos, en orden. Sin tamaños, cada tramo es de un descriptor.
void WINAPI copy_ranges(This, std::uint32_t destination_ranges, const std::uint64_t* destination_starts,
    const std::uint32_t* destination_sizes, std::uint32_t source_ranges, const std::uint64_t* source_starts,
    const std::uint32_t* source_sizes, std::uint32_t kind)
{
    tally(Kind::device, 23);
    const std::uint64_t step = increment_of(kind);
    if (step == 0 || destination_starts == nullptr || source_starts == nullptr) {
        return;
    }
    std::uint32_t destination_index = 0;
    std::uint64_t to = 0;
    std::uint32_t room = 0;
    for (std::uint32_t source_index = 0; source_index < source_ranges; ++source_index) {
        std::uint64_t from = source_starts[source_index];
        std::uint32_t left = source_sizes != nullptr ? source_sizes[source_index] : 1;
        while (left != 0) {
            while (room == 0) {
                if (destination_index >= destination_ranges) {
                    return;
                }
                to = destination_starts[destination_index];
                room = destination_sizes != nullptr ? destination_sizes[destination_index] : 1;
                ++destination_index;
            }
            const std::uint32_t now = left < room ? left : room;
            copy_descriptors(now, to, from, kind);
            to += now * step;
            from += now * step;
            room -= now;
            left -= now;
        }
    }
}

std::uint32_t WINAPI increment_size(This, std::uint32_t kind)
{
    tally(Kind::device, 15);
    return increment_of(kind);
}

void WINAPI heap_describe(This self, HeapDescription* out)
{
    if (out != nullptr) {
        *out = reinterpret_cast<Heap*>(self)->description;
    }
}

// La misma dirección para el procesador y para la tarjeta.
std::uint64_t WINAPI heap_start(This self)
{
    return reinterpret_cast<Heap*>(self)->start;
}

const Table& heap_table()
{
    static const Table built = [] {
        Table made = missing_table<Kind::descriptor_heap>();
        fill_object_methods(made);
        made[0] = slot(&query_created<Kind::descriptor_heap>);
        made[2] = slot(&release_owned<Heap>);
        made[7] = slot(&parent_device);
        made[8] = slot(&heap_describe);
        made[9] = slot(&heap_start);
        made[10] = slot(&heap_start);
        return made;
    }();
    return built;
}

HRESULT WINAPI create_heap(This, const HeapDescription* description, const Guid* asked, This* out)
{
    tally(Kind::device, 14);
    if (description == nullptr) {
        return E_INVALIDARG;
    }
    const std::uint64_t step = increment_of(description->kind);
    if (step == 0) {
        return E_INVALIDARG;
    }
    const std::uint64_t size = step * (description->count == 0 ? 1 : description->count);
    // La descripción ampliada y la simple comparten sitio: se reconoce la ampliada
    // porque el tamaño que trae coincide con el número de descriptores.
    Placement placement;
    std::memcpy(&placement, description + 1, sizeof(placement));
    const bool placed = placement.address != 0 && placement.size == size;
    Heap* heap = new Heap;
    heap->object.table = heap_table().data();
    heap->description = *description;
    if (placed) {
        heap->start = placement.address;
    } else {
        heap->memory = _aligned_malloc(static_cast<std::size_t>(size), 64);
        if (heap->memory == nullptr) {
            delete heap;
            return E_OUTOFMEMORY;
        }
        std::memset(heap->memory, 0, static_cast<std::size_t>(size));
        heap->start = reinterpret_cast<std::uint64_t>(heap->memory);
    }
    {
        const std::lock_guard<std::mutex> lock(g_registry_mutex);
        g_heaps[heap->start] = host::HeapSpan{heap->start, size, description->kind, description->count};
    }
    return hand_out(Kind::descriptor_heap, heap, asked, out);
}

// Lee memoria del juego que puede no estar: falso si salta una excepción.
bool read_guarded(void* to, std::uint64_t from, std::size_t size)
{
    __try {
        std::memcpy(to, reinterpret_cast<const void*>(from), size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

} // namespace

bool depth_of(std::uint64_t handle, This& resource, std::uint32_t& view_format)
{
    TargetRecord record;
    if (handle == 0 || !read_guarded(&record, handle, sizeof(record)) || record.tag != depth_tag || record.resource == nullptr) {
        return false;
    }
    resource = record.resource;
    view_format = record.described != 0 ? record.description[0] : 0;
    return true;
}

bool target_ref(std::uint64_t handle, bool depth, host::TargetRef& out)
{
    TargetRecord record;
    if (handle == 0 || !read_guarded(&record, handle, sizeof(record)) || record.tag != (depth ? depth_tag : target_tag) ||
        record.resource == nullptr) {
        return false;
    }
    out.resource = record.resource;
    out.described = record.described;
    out.view_format = record.described != 0 ? record.description[0] : 0;
    std::memcpy(out.description, record.description, sizeof(out.description));
    return true;
}

bool read_view(std::uint64_t slot_address, ViewSlot& out)
{
    ViewRecord record;
    if (slot_address == 0 || !read_guarded(&record, slot_address, sizeof(record)) || record.tag != view_tag ||
        record.kind < view_kind::constants || record.kind > view_kind::placed_unordered) {
        return false;
    }
    out.kind = record.kind;
    out.subject = record.subject;
    out.extra = record.extra;
    out.serial = record.serial;
    return true;
}

bool read_sampler(std::uint64_t slot_address, std::uint64_t& serial, bool& console)
{
    SamplerRecord record;
    if (slot_address == 0 || !read_guarded(&record, slot_address, sizeof(record)) || record.tag != view_tag ||
        (record.kind != static_cast<std::uint32_t>(ViewKind::sampler) &&
            record.kind != static_cast<std::uint32_t>(ViewKind::console_sampler))) {
        return false;
    }
    serial = record.serial;
    console = record.kind == static_cast<std::uint32_t>(ViewKind::console_sampler);
    return true;
}

bool view_detail(std::uint64_t serial, ViewDetail& out)
{
    const std::lock_guard<std::mutex> lock(g_registry_mutex);
    const auto found = g_details.find(serial);
    if (found == g_details.end()) {
        return false;
    }
    out = found->second;
    return true;
}

bool heap_containing(std::uint64_t address, host::HeapSpan& out)
{
    const std::lock_guard<std::mutex> lock(g_registry_mutex);
    auto next = g_heaps.upper_bound(address);
    if (next == g_heaps.begin()) {
        return false;
    }
    --next;
    if (address >= next->second.start + next->second.bytes) {
        return false;
    }
    out = next->second;
    return true;
}

bool heap_span(This heap, host::HeapSpan& out)
{
    if (heap == nullptr || reinterpret_cast<const Object*>(heap)->table != heap_table().data()) {
        return false;
    }
    const Heap& found = *reinterpret_cast<const Heap*>(heap);
    out = host::HeapSpan{found.start, std::uint64_t{increment_of(found.description.kind)} *
                                           (found.description.count == 0 ? 1 : found.description.count),
        found.description.kind, found.description.count};
    return true;
}

bool target_of(std::uint64_t handle, This& resource, std::uint32_t& view_format)
{
    if (handle == 0) {
        return false;
    }
    TargetRecord record;
    std::memcpy(&record, reinterpret_cast<const void*>(handle), sizeof(record));
    if (record.tag != target_tag || record.resource == nullptr) {
        return false;
    }
    resource = record.resource;
    view_format = record.described != 0 ? record.description[0] : 0;
    return true;
}

void fill_descriptor_methods(Table& device)
{
    device[14] = slot(&create_heap);
    device[15] = slot(&increment_size);
    device[17] = slot(&create_constants_view);
    device[18] = slot(&create_shader_view);
    device[19] = slot(&create_unordered_view);
    device[20] = slot(&create_target_view);
    device[21] = slot(&create_depth_view);
    device[22] = slot(&create_sampler);
    device[23] = slot(&copy_ranges);
    device[24] = slot(&copy_simple);
    device[61] = slot(&create_sampler_x);
    device[70] = slot(&create_placed_shader_view);
    device[71] = slot(&create_placed_unordered_view);
}

std::vector<std::string> descriptor_summary()
{
    static const char* const names[static_cast<unsigned>(ViewKind::count)] = {
        "",
        "de constantes",
        "de lectura sobre un recurso",
        "de escritura sobre un recurso",
        "de lectura sobre memoria colocada por el juego",
        "de escritura sobre memoria colocada por el juego",
        "muestreadores",
        "muestreadores de consola",
    };
    std::vector<std::string> out;
    std::string views;
    for (unsigned kind = 1; kind < static_cast<unsigned>(ViewKind::count); ++kind) {
        const std::uint64_t count = g_views[kind].load(std::memory_order_relaxed);
        if (count != 0) {
            views += (views.empty() ? "" : ", ") + std::to_string(count) + " " + names[kind];
        }
    }
    if (!views.empty()) {
        out.push_back("vistas creadas: " + views);
    }
    const std::uint64_t targets = g_targets.load(std::memory_order_relaxed);
    if (targets != 0) {
        out.push_back("vistas de destino y de profundidad creadas: " + std::to_string(targets));
    }
    const std::uint64_t copied = g_copied.load(std::memory_order_relaxed);
    if (copied != 0) {
        out.push_back("descriptores copiados por método: " + std::to_string(copied));
    }
    return out;
}

} // namespace lt::graphics
