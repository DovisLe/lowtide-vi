// Operaciones de dibujo ya compiladas: el juego da sus sombreadores y recibe un objeto
// que luego pone en las listas.
//
// El objeto lleva, detrás de la cabecera, 32 bytes que el juego copia por su cuenta a la
// lista al usarlo: se quedan a cero. De cada operación se guarda lo que hace falta para
// crearla en la tarjeta cuando una lista la use: qué sombreadores lleva (por el resumen
// de su contenido y dónde está su traducción) y su estado de dibujo. Aquí no se compila
// nada. Formas de `crates/victory-gpu/src/pipeline.rs` de la capa de referencia.
#include "pipeline.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>

#include "host/host.h"
#include "host/pipelines.h"
#include "host/shaders.h"

namespace lt::graphics {

namespace {

struct Bytecode {
    const std::uint8_t* code;
    std::size_t size;
};

struct GraphicsHead {
    This root;
    Bytecode stages[5]; // vértices, píxeles, dominio, casco, geometría
};

struct ComputeHead {
    This root;
    Bytecode stage;
};

// Una operación descrita como una ristra de piezas: su tamaño y dónde está.
struct StreamDescription {
    std::size_t size;
    const std::uint8_t* stream;
};

struct Pipeline {
    Object object;
    std::uint32_t packet[8] = {};
    // Lo nuestro, detrás de la forma de la consola.
    host::PipelineDescription description;

