// La pantalla tal como la ve el juego: dispositivo de pantalla, adaptador, fábrica y
// salida de vídeo. El juego los recorre para saber a qué televisor está conectado.
//
// Son cuatro objetos fijos. Orden de las tablas y formas, de
// `crates/victory-gpu/src/dxgi.rs` de la capa de referencia.
#include "display.h"

#include <cstring>

#include "device.h"

namespace lt::graphics {

namespace {

// Interfaces públicas de cada objeto, la base primero.
constexpr Guid display_device_interfaces[] = {
    {0x54ec77fa, 0x1377, 0x44e6, {0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c}}, // lt-guard: allow identificador público de interfaz
    {0x77db970f, 0x6276, 0x48ba, {0xba, 0x28, 0x07, 0x01, 0x43, 0xb4, 0x39, 0x2c}}, // lt-guard: allow identificador público de interfaz
    {0x05008617, 0xfbfd, 0x4051, {0xa7, 0x90, 0x14, 0x48, 0x84, 0xb4, 0xf6, 0xa9}}, // lt-guard: allow identificador público de interfaz
};
constexpr Guid adapter_interfaces[] = {
    {0x2411e7e1, 0x12ac, 0x4ccf, {0xbd, 0x14, 0x97, 0x98, 0xe8, 0x53, 0x4d, 0xc0}}, // lt-guard: allow identificador público de interfaz
    {0x29038f61, 0x3839, 0x4626, {0x91, 0xfd, 0x08, 0x68, 0x79, 0x01, 0x1a, 0x05}}, // lt-guard: allow identificador público de interfaz
    {0x0aa1ae0a, 0xfa0e, 0x4b84, {0x86, 0x44, 0xe0, 0x5f, 0xf8, 0xe5, 0xac, 0xb5}}, // lt-guard: allow identificador público de interfaz
};
constexpr Guid factory_interfaces[] = {
    {0x7b7166ec, 0x21c7, 0x44ae, {0xb2, 0x1a, 0xc9, 0xae, 0x32, 0x1a, 0xe3, 0x69}}, // lt-guard: allow identificador público de interfaz
    {0x770aae78, 0xf26f, 0x4dba, {0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87}}, // lt-guard: allow identificador público de interfaz
    {0x50c83a1c, 0xe072, 0x4c48, {0x87, 0xb0, 0x36, 0x30, 0xfa, 0x36, 0xa6, 0xd0}}, // lt-guard: allow identificador público de interfaz
};
constexpr Guid output_interfaces[] = {
    {0xae02eedb, 0xc735, 0x4690, {0x8d, 0x52, 0x5a, 0x8d, 0xc2, 0x02, 0x13, 0xaa}}, // lt-guard: allow identificador público de interfaz
};

constexpr HRESULT not_found = static_cast<HRESULT>(0x887A0002u);
constexpr HRESULT more_data = static_cast<HRESULT>(0x887A0003u);

std::atomic<std::uint32_t> g_width{1920};
std::atomic<std::uint32_t> g_height{1080};
std::atomic<std::uint64_t> g_card_memory{0};
std::atomic<std::uint64_t> g_shared_memory{7776ull << 20};

Object& adapter_object();
Object& factory_object();
Object& output_object();

template <Kind kind, std::size_t Count>
HRESULT answer(const Guid* asked, const Guid (&known)[Count], This found, This* out, std::uint64_t caller)
{
    if (out == nullptr) {
        return E_POINTER;
    }
    if (is_unknown(asked) || one_of(asked, known)) {
        return hand_over(found, out);
    }
    *out = nullptr;
    return report_interface(kind, asked, caller);
}

#define LT_CALLER reinterpret_cast<std::uint64_t>(_ReturnAddress())

// El dispositivo de pantalla también contesta por el dispositivo gráfico.
HRESULT WINAPI device_query(This self, const Guid* asked, This* out)
{
    if (out != nullptr && is_device_interface(asked) && !is_unknown(asked)) {
        return hand_over(device(), out);
    }
    return answer<Kind::display_device>(asked, display_device_interfaces, self, out, LT_CALLER);
}

HRESULT WINAPI device_parent(This, const Guid* asked, This* out)
{
    tally(Kind::display_device, 6);
    return answer<Kind::display_device>(asked, adapter_interfaces, &adapter_object(), out, LT_CALLER);
}

HRESULT WINAPI device_adapter(This, This* out)
{
    tally(Kind::display_device, 7);
    return hand_over(&adapter_object(), out);
}

HRESULT WINAPI adapter_query(This self, const Guid* asked, This* out)
{
    return answer<Kind::adapter>(asked, adapter_interfaces, self, out, LT_CALLER);
}

HRESULT WINAPI adapter_parent(This, const Guid* asked, This* out)
{
    tally(Kind::adapter, 6);
    return answer<Kind::adapter>(asked, factory_interfaces, &factory_object(), out, LT_CALLER);
}

HRESULT WINAPI adapter_outputs(This, std::uint32_t index, This* out)
{
    tally(Kind::adapter, 7);
    if (index != 0) {
        if (out != nullptr) {
            *out = nullptr;
        }
        return not_found;
    }
    return hand_over(&output_object(), out);
}

struct AdapterDescription {
    wchar_t name[128];
    std::uint32_t vendor;
    std::uint32_t device;
    std::uint32_t subsystem;
    std::uint32_t revision;
    std::uint64_t dedicated_video_memory;
    std::uint64_t dedicated_system_memory;
    std::uint64_t shared_system_memory;
    std::uint32_t luid[2];
};
static_assert(sizeof(AdapterDescription) == 0x130);

HRESULT WINAPI adapter_description(This, AdapterDescription* out)
{
    tally(Kind::adapter, 8);
    if (out == nullptr) {
        return E_INVALIDARG;
    }
    AdapterDescription description{};
    const wchar_t name[] = L"Lowtide VI";
    std::memcpy(description.name, name, sizeof(name));
    description.vendor = 0x1002; // el fabricante de la tarjeta de la consola
    description.dedicated_video_memory = g_card_memory.load(std::memory_order_relaxed);
    description.shared_system_memory = g_shared_memory.load(std::memory_order_relaxed);
    description.luid[0] = 1;
    *out = description;
    return S_OK;
}

HRESULT WINAPI factory_query(This self, const Guid* asked, This* out)
{
    return answer<Kind::factory>(asked, factory_interfaces, self, out, LT_CALLER);
}

HRESULT WINAPI factory_adapters(This, std::uint32_t index, This* out)
{
    tally(Kind::factory, 7);
    if (index != 0) {
        if (out != nullptr) {
            *out = nullptr;
        }
        return not_found;
    }
    return hand_over(&adapter_object(), out);
}

HRESULT WINAPI output_query(This self, const Guid* asked, This* out)
{
    return answer<Kind::output>(asked, output_interfaces, self, out, LT_CALLER);
}

HRESULT WINAPI output_parent(This, const Guid* asked, This* out)
{
    tally(Kind::output, 6);
    return answer<Kind::output>(asked, adapter_interfaces, &adapter_object(), out, LT_CALLER);
}

// Un modo de pantalla como lo da la consola.
struct Mode {
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t refresh[2];
    std::uint32_t format;
    std::uint32_t scanlines;
    std::uint32_t scaling;
    std::uint32_t flags;
};
static_assert(sizeof(Mode) == 32);

// La lista de modos: uno solo, a 60 Hz.
HRESULT WINAPI output_modes(This, std::uint32_t, std::uint32_t, std::uint32_t* count, Mode* out)
{
    tally(Kind::output, 21);
    if (count == nullptr) {
        return E_INVALIDARG;
    }
    if (out == nullptr) {
        *count = 1;
        return S_OK;
    }
    if (*count < 1) {
        return more_data;
    }
    *count = 1;
    *out = Mode{g_width.load(std::memory_order_relaxed), g_height.load(std::memory_order_relaxed), {60, 1}, 0, 1, 0, 0};
    return S_OK;
}

#undef LT_CALLER

template <Kind kind>
Table base_table()
{
    Table made = missing_table<kind>();
    made[1] = slot(&add_reference);
    made[2] = slot(&release_kept);
    return made;
}

Object& display_device_object()
{
    static const Table table = [] {
        Table made = base_table<Kind::display_device>();
        made[0] = slot(&device_query);
        made[6] = slot(&device_parent);
        made[7] = slot(&device_adapter);
        return made;
    }();
    static Object object{table.data()};
    return object;
}

Object& adapter_object()
{
    static const Table table = [] {
        Table made = base_table<Kind::adapter>();
        made[0] = slot(&adapter_query);
        made[6] = slot(&adapter_parent);
        made[7] = slot(&adapter_outputs);
        made[8] = slot(&adapter_description);
        return made;
    }();
    static Object object{table.data()};
    return object;
}

Object& factory_object()
{
    static const Table table = [] {
        Table made = base_table<Kind::factory>();
        made[0] = slot(&factory_query);
        made[7] = slot(&factory_adapters);
        made[12] = slot(&factory_adapters); // la misma lista, en su primera versión
        return made;
    }();
    static Object object{table.data()};
    return object;
}

Object& output_object()
{
    static const Table table = [] {
        Table made = base_table<Kind::output>();
        made[0] = slot(&output_query);
        made[6] = slot(&output_parent);
        made[21] = slot(&output_modes);
        return made;
    }();
    static Object object{table.data()};
    return object;
}

} // namespace

This display_device()
{
    return &display_device_object();
}

bool is_display_interface(const Guid* asked)
{
    return one_of(asked, display_device_interfaces);
}

void set_display(const DisplayOptions& options)
{
    g_width.store(options.width, std::memory_order_relaxed);
    g_height.store(options.height, std::memory_order_relaxed);
    g_card_memory.store(options.card_memory, std::memory_order_relaxed);
    g_shared_memory.store(options.shared_memory, std::memory_order_relaxed);
}

} // namespace lt::graphics
