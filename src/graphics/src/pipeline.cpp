// Operaciones de dibujo ya compiladas: el juego da sus sombreadores y recibe un objeto
// que luego pone en las listas.
//
// El objeto lleva, detrás de la cabecera, 32 bytes que el juego copia por su cuenta a la
// lista al usarlo: se quedan a cero. Este dispositivo solo escucha: no compila nada,
// cuenta lo que se le pide y cuántos sombreadores distintos pasan. Formas de
// `crates/victory-gpu/src/pipeline.rs` de la capa de referencia.
#include "pipeline.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>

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
};
static_assert(offsetof(Pipeline, packet) == 0x10);

std::mutex g_mutex;
// Cada sombreador distinto que da el juego, por el resumen de su contenido, y si la
// caché de traducciones lo tiene.
std::map<host::Digest, int> g_shaders; // con cuál de las huellas de la caché está, o -1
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
enum Stage : unsigned {
    stage_vertex,
    stage_pixel,
    stage_domain,
    stage_hull,
    stage_geometry,
    stage_compute,
    stage_amplification,
    stage_mesh,
    stage_count,
};
constexpr const char* stage_names[stage_count] = {"vértices", "píxeles", "dominio", "casco", "geometría", "cálculo",
    "amplificación", "mallas"};

struct Piece {
    std::size_t size = 0; // 0 = tipo de tamaño desconocido
    int stage = -1;
};

Piece piece(std::uint32_t kind)
{
    switch (kind) {
    case 1: return {24, stage_vertex};
    case 2: return {24, stage_pixel};
    case 3: return {24, stage_domain};
    case 4: return {24, stage_hull};
    case 5: return {24, stage_geometry};
    case 6: return {24, stage_compute};
    case 23: return {24, stage_amplification};
    case 24: return {24, stage_mesh};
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

void note_shader(const Bytecode& bytecode)
{
    if (bytecode.code == nullptr || bytecode.size == 0) {
        return;
    }
    {
        // Muchas operaciones comparten el mismo código en la misma dirección: se mira
        // cada dirección una sola vez.
        static std::set<std::pair<const std::uint8_t*, std::size_t>> seen;
        const std::lock_guard<std::mutex> lock(g_mutex);
        if (!seen.insert({bytecode.code, bytecode.size}).second) {
            return;
        }
    }
    const std::span<const std::uint8_t> code(bytecode.code, bytecode.size);
    const host::Digest name = host::ShaderStore::name(code);
    {
        const std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_shaders.emplace(name, -1).second) {
            return;
        }
    }
    g_shader_bytes.fetch_add(bytecode.size, std::memory_order_relaxed);
    const host::ShaderStore* store = host::store();
    const int which = store != nullptr ? store->has(code) : -1;
    if (which >= 0) {
        g_shaders_cached[std::min<unsigned>(static_cast<unsigned>(which), translations_counted - 1)].fetch_add(1,
            std::memory_order_relaxed);
        const std::lock_guard<std::mutex> lock(g_mutex);
        g_shaders[name] = which;
    }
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

HRESULT make(const Guid* asked, This* out)
{
    Pipeline* pipeline = new Pipeline;
    pipeline->object.table = table().data();
    return hand_out(Kind::pipeline, pipeline, asked, out);
}

HRESULT WINAPI create_graphics(This, const GraphicsHead* description, const Guid* asked, This* out)
{
    tally(Kind::device, 10);
    if (description == nullptr) {
        return E_INVALIDARG;
    }
    for (const Bytecode& stage : description->stages) {
        note_shader(stage);
    }
    g_graphics.fetch_add(1, std::memory_order_relaxed);
    return make(asked, out);
}

HRESULT create_compute_from(const ComputeHead* description, const Guid* asked, This* out)
{
    if (description == nullptr) {
        return E_INVALIDARG;
    }
    note_shader(description->stage);
    g_compute.fetch_add(1, std::memory_order_relaxed);
    return make(asked, out);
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
    // Recorrer las piezas: sombreadores por etapa y código distinto. Una pieza de tipo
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
            if (found.stage >= 0 && at + found.size <= description->size) {
                Bytecode code;
                std::memcpy(&code, description->stream + at + 8, sizeof(code));
                if (code.code != nullptr && code.size != 0) {
                    g_stage_pieces[found.stage].fetch_add(1, std::memory_order_relaxed);
                    note_shader(code);
                }
            }
            at += found.size;
        }
    }
    return make(asked, out);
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