    ~Pipeline() { host::forget_pipeline(&description); }
};
static_assert(offsetof(Pipeline, packet) == 0x10);

// Cada sombreador distinto que da el juego, por el resumen de su contenido, con dónde
// está su traducción (si la caché la tiene) y con cuál de las huellas.
struct Known {
    host::ShaderSource source;
    int translation = -1;
};

std::mutex g_mutex;
std::map<host::Digest, Known> g_shaders;
constexpr unsigned translations_counted = 4;
std::atomic<std::uint64_t> g_shaders_cached[translations_counted] = {};
std::atomic<std::uint64_t> g_shader_bytes{0};
std::atomic<std::uint64_t> g_graphics{0};
std::atomic<std::uint64_t> g_compute{0};
std::atomic<std::uint64_t> g_streams{0};
std::atomic<std::uint64_t> g_stream_bytes{0};
std::atomic<std::uint64_t> g_refused{0};

// Las piezas de una operación descrita por piezas: cada una empieza por su tipo (32 bits)
// y ocupa un tamaño fijo según el tipo, ya rellenado a 8 bytes. Las de sombreador llevan
// su código a +8. Tipos y tamaños, de `subobject` en la capa de referencia; la consola
// numera los sombreadores de amplificación y de mallas 23 y 24 (en PC, 24 y 25), y sus
// tipos propios del 25 en adelante no tienen tamaño conocido.
using host::stage_count;
constexpr const char* stage_names[stage_count] = {"vértices", "píxeles", "dominio", "casco", "geometría", "cálculo",
    "amplificación", "mallas"};

struct Piece {
    std::size_t size = 0; // 0 = tipo de tamaño desconocido
    int stage = -1;
};

Piece piece(std::uint32_t kind)
{
    switch (kind) {
    case 1: return {24, host::stage_vertex};
    case 2: return {24, host::stage_pixel};
    case 3: return {24, host::stage_domain};
    case 4: return {24, host::stage_hull};
    case 5: return {24, host::stage_geometry};
    case 6: return {24, host::stage_compute};
    case 23: return {24, host::stage_amplification};
    case 24: return {24, host::stage_mesh};
    case 0: return {16};
    case 12:
    case 19: return {24};
    case 7:
    case 15: return {40};
    case 8: return {336};
    case 10: return {48};
    case 11: return {56};
    case 17: return {16};
    case 21: return {64};
    case 22: return {32};
    case 9:
    case 13:
    case 14:
    case 16:
    case 18:
    case 20: return {8};
    default: return {};
    }
}

std::atomic<std::uint64_t> g_stage_pieces[stage_count] = {};
std::atomic<std::uint64_t> g_streams_cut{0};    // con una pieza de tipo desconocido
std::atomic<std::uint32_t> g_first_unknown{~0u}; // el primer tipo desconocido visto

// Una muestra barata del contenido: principio y final. Muchas operaciones comparten el
// mismo código en la misma dirección, y resumirlo entero cada vez no hace falta; la
// muestra descubre el caso raro de que el juego haya puesto otro código en el mismo sitio.
std::uint64_t sample_of(const Bytecode& bytecode)
{
    std::uint64_t hash = 14695981039346656037ull;
    const auto feed = [&](std::size_t from, std::size_t to) {
        for (std::size_t index = from; index < to; ++index) {
            hash = (hash ^ bytecode.code[index]) * 1099511628211ull;
        }
    };
    const std::size_t edge = std::min<std::size_t>(bytecode.size, 256);
    feed(0, edge);
    feed(bytecode.size - edge, bytecode.size);
    return hash;
}

// El sombreador que da el juego, ya conocido o recién apuntado; nulo si no da ninguno.
const host::ShaderSource* note_shader(const Bytecode& bytecode)
{
    if (bytecode.code == nullptr || bytecode.size == 0) {
        return nullptr;
    }
    using Seen = std::tuple<const std::uint8_t*, std::size_t, std::uint64_t>;
    static std::map<Seen, const host::ShaderSource*> seen;
    const Seen where{bytecode.code, bytecode.size, sample_of(bytecode)};
    {
        const std::lock_guard<std::mutex> lock(g_mutex);
        const auto found = seen.find(where);
        if (found != seen.end()) {
            return found->second;
        }
    }
    const std::span<const std::uint8_t> code(bytecode.code, bytecode.size);
    const host::Digest name = host::ShaderStore::name(code);
    {
        const std::lock_guard<std::mutex> lock(g_mutex);
        const auto found = g_shaders.find(name);
        if (found != g_shaders.end()) {
            seen[where] = &found->second.source;
            return &found->second.source;
        }
    }
    Known known;
    known.source.name = name;
    const host::ShaderStore* store = host::store();
    known.translation = store != nullptr ? store->has(code) : -1;
    if (known.translation >= 0) {
        known.source.entry = store->path_of(code, static_cast<std::size_t>(known.translation));
    }
    const std::lock_guard<std::mutex> lock(g_mutex);
    const auto [placed, fresh] = g_shaders.emplace(name, std::move(known));
    if (fresh) {
        g_shader_bytes.fetch_add(bytecode.size, std::memory_order_relaxed);
        if (placed->second.translation >= 0) {
            g_shaders_cached[std::min<unsigned>(static_cast<unsigned>(placed->second.translation), translations_counted - 1)]
                .fetch_add(1, std::memory_order_relaxed);
        }
    }
    seen[where] = &placed->second.source;
    return &placed->second.source;
}

const Table& table()
{
    static const Table built = [] {
        Table made = missing_table<Kind::pipeline>();
        fill_object_methods(made);
        made[0] = slot(&query_created<Kind::pipeline>);
        made[2] = slot(&release_owned<Pipeline>);
        made[7] = slot(&parent_device);
        return made;
    }();
    return built;
}

Pipeline* fresh()
{
    Pipeline* pipeline = new Pipeline;
    pipeline->object.table = table().data();
    return pipeline;
}

HRESULT WINAPI create_graphics(This, const GraphicsHead* description, const Guid* asked, This* out)
{
    tally(Kind::device, 10);
    if (description == nullptr) {
        return E_INVALIDARG;
    }
    // La descripción entera de PC, con su estado detrás de los sombreadores: el juego
    // no la usa (cero llamadas en el arranque), así que el estado no se lee todavía.
    Pipeline* pipeline = fresh();
    for (unsigned stage = 0; stage < 5; ++stage) {
        pipeline->description.stages[stage] = note_shader(description->stages[stage]);
    }
    g_graphics.fetch_add(1, std::memory_order_relaxed);
    return hand_out(Kind::pipeline, pipeline, asked, out);
}

HRESULT create_compute_from(const ComputeHead* description, const Guid* asked, This* out)
{
    if (description == nullptr) {
        return E_INVALIDARG;
    }
    Pipeline* pipeline = fresh();
    pipeline->description.stages[host::stage_compute] = note_shader(description->stage);
    g_compute.fetch_add(1, std::memory_order_relaxed);
    return hand_out(Kind::pipeline, pipeline, asked, out);
}

HRESULT WINAPI create_compute(This, const ComputeHead* description, const Guid* asked, This* out)
{
    tally(Kind::device, 11);
    return create_compute_from(description, asked, out);
}

// La de la consola: la descripción de cálculo y, detrás, extensiones que no se usan.
HRESULT WINAPI create_compute_x(This, const ComputeHead* description, std::uint32_t, const void*, const Guid* asked,
    This* out)
{
    tally(Kind::device, 62);
    return create_compute_from(description, asked, out);
}

HRESULT WINAPI create_stream(This, const StreamDescription* description, const Guid* asked, This* out)
{
    tally(Kind::device, 86);
    if (description == nullptr) {
        return E_INVALIDARG;
    }
    g_streams.fetch_add(1, std::memory_order_relaxed);
    g_stream_bytes.fetch_add(description->size, std::memory_order_relaxed);
    Pipeline* pipeline = fresh();
    pipeline->description.has_state = true;
    // Recorrer las piezas: los sombreadores, por etapa, y el estado. Una pieza de tipo
    // desconocido corta el recorrido (no se sabe dónde empieza la siguiente).
    if (description->stream != nullptr) {
        std::size_t at = 0;
        while (at + 8 <= description->size) {
            std::uint32_t kind = 0;
            std::memcpy(&kind, description->stream + at, sizeof(kind));
            const Piece found = piece(kind);
            if (found.size == 0) {
                g_streams_cut.fetch_add(1, std::memory_order_relaxed);
                std::uint32_t none = ~0u;
                g_first_unknown.compare_exchange_strong(none, kind);
                break;
            }
            if (at + found.size > description->size) {
                break;
            }
            if (found.stage >= 0) {
                Bytecode code;
                std::memcpy(&code, description->stream + at + 8, sizeof(code));
                if (code.code != nullptr && code.size != 0) {
                    g_stage_pieces[found.stage].fetch_add(1, std::memory_order_relaxed);
                    pipeline->description.stages[found.stage] = note_shader(code);
                }
            } else {
                pipeline->description.state.read(kind, description->stream + at);
            }
            at += found.size;
        }
    }
    return hand_out(Kind::pipeline, pipeline, asked, out);
}

// Dos métodos de creación cuya descripción no se conoce. La capa de referencia los
// rechaza y el juego sigue sin esa operación; aquí se hace lo mismo y se cuenta.
HRESULT WINAPI create_unknown(This, const void*, const Guid*, This* out)
{
    g_refused.fetch_add(1, std::memory_order_relaxed);
    if (out != nullptr) {
        *out = nullptr;
    }
    return E_NOTIMPL;
}

} // namespace

void fill_pipeline_methods(Table& device)
{
    device[10] = slot(&create_graphics);
    device[11] = slot(&create_compute);
    device[57] = slot(&create_unknown);
    device[62] = slot(&create_compute_x);
    device[67] = slot(&create_unknown);
    device[86] = slot(&create_stream);
}

const host::PipelineDescription* pipeline_description(This pipeline)
{
    if (pipeline == nullptr || reinterpret_cast<const Object*>(pipeline)->table != table().data()) {
        return nullptr;
    }
    return &reinterpret_cast<const Pipeline*>(pipeline)->description;
}

std::vector<std::string> pipeline_summary()
{
    std::vector<std::string> out;
    const auto value = [](const std::atomic<std::uint64_t>& counter) { return counter.load(std::memory_order_relaxed); };
    if (value(g_graphics) + value(g_compute) + value(g_streams) != 0) {
        out.push_back("operaciones de dibujo pedidas: " + std::to_string(value(g_graphics)) + " de dibujo, " +
                      std::to_string(value(g_compute)) + " de cálculo y " + std::to_string(value(g_streams)) +
                      " descritas por piezas (" + std::to_string(value(g_stream_bytes) >> 10) + " KiB)");
    }
    {
        const std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_shaders.empty()) {
            out.push_back("sombreadores distintos recibidos: " + std::to_string(g_shaders.size()) + " (" +
                          std::to_string(value(g_shader_bytes) >> 10) + " KiB)");
            if (host::store() != nullptr) {
                std::uint64_t cached = 0;
                std::string each;
                for (unsigned index = 0; index < translations_counted; ++index) {
                    cached += value(g_shaders_cached[index]);
                    if (index < host::store()->translations()) {
                        each += (each.empty() ? "" : ", ") + std::to_string(value(g_shaders_cached[index]));
                    }
                }
                out.push_back("sombreadores ya traducidos en la caché: " + std::to_string(cached) + " de " +
                              std::to_string(g_shaders.size()) + " (por huella, en su orden: " + each + ")");
            }
        }
    }
    std::string stages;
    for (unsigned stage = 0; stage < stage_count; ++stage) {
        if (value(g_stage_pieces[stage]) != 0) {
            stages += (stages.empty() ? "" : ", ") + std::string(stage_names[stage]) + " " +
                std::to_string(value(g_stage_pieces[stage]));
        }
    }
    if (!stages.empty()) {
        out.push_back("sombreadores en las descritas por piezas, por etapa: " + stages);
    }
    if (value(g_streams_cut) != 0) {
        out.push_back("descritas por piezas con un tipo de pieza sin tamaño conocido (recorrido cortado): " +
            std::to_string(value(g_streams_cut)) + ", el primero del tipo " +
            std::to_string(g_first_unknown.load(std::memory_order_relaxed)));
    }
    if (value(g_refused) != 0) {
        out.push_back("operaciones de dibujo de forma desconocida, rechazadas: " + std::to_string(value(g_refused)));
    }
    return out;
}

} // namespace lt::graphics
