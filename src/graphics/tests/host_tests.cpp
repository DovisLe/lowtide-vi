// Prueba de la tarjeta debajo del dispositivo, con el adaptador por software de Windows:
// el camino entero como lo recorre el juego (crea una textura de destino y su vista,
// graba un borrado en una lista, envía la lista a una cola y presenta) y, al final, el
// color que quedó en la tarjeta.
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <windows.h>

#include "check.h"
#include "host/host.h"
#include "lt/graphics/graphics.h"

using namespace lt::graphics;

namespace {

struct Interface {
    std::uint32_t a;
    std::uint16_t b;
    std::uint16_t c;
    std::uint8_t d[8];
};

constexpr Interface newest_device{0x5405c344, 0xd457, 0x444e, {0xb4, 0xdd, 0x23, 0x66, 0xe4, 0x5a, 0xee, 0x39}}; // lt-guard: allow identificador público de interfaz
constexpr Interface any_interface{0x11111111, 0x2222, 0x3333, {1, 2, 3, 4, 5, 6, 7, 8}};

template <typename Function>
Function method(void* object, unsigned position)
{
    void** table = *static_cast<void***>(object);
    return reinterpret_cast<Function>(table[position]);
}

struct ResourceDescription {
    std::uint32_t dimension;
    std::uint64_t alignment;
    std::uint64_t width;
    std::uint32_t height;
    std::uint16_t depth_or_array_size;
    std::uint16_t mip_levels;
    std::uint32_t format;
    std::uint32_t sample_count;
    std::uint32_t sample_quality;
    std::uint32_t layout;
    std::uint32_t flags;
};

void* create_device()
{
    using Create = HRESULT(WINAPI*)(const void*, const std::uint32_t*, const Interface*, void**);
    Create create = nullptr;
    for (const lt::loader::OwnExport& own : graphics_exports()) {
        if (own.symbol == "D3D12XboxCreateDevice") {
            create = reinterpret_cast<Create>(own.function);
        }
    }
    const std::uint32_t parameters[4] = {0x00020004, 0, 0, 0};
    void* device = nullptr;
    LT_CHECK(create != nullptr && create(nullptr, parameters, &newest_device, &device) == S_OK);
    return device;
}

void test_clear_reaches_the_card(void* device)
{
    // Una textura de destino de 64 x 64 con memoria puesta por el dispositivo.
    const std::uint32_t heap_properties[5] = {1, 0, 0, 1, 1};
    const ResourceDescription description{3, 0, 64, 64, 1, 1, 28, 1, 0, 0, 1};
    using Committed = HRESULT(WINAPI*)(void*, const void*, std::uint32_t, const ResourceDescription*, std::uint32_t,
        const void*, const Interface*, void**);
    void* texture = nullptr;
    LT_CHECK_EQ(method<Committed>(device, 27)(device, heap_properties, 0, &description, 0, nullptr, &any_interface,
                    &texture),
        S_OK);

    // Su vista, en un montón de vistas de destino.
    struct {
        std::uint32_t kind, count, flags, nodes;
        std::uint64_t address, size;
    } heap_description{2, 4, 0, 1, 0, 0};
    using CreateHeap = HRESULT(WINAPI*)(void*, const void*, const Interface*, void**);
    void* heap = nullptr;
    LT_CHECK_EQ(method<CreateHeap>(device, 14)(device, &heap_description, &any_interface, &heap), S_OK);
    const std::uint64_t handle = method<std::uint64_t(WINAPI*)(void*)>(heap, 9)(heap);
    method<void(WINAPI*)(void*, void*, const std::uint32_t*, std::uint64_t)>(device, 20)(device, texture, nullptr,
        handle);

    // Una lista que borra el destino, y una cola a la que se envía.
    void* allocator = nullptr;
    LT_CHECK_EQ(method<HRESULT(WINAPI*)(void*, std::uint32_t, const Interface*, void**)>(device, 9)(device, 0,
                    &any_interface, &allocator),
        S_OK);
    const std::uint32_t list_description[4] = {0, 0, 1, 0};
    using CreateList = HRESULT(WINAPI*)(void*, const void*, void*, void*, const Interface*, void**);
    void* list = nullptr;
    LT_CHECK_EQ(method<CreateList>(device, 73)(device, list_description, allocator, nullptr, &any_interface, &list),
        S_OK);
    const std::uint32_t queue_description[4] = {0, 0, 0, 0};
    using CreateQueue = HRESULT(WINAPI*)(void*, const void*, const Interface*, void**);
    void* queue = nullptr;
    LT_CHECK_EQ(method<CreateQueue>(device, 48)(device, queue_description, &any_interface, &queue), S_OK);

    const float colour[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    using Clear = void(WINAPI*)(void*, std::uint64_t, const float*, std::uint32_t, const void*);
    method<Clear>(list, 52)(list, handle, colour, 0, nullptr);

    // Grabar no toca la tarjeta: hasta que la lista no se envía, la textura no tiene pareja.
    std::uint8_t pixel[4] = {};
    LT_CHECK(!host::read_pixel(static_cast<This>(texture), 10, 10, pixel));

    using Execute = void(WINAPI*)(void*, std::uint32_t, void* const*);
    method<Execute>(queue, 10)(queue, 1, &list);
    LT_CHECK(host::read_pixel(static_cast<This>(texture), 10, 10, pixel));
    LT_CHECK_EQ(static_cast<unsigned>(pixel[0]), 64u);
    LT_CHECK_EQ(static_cast<unsigned>(pixel[1]), 128u);
    LT_CHECK_EQ(static_cast<unsigned>(pixel[2]), 191u);
    LT_CHECK_EQ(static_cast<unsigned>(pixel[3]), 255u);

    // Tras reiniciar la lista, lo grabado ya no se repite: se borra con otro color y manda ese.
    LT_CHECK_EQ(method<HRESULT(WINAPI*)(void*, void*, void*)>(list, 10)(list, allocator, nullptr), S_OK);
    const float second[4] = {1.0f, 0.0f, 0.0f, 1.0f};
    method<Clear>(list, 52)(list, handle, second, 0, nullptr);
    method<Execute>(queue, 10)(queue, 1, &list);
    LT_CHECK(host::read_pixel(static_cast<This>(texture), 63, 63, pixel));
    LT_CHECK_EQ(static_cast<unsigned>(pixel[0]), 255u);
    LT_CHECK_EQ(static_cast<unsigned>(pixel[1]), 0u);

    // Presentar sin ventana no falla: se cuenta y ya.
    struct {
        std::uint64_t token;
        std::uint32_t count;
        void* const* resources;
    } plane{1, 1, &texture};
    using Present = HRESULT(WINAPI*)(void*, std::uint32_t, const void*, const void*);
    LT_CHECK_EQ(method<Present>(queue, 32)(queue, 1, &plane, nullptr), S_OK);
    bool counted = false;
    for (const std::string& line : summary()) {
        counted = counted || line.find("1 presentados por el juego") != std::string::npos;
    }
    LT_CHECK(counted);

    // Al soltar el juego la textura, su pareja en la tarjeta se va con ella.
    using Release = ULONG(WINAPI*)(void*);
    LT_CHECK_EQ(method<Release>(texture, 2)(texture), 0u);
    LT_CHECK(!host::read_pixel(static_cast<This>(texture), 0, 0, pixel));
    method<Release>(list, 2)(list);
    method<Release>(queue, 2)(queue);
    method<Release>(allocator, 2)(allocator);
    method<Release>(heap, 2)(heap);
}

} // namespace

int main()
{
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, nullptr, _IONBF, 0);
    HostOptions options;
    options.software = true;
    std::string error;
    if (!start_host(options, error)) {
        // Sin Direct3D 12 en la máquina no hay nada que probar aquí.
        std::printf("lt_graphics_host: SALTADA (%s)\n", error.c_str());
        return 0;
    }
    void* device = create_device();
    test_clear_reaches_the_card(device);
    stop_host();
    return lt_test::finish("lt_graphics_host");
}
