// El dispositivo gráfico que recibe el juego.
//
// Su tabla empieza como la interfaz de dispositivo de PC y sigue con los añadidos de la
// consola. La forma del objeto (cabecera y campos) es la que espera el código del juego
// que la lee directamente. Comprobado contra `crates/victory-gpu/src/device.rs` de la
// capa de referencia.
#include "device.h"

#include <cstring>

#include "descriptor.h"
#include "display.h"
#include "fence.h"
#include "frame.h"
#include "list.h"
#include "lt/graphics/graphics.h"
#include "queue.h"
#include "fidelityfx.h"
#include "xg.h"
#include "pipeline.h"
#include "root.h"
#include "resource.h"

namespace lt::graphics {

namespace {

// Interfaces de dispositivo: la primera y los niveles posteriores con que el juego lo pide.
constexpr Guid device_interfaces[] = {
    {0x189819f1, 0x1db6, 0x4b57, {0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7}}, // lt-guard: allow identificador público de interfaz
    {0x77acce80, 0x638e, 0x4e65, {0x88, 0x95, 0xc1, 0xf2, 0x33, 0x86, 0x86, 0x3e}}, // lt-guard: allow identificador público de interfaz
    {0x30baa41e, 0xb15b, 0x475c, {0xa0, 0xbb, 0x1a, 0xf5, 0xc5, 0xb6, 0x43, 0x28}}, // lt-guard: allow identificador público de interfaz
    {0x81dadc15, 0x2bad, 0x4392, {0x93, 0xc5, 0x10, 0x13, 0x45, 0xc4, 0xaa, 0x98}}, // lt-guard: allow identificador público de interfaz
    {0xe865df17, 0xa9ee, 0x46f9, {0xa4, 0x63, 0x30, 0x98, 0x31, 0x5a, 0xa2, 0xe5}}, // lt-guard: allow identificador público de interfaz
    {0x8b4f173b, 0x2fea, 0x4b80, {0x8f, 0x58, 0x43, 0x07, 0x19, 0x1a, 0xb9, 0x5d}}, // lt-guard: allow identificador público de interfaz
    {0xc70b221b, 0x40e4, 0x4a17, {0x89, 0xaf, 0x02, 0x5a, 0x07, 0x27, 0xa6, 0xdc}}, // lt-guard: allow identificador público de interfaz
    {0x5c014b53, 0x68a1, 0x4b9b, {0x8b, 0xd1, 0xdd, 0x60, 0x46, 0xb9, 0x35, 0x8b}}, // lt-guard: allow identificador público de interfaz
    {0x728f1fa2, 0xea11, 0x4a9f, {0x9b, 0x52, 0x9b, 0x42, 0xa4, 0x84, 0xd5, 0xc9}}, // lt-guard: allow identificador público de interfaz
    {0x5405c344, 0xd457, 0x444e, {0xb4, 0xdd, 0x23, 0x66, 0xe4, 0x5a, 0xee, 0x39}}, // lt-guard: allow identificador público de interfaz
};

// Versión de la interfaz contra la que se comprobaron estas formas.
constexpr std::uint32_t checked_version = 0x00020004;

struct Device {
    Object object;
    std::uint64_t null_constant_buffer = 0; // dirección de un búfer de constantes vacío: no hay
    // Byte 0 distinto de cero: lo que el juego haría por su cuenta, lo pide por la tabla.
    std::uint32_t out_of_line[16] = {1};
};
static_assert(sizeof(Device) == 0x58);
static_assert(offsetof(Device, out_of_line) == 0x18);

std::atomic<bool> g_newer{false};
std::atomic<std::uint32_t> g_version{0};

HRESULT WINAPI query_interface(This self, const Guid* asked, This* out)
{
    if (out == nullptr) {
        return E_POINTER;
    }
    if (is_device_interface(asked)) {
        return hand_over(self, out);
    }
    if (is_display_interface(asked)) {
        return hand_over(display_device(), out);
    }
    *out = nullptr;
    return report_interface(Kind::device, asked, reinterpret_cast<std::uint64_t>(_ReturnAddress()));
}

std::uint32_t WINAPI node_count(This)
{
    return 1;
}

// Lo que contesta el hardware de la consola a la consulta general de capacidades. La
// forma de la consola tiene un campo más que la de PC (el de índice 11).
constexpr std::uint32_t options[16] = {
    1,  // operaciones de doble precisión en sombreadores
    1,  // operaciones lógicas en la salida
    2,  // precisión mínima: 16 bits
    3,  // nivel de recursos por teselas
    3,  // nivel de enlace de recursos
    1,  // referencia de plantilla desde el sombreador de píxeles
    1,  // lecturas con tipo de más formatos
    1,  // vistas ordenadas por el rasterizador
    3,  // nivel de rasterizado conservador
    40, // bits de dirección por recurso
    0,  // patrón estándar de 64 KiB
    0,  // campo propio de la consola
    0,  // compartir entre nodos
    0,  // texturas por filas entre adaptadores
    1,  // índice de visor y de destino desde cualquier etapa
    2,  // nivel de montones de recursos
};

struct FeatureLevels {
    std::uint32_t count;
    const std::uint32_t* requested;
    std::uint32_t highest;
};

constexpr std::uint32_t highest_feature_level = 0xc200;
constexpr HRESULT unsupported = static_cast<HRESULT>(0x887A0004u);

HRESULT WINAPI check_feature_support(This, std::uint32_t feature, void* data, std::uint32_t size)
{
    tally(Kind::device, 13);
    enum : std::uint32_t { general = 0, architecture = 1, levels = 2, format = 3, multisample = 4 };
    std::size_t expected = 0;
    switch (feature) {
    case general:
        expected = sizeof(options);
        break;
    case architecture:
        expected = 16;
        break;
    case levels:
        expected = sizeof(FeatureLevels);
        break;
    case format:
        expected = 12;
        break;
    case multisample:
        expected = 16;
        break;
    default:
        return E_NOTIMPL;
    }
    if (data == nullptr || size != expected) {
        return E_INVALIDARG;
    }
    switch (feature) {
    case general:
        std::memcpy(data, options, sizeof(options));
        return S_OK;
    case architecture: {
        std::uint32_t* words = static_cast<std::uint32_t*>(data);
        if (words[0] != 0) {
            return E_INVALIDARG; // un solo nodo
        }
        // No dibuja por teselas; memoria única y coherente con las cachés.
        words[1] = 0;
        words[2] = 1;
        words[3] = 1;
        return S_OK;
    }
    case format: {
        // Todos los usos de todos los formatos, hasta que conteste la tarjeta de verdad.
        std::uint32_t* words = static_cast<std::uint32_t*>(data);
        words[1] = 0x7fffffff;
        words[2] = 0xffff;
        return S_OK;
    }
    case multisample: {
        std::uint32_t* words = static_cast<std::uint32_t*>(data);
        const std::uint32_t samples = words[1];
        words[3] = (samples == 1 || samples == 2 || samples == 4 || samples == 8) ? 1u : 0u;
        return S_OK;
    }
    default:
        break;
    }
    FeatureLevels* query = static_cast<FeatureLevels*>(data);
    if (query->requested == nullptr) {
        return E_INVALIDARG;
    }
    std::uint32_t best = 0;
    for (std::uint32_t index = 0; index < query->count; ++index) {
        const std::uint32_t level = query->requested[index];
        if (level <= highest_feature_level && level > best) {
            best = level;
        }
    }
    if (best == 0) {
        return unsupported;
    }
    query->highest = best;
    return S_OK;
}

// El dispositivo no se pierde nunca.
HRESULT WINAPI removed_reason(This)
{
    tally(Kind::device, 37);
    return S_OK;
}

// Qué es un tipo de montón estándar visto como montón a medida. Devuelve la estructura
// por un primer argumento oculto. La memoria es única y coherente, así que todo va al
// mismo almacén; los montones por defecto no son visibles para el procesador y los
// demás sí.
struct HeapProperties {
    std::uint32_t kind;
    std::uint32_t processor_pages;
    std::uint32_t pool;
    std::uint32_t creation_nodes;
    std::uint32_t visible_nodes;
};

HeapProperties* WINAPI custom_heap_properties(HeapProperties* out, This, std::uint32_t nodes, std::uint32_t kind)
{
    tally(Kind::device, 26);
    enum : std::uint32_t { custom = 4, not_available = 1, write_back = 3, first_pool = 1 };
    const std::uint32_t node_mask = nodes == 0 ? 1 : nodes;
    const std::uint32_t pages = kind == 1 ? not_available : (kind == 2 || kind == 3) ? write_back : 0;
    if (out != nullptr) {
        *out = HeapProperties{custom, pages, pages == 0 ? 0u : first_pool, node_mask, node_mask};
    }
    return out;
}

Table build_table()
{
    Table table = missing_table<Kind::device>();
    fill_object_methods(table);
    table[0] = slot(&query_interface);
    table[7] = slot(&node_count);
    table[8] = slot(&queue_create);
    table[9] = slot(&allocator_create);
    table[12] = slot(&list_create);
    table[13] = slot(&check_feature_support);
    table[26] = slot(&custom_heap_properties);
    table[36] = slot(&fence_create);
    table[37] = slot(&removed_reason);
    table[48] = slot(&queue_create_x);
    table[69] = heard<Kind::device, 69>(); // filtro de mensajes de depuración
    table[73] = slot(&list_create_x);
    table[78] = slot(&frame_set_interval);
    table[79] = slot(&frame_schedule);
    table[80] = slot(&frame_wait);
    table[81] = slot(&frame_statistics);
    fill_descriptor_methods(table);
    fill_pipeline_methods(table);
    fill_root_methods(table);
    fill_resource_methods(table);
    return table;
}

Device& the_device()
{
    static const Table table = build_table();
    static Device device{Object{table.data()}};
    return device;
}

// Creación: (adaptador, parámetros, interfaz, salida). Los parámetros empiezan por la
// versión de la interfaz; el resto son tamaños de estructuras de la consola.
HRESULT WINAPI create_device(const void*, const std::uint32_t* parameters, const Guid* asked, This* out)
{
    if (parameters == nullptr || asked == nullptr) {
        return E_INVALIDARG;
    }
    g_version.store(*parameters, std::memory_order_relaxed);
    if (!is_device_interface(asked)) {
        if (out != nullptr) {
            *out = nullptr;
        }
        return report_interface(Kind::device, asked, reinterpret_cast<std::uint64_t>(_ReturnAddress()));
    }
    if (out == nullptr) {
        return S_FALSE;
    }
    // Pedirlo por su nivel más nuevo es la señal de que listas y colas tienen la forma nueva.
    if (same(asked, device_interfaces[9])) {
        g_newer.store(true, std::memory_order_relaxed);
    }
    return hand_over(&the_device().object, out);
}

} // namespace

bool is_device_interface(const Guid* asked)
{
    return is_unknown(asked) || one_of(asked, device_interfaces);
}

This device()
{
    return &the_device().object;
}

HRESULT WINAPI parent_device(This, const Guid* asked, This* out)
{
    if (out == nullptr) {
        return E_POINTER;
    }
    if (is_device_interface(asked)) {
        return hand_over(device(), out);
    }
    *out = nullptr;
    return report_interface(Kind::device, asked, reinterpret_cast<std::uint64_t>(_ReturnAddress()));
}

bool newer_layouts()
{
    return g_newer.load(std::memory_order_relaxed);
}

std::uint32_t interface_version()
{
    return g_version.load(std::memory_order_relaxed);
}

bool interface_version_checked()
{
    const std::uint32_t version = interface_version();
    return version == 0 || version == checked_version;
}

std::vector<loader::OwnExport> graphics_exports()
{
    std::vector<loader::OwnExport> exports = root_exports();
    for (loader::OwnExport& own : xg_exports()) {
        exports.push_back(std::move(own));
    }
    for (loader::OwnExport& own : fidelityfx_exports()) {
        exports.push_back(std::move(own));
    }
    exports.push_back(
        loader::OwnExport{"d3d12_xs.dll", "D3D12XboxCreateDevice", reinterpret_cast<void*>(&create_device)});
    return exports;
}

} // namespace lt::graphics
