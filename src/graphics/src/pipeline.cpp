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
#include <array>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <map>
#include <sstream>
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

// Un sombreador por su contenido: ya conocido o recién apuntado, con dónde está su
// traducción.
const host::ShaderSource* intern(std::span<const std::uint8_t> code)
{
    const host::Digest name = host::ShaderStore::name(code);
    {
        const std::lock_guard<std::mutex> lock(g_mutex);
        const auto found = g_shaders.find(name);
        if (found != g_shaders.end()) {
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
        g_shader_bytes.fetch_add(code.size(), std::memory_order_relaxed);
        if (placed->second.translation >= 0) {
            g_shaders_cached[std::min<unsigned>(static_cast<unsigned>(placed->second.translation), translations_counted - 1)]
                .fetch_add(1, std::memory_order_relaxed);
        }
    }
    return &placed->second.source;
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
    const host::ShaderSource* const source = intern(std::span<const std::uint8_t>(bytecode.code, bytecode.size));
    const std::lock_guard<std::mutex> lock(g_mutex);
    seen[where] = source;
    return source;
}

// --- operaciones precompiladas ---
//
// Dos métodos del dispositivo no reciben sombreadores sino programas ya compilados para
// la tarjeta de la consola. Los primeros 24 bytes de cada programa lo nombran, y cada
// programa está también dentro de un sombreador de los que el juego trae. La capa de
// referencia deja escrito, en la carpeta `precompiled` de su caché, un índice de esos 24
// bytes al sombreador (`<24 bytes> <etapa> <nombre>` por línea) y cada sombreador una
// vez (`<nombre>.cdxil`). Con eso la operación se crea como cualquier otra, de sus
// sombreadores traducidos. Formas de `crates/victory-gpu/src/precompiled.rs` y de
// `create_precompiled_graphics` / `create_precompiled_compute` en `pipeline.rs`.
constexpr std::size_t head_bytes = 24;
using Head = std::array<std::uint8_t, head_bytes>;
struct Program {
    std::string stage;     // `Vs`, `Ps`, `Ms`, `Cs`...
    std::string container; // el nombre del sombreador que lo lleva
};

std::filesystem::path g_precompiled;
std::once_flag g_index_once;
std::map<Head, std::vector<Program>> g_index;
std::map<std::string, const host::ShaderSource*> g_containers; // por nombre; nulo si falta o está dañado
std::map<std::string, std::uint64_t> g_precompiled_refused;    // por motivo
std::atomic<std::uint64_t> g_precompiled_graphics{0};
std::atomic<std::uint64_t> g_precompiled_compute{0};
std::atomic<std::uint64_t> g_derived{0};
std::atomic<std::uint64_t> g_derived_ignored{0};

bool lower_hex(const std::string& text, std::size_t digits)
{
    return text.size() == digits &&
           std::all_of(text.begin(), text.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

void read_index()
{
    for (const char* const name : {"index.txt", "index-warm.txt"}) {
        std::ifstream file(g_precompiled / name);
        for (std::string line; std::getline(file, line);) {
            std::istringstream words(line);
            std::string head;
            Program program;
            if (!(words >> head >> program.stage >> program.container) || !lower_hex(head, 2 * head_bytes) ||
                !lower_hex(program.container, 64)) {
                continue;
            }
            Head key;
            for (std::size_t index = 0; index < head_bytes; ++index) {
                key[index] = static_cast<std::uint8_t>(std::stoul(head.substr(2 * index, 2), nullptr, 16));
            }
            // Algunas etapas comparten nombre de programa: se guardan todas, una por etapa.
            std::vector<Program>& entries = g_index[key];
            if (std::none_of(entries.begin(), entries.end(), [&](const Program& one) { return one.stage == program.stage; })) {
                entries.push_back(std::move(program));
            }
        }
    }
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

bool read_block(std::uint64_t address, std::uint64_t size, std::uint64_t most, std::vector<std::uint8_t>& out)
{
    if (address < 0x10000 || size == 0 || size > most) {
        return false;
    }
    out.resize(static_cast<std::size_t>(size));
    return read_guarded(out.data(), address, out.size());
}

// El programa cuyo código está en `address`: de las etapas que se piden si lo hay en
// alguna, y si no el primero que tenga.
const Program* program_at(std::uint64_t address, std::uint64_t size, std::initializer_list<const char*> stages)
{
    Head head;
    if (address < 0x10000 || size < head_bytes || !read_guarded(head.data(), address, head.size())) {
        return nullptr;
    }
    std::call_once(g_index_once, &read_index);
    const auto found = g_index.find(head);
    if (found == g_index.end() || found->second.empty()) {
        return nullptr;
    }
    for (const Program& program : found->second) {
        for (const char* const stage : stages) {
            if (program.stage == stage) {
                return &program;
            }
        }
    }
    return &found->second.front();
}

// El sombreador de nombre `name` de la carpeta de precompilados, apuntado como los que
// da el juego; nulo si falta o su contenido no es el que su nombre dice.
const host::ShaderSource* note_container(const std::string& name)
{
    {
        const std::lock_guard<std::mutex> lock(g_mutex);
        const auto found = g_containers.find(name);
        if (found != g_containers.end()) {
            return found->second;
        }
    }
    const host::ShaderSource* source = nullptr;
    std::ifstream file(g_precompiled / (name + ".cdxil"), std::ios::binary);
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    if (!bytes.empty() && host::hex(host::blake3(bytes)) == name) {
        source = intern(bytes);
    }
    const std::lock_guard<std::mutex> lock(g_mutex);
    g_containers[name] = source;
    return source;
}

HRESULT refuse(const char* why)
{
    g_refused.fetch_add(1, std::memory_order_relaxed);
    const std::lock_guard<std::mutex> lock(g_mutex);
    ++g_precompiled_refused[why];
    return E_NOTIMPL;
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

// Una operación de dibujo precompilada. La descripción son palabras de 64 bits: en 1 y 2
// el bloque de registros (dónde y cuánto), en 3 y 4 el de la disposición de vértices, y
// desde la 5 dos registros de (código, largo, mapa, largo): el programa de vértices o de
// mallas y el de píxeles. Si algo falta se rechaza y el juego sigue sin esa operación.
HRESULT WINAPI create_precompiled_graphics(This, const void* description, const Guid* asked, This* out)
{
    tally(Kind::device, 57);
    if (out != nullptr) {
        *out = nullptr;
    }
    // El juego rellena 33 palabras (siete registros de programa); otros llamadores
    // pueden dar solo las 13 primeras (dos registros). Los de más allá solo cuentan si
    // se dejan leer y tienen la forma de un registro entero.
    constexpr std::size_t short_words = 13;
    constexpr std::size_t long_words = 33;
    std::uint64_t w[long_words] = {};
    if (description == nullptr) {
        return refuse("su descripción no se deja leer");
    }
    std::size_t words = long_words;
    if (!read_guarded(w, reinterpret_cast<std::uint64_t>(description), sizeof(w))) {
        words = short_words;
        if (!read_guarded(w, reinterpret_cast<std::uint64_t>(description), short_words * sizeof(w[0]))) {
            return refuse("su descripción no se deja leer");
        }
    }
    for (std::size_t at = short_words; at + 4 <= words; at += 4) {
        const bool empty = w[at] == 0 && w[at + 1] == 0 && w[at + 2] == 0 && w[at + 3] == 0;
        std::uint32_t marker = 0;
        const bool whole = w[at] >= 0x10000 && w[at + 1] >= head_bytes && w[at + 1] <= (8u << 20) && w[at + 2] >= 0x10000 &&
                           w[at + 3] >= 4 && w[at + 3] <= (8u << 20) && read_guarded(&marker, w[at + 2], sizeof(marker));
        if (!empty && !whole) {
            words = short_words; // lo de detrás no es de esta descripción
            break;
        }
    }
    std::vector<std::uint8_t> registers;
    if (!read_block(w[1], w[2], 0x1000, registers)) {
        return refuse("su bloque de registros no se deja leer");
    }
    const host::ShaderSource* geometry = nullptr;
    const host::ShaderSource* pixel = nullptr;
    bool mesh = false;
    for (std::size_t at = 5; at + 4 <= words; at += 4) {
        if (w[at] == 0) {
            continue;
        }
        const Program* const program = program_at(w[at], w[at + 1], {"Vs", "Ms", "Ps"});
        if (program == nullptr) {
            return refuse("un programa suyo no está en el índice de precompilados");
        }
        const bool is_pixel = program->stage == "Ps";
        if (!is_pixel && program->stage != "Vs" && program->stage != "Ms") {
            return refuse("un programa suyo es de una etapa que no se espera");
        }
        const host::ShaderSource*& place = is_pixel ? pixel : geometry;
        if (place != nullptr) {
            return refuse("lleva dos programas de la misma etapa");
        }
        place = note_container(program->container);
        if (place == nullptr) {
            return refuse("el sombreador de un programa suyo falta en la carpeta de precompilados");
        }
        mesh = mesh || program->stage == "Ms";
    }
    if (geometry == nullptr) {
        return refuse("no lleva programa de vértices ni de mallas");
    }
    if (mesh && pixel == nullptr && words != long_words) {
        return refuse("es de mallas y su programa de píxeles no está en la descripción corta");
    }
    // En las de mallas de la descripción larga, el bloque de registros lleva delante 21
    // palabras más antes del estado común (se reconoce por tres registros fijos).
    if (mesh && words == long_words &&
        (registers.size() == 0x1e0 || registers.size() == 0x1e8 || registers.size() == 0x1f0)) {
        const auto reg = [&](std::size_t index) {
            std::uint32_t value = 0;
            std::memcpy(&value, registers.data() + index * 4, sizeof(value));
            return value;
        };
        if (reg(60) == 0x00080000 && (reg(61) & ~3u) == 0x00201a40 && reg(93) == 0x00100000) {
            registers.erase(registers.begin(), registers.begin() + 21 * 4);
        }
    }
    Pipeline* pipeline = fresh();
    pipeline->description.stages[mesh ? host::stage_mesh : host::stage_vertex] = geometry;
    pipeline->description.stages[host::stage_pixel] = pixel;
    pipeline->description.per_targets = true;
    pipeline->description.registers = std::move(registers);
    if (!mesh) {
        read_block(w[3], w[4], 0x4000, pipeline->description.layout);
    }
    g_precompiled_graphics.fetch_add(1, std::memory_order_relaxed);
    return hand_out(Kind::pipeline, pipeline, asked, out);
}

// Una operación hecha de otra con parte de su estado cambiado: (base, cuántos cambios,
// cambios). Cada cambio ocupa 0x14c bytes: una etiqueta y, a +4, la descripción de
// Direct3D 12 del estado que sustituye (0 profundidad y plantilla, 1 rasterizado,
// 2 mezcla). Las etiquetas que no se conocen dejan el estado como estaba.
HRESULT WINAPI create_derived(This, This base, std::uint32_t count, const std::uint8_t* changes, const Guid* asked, This* out)
{
    tally(Kind::device, 55);
    if (out != nullptr) {
        *out = nullptr;
    }
    constexpr std::size_t record_bytes = 0x14c;
    const void* base_table = nullptr;
    if (base == nullptr || count > 8 || (count != 0 && changes == nullptr) ||
        !read_guarded(&base_table, reinterpret_cast<std::uint64_t>(base), sizeof(base_table)) ||
        base_table != table().data()) {
        return refuse("derivada de algo que no es una operación");
    }
    const Pipeline* const from = reinterpret_cast<const Pipeline*>(base);
    if (!from->description.per_targets && !from->description.has_state) {
        return refuse("derivada de una operación sin estado de dibujo");
    }
    std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>> read;
    for (std::uint32_t index = 0; index < count; ++index) {
        std::vector<std::uint8_t> record(record_bytes);
        if (!read_guarded(record.data(), reinterpret_cast<std::uint64_t>(changes) + index * record_bytes, record_bytes)) {
            return refuse("derivada con un cambio que no se deja leer");
        }
        std::uint32_t tag = 0;
        std::memcpy(&tag, record.data(), sizeof(tag));
        if (tag > 2) {
            g_derived_ignored.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        const std::uint32_t kind = tag == 0   ? D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL
                                   : tag == 1 ? D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER
                                              : D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND;
        read.emplace_back(kind, std::move(record));
    }
    Pipeline* pipeline = fresh();
    pipeline->description = from->description;
    for (auto& [kind, record] : read) {
        if (pipeline->description.per_targets) {
            pipeline->description.overrides.emplace_back(kind, std::move(record));
        } else {
            pipeline->description.state.read(kind, record.data());
        }
    }
    g_derived.fetch_add(1, std::memory_order_relaxed);
    return hand_out(Kind::pipeline, pipeline, asked, out);
}

// Una de cálculo precompilada: el código, en las palabras 5 y 6 de la descripción.
HRESULT WINAPI create_precompiled_compute(This, const void* description, const Guid* asked, This* out)
{
    tally(Kind::device, 67);
    if (out != nullptr) {
        *out = nullptr;
    }
    std::uint64_t w[12];
    if (description == nullptr || !read_guarded(w, reinterpret_cast<std::uint64_t>(description), sizeof(w))) {
        return refuse("su descripción no se deja leer");
    }
    const Program* const program = program_at(w[5], w[6], {"Cs"});
    if (program == nullptr) {
        return refuse("un programa suyo no está en el índice de precompilados");
    }
    if (program->stage != "Cs") {
        return refuse("un programa suyo es de una etapa que no se espera");
    }
    const host::ShaderSource* const source = note_container(program->container);
    if (source == nullptr) {
        return refuse("el sombreador de un programa suyo falta en la carpeta de precompilados");
    }
    Pipeline* pipeline = fresh();
    pipeline->description.stages[host::stage_compute] = source;
    g_precompiled_compute.fetch_add(1, std::memory_order_relaxed);
    return hand_out(Kind::pipeline, pipeline, asked, out);
}

} // namespace

void fill_pipeline_methods(Table& device)
{
    device[10] = slot(&create_graphics);
    device[11] = slot(&create_compute);
    device[55] = slot(&create_derived);
    device[57] = slot(&create_precompiled_graphics);
    device[62] = slot(&create_compute_x);
    device[67] = slot(&create_precompiled_compute);
    device[86] = slot(&create_stream);
}

void use_precompiled(const std::filesystem::path& folder)
{
    g_precompiled = folder;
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
    if (value(g_precompiled_graphics) + value(g_precompiled_compute) + value(g_refused) != 0) {
        const std::lock_guard<std::mutex> lock(g_mutex);
        out.push_back("operaciones precompiladas: " + std::to_string(value(g_precompiled_graphics)) + " de dibujo y " +
                      std::to_string(value(g_precompiled_compute)) + " de cálculo aceptadas, " +
                      std::to_string(value(g_refused)) + " rechazadas; programas en el índice: " +
                      std::to_string(g_index.size()) + "; sombreadores leídos de la carpeta: " +
                      std::to_string(g_containers.size()));
        if (value(g_derived) != 0) {
            out.push_back("operaciones derivadas de otra con estado cambiado: " + std::to_string(value(g_derived)) +
                          "; cambios de una clase que no se conoce, dejados pasar: " +
                          std::to_string(value(g_derived_ignored)));
        }
        for (const auto& [why, count] : g_precompiled_refused) {
            out.push_back("operaciones precompiladas rechazadas, " + std::to_string(count) + ": " + why);
        }
    }
    return out;
}

} // namespace lt::graphics
