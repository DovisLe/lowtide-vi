// FidelityFX: la biblioteca con la que el juego amplía su imagen.
//
// El juego dibuja la escena a menos resolución y pide a FidelityFX (FSR, de AMD) que la
// amplíe. Lo hace con cinco funciones que reciben descripciones encadenadas, cada una
// con un tipo y la dirección de la siguiente. En la consola las atiende una biblioteca
// del propio juego, hecha para su tarjeta; aquí las atiende esta capa:
//
// - el juego crea su contexto y lo recibe;
// - sus consultas se contestan con las fórmulas públicas de FidelityFX (cuántas fases
//   de vibración de cámara, qué proporción da cada modo de calidad). La vibración se
//   contesta a cero: sin acumular fotogramas, vibrar la cámara solo haría temblar la
//   imagen;
// - cuando pide ampliar, la orden queda grabada en su lista y la tarjeta hace una
//   ampliación simple (lineal) de la imagen pequeña al destino.
//
// Es el sitio donde se decide con qué se amplía: cambiar la ampliación simple por un
// reescalador de verdad es sustituir lo que hace esa orden. El juego ya entrega todo lo
// que uno temporal necesita (color, profundidad, movimiento, vibración).
//
// Forma de las descripciones: la API pública de FidelityFX (MIT), tal como la lee la
// capa de referencia (Whiplash, `crates/victory-hle/src/modules/fidelityfx.rs`).
#include "fidelityfx.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>

#include "host/host.h"
#include "list.h"

namespace lt::graphics {

namespace {

constexpr std::uint32_t ok = 0;
constexpr std::uint32_t bad_parameter = 6;

// Tipos de descripción del reescalado.
constexpr std::uint64_t create_upscale = 0x10000; // lt-guard: allow tipo público de la API de FidelityFX
constexpr std::uint64_t dispatch_upscale = 0x10001; // lt-guard: allow tipo público de la API de FidelityFX
constexpr std::uint64_t query_ratio = 0x10002; // lt-guard: allow tipo público de la API de FidelityFX
constexpr std::uint64_t query_render_size = 0x10003; // lt-guard: allow tipo público de la API de FidelityFX
constexpr std::uint64_t query_phase_count = 0x10004; // lt-guard: allow tipo público de la API de FidelityFX
constexpr std::uint64_t query_jitter_offset = 0x10005; // lt-guard: allow tipo público de la API de FidelityFX
constexpr std::uint64_t query_memory = 0x10008; // lt-guard: allow tipo público de la API de FidelityFX

struct Header {
    std::uint64_t kind;
    Header* next;
};

struct CreateUpscale {
    Header header;
    std::uint32_t flags;
    std::uint32_t max_render[2];
    std::uint32_t max_output[2];
    std::uintptr_t message;
};
static_assert(sizeof(CreateUpscale) == 0x30);

// Un recurso: el objeto del juego, su descripción y el estado en que está.
struct Resource {
    This resource;
    std::uint32_t description[8];
    std::uint32_t state;
};
static_assert(sizeof(Resource) == 0x30);

// Una ampliación: la lista, color, profundidad, movimiento, exposición, máscaras y
// salida; vibración, escala del movimiento, tamaños y ajustes.
struct DispatchUpscale {
    Header header;
    This list;
    Resource resources[7];
    float jitter[2];
    float motion_scale[2];
    std::uint32_t render_size[2];
    std::uint32_t upscale_size[2];
    std::uint8_t enable_sharpening;
    float sharpness;
    float frame_time_delta;
    float pre_exposure;
    std::uint8_t reset;
    float camera_near;
    float camera_far;
    float camera_fov;
    float view_space_to_meters;
    std::uint32_t flags;
};
static_assert(sizeof(DispatchUpscale) == 0x1b0);
constexpr unsigned resource_colour = 0;
constexpr unsigned resource_output = 6;

struct QueryRatio {
    Header header;
    std::uint32_t quality;
    float* out;
};

struct QueryRenderSize {
    Header header;
    std::uint32_t display[2];
    std::uint32_t quality;
    std::uint32_t* out_width;
    std::uint32_t* out_height;
};

struct QueryPhaseCount {
    Header header;
    std::uint32_t render_width;
    std::uint32_t display_width;
    std::int32_t* out;
};

struct QueryJitterOffset {
    Header header;
    std::int32_t index;
    std::int32_t phase_count;
    float* out_x;
    float* out_y;
};

struct QueryMemory {
    Header header;
    std::uint64_t* out; // total y compartible
};

struct Context {
    std::uint32_t flags = 0;
    std::uint32_t max_render[2] = {};
    std::uint32_t max_output[2] = {};
};

std::mutex g_mutex;
std::map<std::uint64_t, std::uint64_t> g_queries;    // por tipo
std::map<std::uint64_t, std::uint64_t> g_dispatches; // por tipo
std::atomic<std::uint64_t> g_contexts{0};
std::atomic<std::uint64_t> g_configures{0};
std::atomic<std::uint64_t> g_upscales{0};
std::atomic<std::uint64_t> g_upscales_dropped{0};
Context g_last;
std::uint32_t g_last_render[2] = {};
std::uint32_t g_last_upscale[2] = {};

// Lo que divide cada modo de calidad: nativo, calidad, equilibrado, rendimiento y
// ultrarrendimiento.
float ratio_of(std::uint32_t quality)
{
    static const float ratios[] = {1.0f, 1.5f, 1.7f, 2.0f, 3.0f};
    return quality < 5 ? ratios[quality] : 1.0f;
}

std::uint32_t __cdecl create_context(void** context, Header* description, const void*)
{
    if (context == nullptr) {
        return bad_parameter;
    }
    Context* made = new Context;
    for (Header* at = description; at != nullptr; at = at->next) {
        if (at->kind == create_upscale) {
            const CreateUpscale& asked = *reinterpret_cast<const CreateUpscale*>(at);
            made->flags = asked.flags;
            std::memcpy(made->max_render, asked.max_render, sizeof(made->max_render));
            std::memcpy(made->max_output, asked.max_output, sizeof(made->max_output));
        }
    }
    {
        const std::lock_guard<std::mutex> lock(g_mutex);
        g_last = *made;
    }
    g_contexts.fetch_add(1, std::memory_order_relaxed);
    *context = made;
    return ok;
}

std::uint32_t __cdecl destroy_context(void** context, const void*)
{
    if (context == nullptr) {
        return bad_parameter;
    }
    delete static_cast<Context*>(*context);
    *context = nullptr;
    return ok;
}

std::uint32_t __cdecl configure(void**, Header*)
{
    g_configures.fetch_add(1, std::memory_order_relaxed);
    return ok;
}

std::uint32_t __cdecl query(void**, Header* description)
{
    if (description == nullptr) {
        return bad_parameter;
    }
    {
        const std::lock_guard<std::mutex> lock(g_mutex);
        ++g_queries[description->kind];
    }
    switch (description->kind) {
    case query_ratio: {
        const QueryRatio& asked = *reinterpret_cast<const QueryRatio*>(description);
        if (asked.out != nullptr) {
            *asked.out = ratio_of(asked.quality);
        }
        return ok;
    }
    case query_render_size: {
        const QueryRenderSize& asked = *reinterpret_cast<const QueryRenderSize*>(description);
        const float ratio = ratio_of(asked.quality);
        if (asked.out_width != nullptr) {
            *asked.out_width = static_cast<std::uint32_t>(static_cast<float>(asked.display[0]) / ratio);
        }
        if (asked.out_height != nullptr) {
            *asked.out_height = static_cast<std::uint32_t>(static_cast<float>(asked.display[1]) / ratio);
        }
        return ok;
    }
    case query_phase_count: {
        // Ocho fases a resolución completa, y más cuanto más se amplía: 8 * (salida /
        // dibujo) al cuadrado. Nunca cero: el juego divide por este número.
        const QueryPhaseCount& asked = *reinterpret_cast<const QueryPhaseCount*>(description);
        if (asked.out != nullptr) {
            const float scale = asked.render_width != 0
                                    ? static_cast<float>(asked.display_width) / static_cast<float>(asked.render_width)
                                    : 1.0f;
            const std::int32_t count = static_cast<std::int32_t>(8.0f * scale * scale);
            *asked.out = count < 1 ? 1 : count;
        }
        return ok;
    }
    case query_jitter_offset: {
        const QueryJitterOffset& asked = *reinterpret_cast<const QueryJitterOffset*>(description);
        if (asked.out_x != nullptr) {
            *asked.out_x = 0.0f;
        }
        if (asked.out_y != nullptr) {
            *asked.out_y = 0.0f;
        }
        return ok;
    }
    case query_memory: {
        const QueryMemory& asked = *reinterpret_cast<const QueryMemory*>(description);
        if (asked.out != nullptr) {
            asked.out[0] = 0;
            asked.out[1] = 0;
        }
        return ok;
    }
    default:
        return ok; // se cuenta arriba, por si alguna pide una respuesta que no damos
    }
}

std::uint32_t __cdecl dispatch(void**, Header* description)
{
    if (description == nullptr) {
        return bad_parameter;
    }
    {
        const std::lock_guard<std::mutex> lock(g_mutex);
        ++g_dispatches[description->kind];
    }
    if (description->kind != dispatch_upscale) {
        return ok; // máscaras auxiliares: sin ampliación de verdad no hacen falta
    }
    const DispatchUpscale& asked = *reinterpret_cast<const DispatchUpscale*>(description);
    {
        const std::lock_guard<std::mutex> lock(g_mutex);
        std::memcpy(g_last_render, asked.render_size, sizeof(g_last_render));
        std::memcpy(g_last_upscale, asked.upscale_size, sizeof(g_last_upscale));
    }
    const This colour = asked.resources[resource_colour].resource;
    const This output = asked.resources[resource_output].resource;
    if (!host::active() || colour == nullptr || output == nullptr || !list_known(asked.list)) {
        g_upscales_dropped.fetch_add(1, std::memory_order_relaxed);
        return ok;
    }
    host::Op op;
    op.kind = host::OpKind::upscale;
    op.resource = output;
    op.b = reinterpret_cast<std::uint64_t>(colour);
    const std::uint32_t sizes[4] = {asked.render_size[0], asked.render_size[1], asked.upscale_size[0], asked.upscale_size[1]};
    list_record(asked.list, op, sizes, sizeof(sizes));
    g_upscales.fetch_add(1, std::memory_order_relaxed);
    return ok;
}

} // namespace

std::vector<loader::OwnExport> fidelityfx_exports()
{
    const char* const library = "amd_fidelityfx_loader_xbox.dll";
    return {
        loader::OwnExport{library, "ffxCreateContext", reinterpret_cast<void*>(&create_context)},
        loader::OwnExport{library, "ffxDestroyContext", reinterpret_cast<void*>(&destroy_context)},
        loader::OwnExport{library, "ffxConfigure", reinterpret_cast<void*>(&configure)},
        loader::OwnExport{library, "ffxQuery", reinterpret_cast<void*>(&query)},
        loader::OwnExport{library, "ffxDispatch", reinterpret_cast<void*>(&dispatch)},
    };
}

std::vector<std::string> fidelityfx_summary()
{
    std::vector<std::string> out;
    const std::lock_guard<std::mutex> lock(g_mutex);
    const std::uint64_t contexts = g_contexts.load(std::memory_order_relaxed);
    if (contexts == 0 && g_queries.empty() && g_dispatches.empty()) {
        return out;
    }
    char text[320];
    std::snprintf(text, sizeof(text),
        "reescalado del juego (FidelityFX) atendido aquí: %llu contextos (el último, dibujo de hasta %u x %u a salida de hasta %u x "
        "%u, indicadores %#x), %llu ajustes",
        static_cast<unsigned long long>(contexts), g_last.max_render[0], g_last.max_render[1], g_last.max_output[0],
        g_last.max_output[1], g_last.flags, static_cast<unsigned long long>(g_configures.load(std::memory_order_relaxed)));
    out.emplace_back(text);
    std::string queries;
    for (const auto& [kind, count] : g_queries) {
        std::snprintf(text, sizeof(text), "%s%#llx: %llu", queries.empty() ? "" : ", ", static_cast<unsigned long long>(kind),
            static_cast<unsigned long long>(count));
        queries += text;
    }
    if (!queries.empty()) {
        out.push_back("reescalado, consultas por tipo: " + queries);
    }
    std::string dispatches;
    for (const auto& [kind, count] : g_dispatches) {
        std::snprintf(text, sizeof(text), "%s%#llx: %llu", dispatches.empty() ? "" : ", ", static_cast<unsigned long long>(kind),
            static_cast<unsigned long long>(count));
        dispatches += text;
    }
    if (!dispatches.empty()) {
        std::snprintf(text, sizeof(text),
            "; ampliaciones grabadas para la tarjeta: %llu, sin grabar: %llu; la última, de %u x %u a %u x %u",
            static_cast<unsigned long long>(g_upscales.load(std::memory_order_relaxed)),
            static_cast<unsigned long long>(g_upscales_dropped.load(std::memory_order_relaxed)), g_last_render[0],
            g_last_render[1], g_last_upscale[0], g_last_upscale[1]);
        out.push_back("reescalado, órdenes por tipo: " + dispatches + text);
    }
    return out;
}

} // namespace lt::graphics
