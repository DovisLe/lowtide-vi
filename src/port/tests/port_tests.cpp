// Pruebas del port sin el juego: memoria inventada, con una forma inventada.
//
// Cada volcado se ejecuta como en «comprobar»: una vez de verdad, contra una lista del
// dispositivo de lt_graphics (que apunta lo que recibe), y otra en seco sobre la copia
// del contexto de antes; las dos series tienen que coincidir, y los campos escritos
// también. Además se mira, a mano, que la serie sea la que corresponde al estado puesto.
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <windows.h>

#include "check.h"
#include "flush.h"
#include "layout.h"
#include "lt/graphics/capture.h"
#include "lt/graphics/graphics.h"
#include "table_fill.h"

using namespace lt::port;
namespace capture = lt::graphics::capture;

namespace {

// --- el dispositivo y una lista de verdad ---------------------------------------------

struct Guid {
    std::uint32_t a;
    std::uint16_t b;
    std::uint16_t c;
    std::uint8_t d[8];
};
constexpr Guid newest_device{0x5405c344, 0xd457, 0x444e, {0xb4, 0xdd, 0x23, 0x66, 0xe4, 0x5a, 0xee, 0x39}}; // lt-guard: allow identificador público de interfaz
constexpr Guid any_interface{0x11111111, 0x2222, 0x3333, {1, 2, 3, 4, 5, 6, 7, 8}};

template <typename Function>
Function method(void* object, unsigned position)
{
    void** table = *static_cast<void***>(object);
    return reinterpret_cast<Function>(table[position]);
}

std::uint8_t* create_list()
{
    using Create = HRESULT(WINAPI*)(const void*, const std::uint32_t*, const Guid*, void**);
    Create create = nullptr;
    for (const lt::loader::OwnExport& own : lt::graphics::graphics_exports()) {
        if (own.symbol == "D3D12XboxCreateDevice") {
            create = reinterpret_cast<Create>(own.function);
        }
    }
    LT_CHECK(create != nullptr);
    const std::uint32_t parameters[4] = {0x00020004, 0, 0, 0};
    void* device = nullptr;
    LT_CHECK_EQ(create(nullptr, parameters, &newest_device, &device), S_OK);
    using CreateAllocator = HRESULT(WINAPI*)(void*, std::uint32_t, const Guid*, void**);
    void* allocator = nullptr;
    LT_CHECK_EQ(method<CreateAllocator>(device, 9)(device, 0, &any_interface, &allocator), S_OK);
    struct {
        std::uint32_t kind, flags, nodes, barrier_batch;
    } description{0, 0, 1, 0};
    using CreateList = HRESULT(WINAPI*)(void*, const void*, void*, void*, const Guid*, void**);
    void* list = nullptr;
    LT_CHECK_EQ(method<CreateList>(device, 73)(device, &description, allocator, nullptr, &any_interface, &list), S_OK);
    return static_cast<std::uint8_t*>(list);
}

// --- una forma inventada ---------------------------------------------------------------

constexpr std::uint64_t bit(unsigned number)
{
    return 1ull << number;
}

const char* const context_fields[] = {"list", "draw_program", "compute_program", "blend", "blend_applied", "key_low",
    "given_pipeline", "applied_pipeline", "viewport", "viewport_applied", "scissor", "scissor_applied", "op142",
    "op142_applied", "stencil", "stencil_applied", "key_byte", "key_state", "key_state_applied", "depth_bounds",
    "depth_bounds_applied", "key_word", "key_bits", "topology", "topology_applied", "op126", "op126_applied",
    "key_formats", "key_formats_tail", "vertex_buffers", "vertex_count", "vertex_layout", "draw_mask",
    "compute_mask", "index_buffer", "color_targets", "depth_target", "color_count", "pipeline_wait",
    "track_active", "emitted_any", "pipeline", "compute_signature", "given_tables", "draw_tables",
    "compute_tables", "draw_read", "draw_write", "compute_read", "compute_write", "draw_constants",
    "compute_constants", "op75_applied", "slots_a", "slots_b", "slots_c", "slots_a_pending"};
const char* const narrow_fields[] = {"list", "mask", "pipeline", "signature", "given_tables", "tables", "constants"};
constexpr std::size_t context_size = 0x5000;
constexpr std::uint64_t spacing = 0x100;

Layout make_layout()
{
    Layout layout;
    std::uint64_t next = spacing;
    for (const char* name : context_fields) {
        layout[std::string("ctx.") + name] = next;
        next += spacing;
    }
    for (const char* name : narrow_fields) {
        layout[std::string("narrow.") + name] = next;
        next += spacing;
    }
    layout["ctx.list_block"] = 0x40;
    layout["narrow.list_block"] = 0x80;

    // Las posiciones de la tabla de la lista son las de la capa nueva de lt_graphics: así
    // las llamadas de verdad llegan a sus métodos que apuntan.
    const std::pair<const char*, std::uint64_t> slots[] = {{"topology", 20}, {"viewports", 21}, {"scissors", 22},
        {"blend", 23}, {"stencil", 24}, {"pipeline", 25}, {"compute_signature", 33}, {"draw_signature", 34},
        {"compute_table", 35}, {"draw_table", 36}, {"compute_constants", 39}, {"draw_constants", 40},
        {"compute_read", 43}, {"draw_read", 44}, {"compute_write", 45}, {"draw_write", 46}, {"index", 47},
        {"vertices", 48}, {"targets", 50}, {"depth_bounds", 70}, {"op75", 75}, {"op126", 126}, {"op142", 142},
        {"pipeline_copy", 0x100}};
    for (const auto& [name, value] : slots) {
        layout[std::string("list.") + name] = value;
    }

    layout["mask.table_change"] = bit(0) | bit(4);
    layout["mask.draw_reemit"] = bit(8);
    layout["mask.compute_reemit"] = bit(9);
    layout["mask.root_read"] = bit(10);
    layout["mask.root_write"] = bit(11);
    layout["mask.root_constants"] = bit(12);
    layout["mask.pipeline_key"] = bit(13);
    layout["mask.index"] = bit(14);
    layout["mask.vertices"] = bit(15);
    layout["mask.stencil"] = bit(16);
    layout["mask.op142"] = bit(17);
    layout["mask.blend"] = bit(18);
    layout["mask.targets"] = bit(19) | bit(20);
    layout["mask.targets_emit"] = bit(20);
    layout["mask.depth_bounds"] = bit(21) | bit(20);
    layout["mask.scissor"] = bit(22) | bit(23);
    layout["mask.viewport"] = bit(23);
    layout["mask.bindings"] = bit(8) | bit(10) | bit(11) | bit(12) | 0xff;
    layout["mask.after_signature"] = bit(8) | bit(10) | bit(11) | bit(12);
    layout["mask.after_signature_op142"] = bit(8) | bit(10) | bit(11) | bit(12) | bit(17);
    layout["mask.compute_reset"] = bit(30) - 1;
    layout["mask.compute_after_signature"] = bit(10) | bit(11) | bit(12);

    for (const char* program : {"draw_program", "compute_program"}) {
        const std::string prefix = program;
        layout[prefix + ".descriptions"] = 0x00;
        layout[prefix + ".roots"] = 0x20;
        layout[prefix + ".constants_root"] = 0x24;
        layout[prefix + ".constants_count"] = 0x25;
        layout[prefix + ".read_root"] = 0x26;
        layout[prefix + ".read_count"] = 0x27;
        layout[prefix + ".write_root"] = 0x28;
        layout[prefix + ".write_count"] = 0x29;
        layout[prefix + ".signature"] = 0x30;
    }
    layout["draw_program.shared"] = 0x38;
    layout["shared.flags"] = 0x4;
    layout["shared.op75"] = 0x2;
    layout["compute_program.pipeline"] = 0x40;
    layout["compute_program.flags"] = 0x48;
    layout["compute_program.skip_mask"] = 0x30;
    layout["compute_program.skip_value"] = 0x20;
    layout["table.count"] = 0x8;
    layout["table.no_root"] = 0xff;
    layout["pipeline.ready"] = 0x1d;
    layout["pipeline.record"] = 0x38;
    layout["pipeline.object"] = 0x8;
    layout["pipeline_object.signature"] = 0x80;
    layout["record.bytes"] = 0x10;
    layout["buffer.count"] = 0x8;
    layout["buffer.element"] = 0xc;
    layout["buffer.element_mask"] = 0xfff;
    layout["buffer.address"] = 0x38;
    layout["index.format_wide"] = 42;
    layout["index.format_narrow"] = 57;
    layout["index.wide_size"] = 4;
    layout["view.resource"] = 0x8;
    layout["view.handle"] = 0x20;
    layout["resource.track_id"] = 0x12;
    layout["depth_state.bounds"] = 0x44;
    layout["topology.fan"] = 6;
    layout["topology.quads"] = 19;
    layout["topology.emulated"] = 4;
    layout["key_class.point"] = 1;
    layout["key_class.line"] = 2;
    layout["key_class.special"] = 17;
    layout["key_class.triangle"] = 4;
    layout["key_class.patch"] = 32;
    layout["key_class.patch_first"] = 32;
    layout["op126.shift_a"] = 8;
    layout["op126.shift_b"] = 16;
    layout["op126.mask"] = 0xff;
    layout["op126.compare"] = 0xffffff;
    const std::pair<const char*, std::uint64_t> key[] = {{"program", 0}, {"low", 8}, {"word", 16}, {"state", 18},
        {"byte", 20}, {"bits", 21}, {"bits_mask", 0x7f}, {"topology_class", 22}, {"formats", 23},
        {"formats_tail", 31}};
    for (const auto& [name, value] : key) {
        layout[std::string("key.") + name] = value;
    }
    for (const char* name : {"track_count", "descriptor_delta", "depth_states", "depth_bounds_default",
             "table_fill_entry", "table_fill_entry_b", "table_alloc_b", "barriers", "barriers_b"}) {
        layout[std::string("image.") + name] = 0; // los punteros los pone la prueba
    }

    // El relleno de tablas.
    layout["table.count_a"] = 0xb;
    layout["table.count_b"] = 0xd;
    layout["table.count_c"] = 0xf;
    layout["table.entries"] = 0x18;
    layout["entry.slot_mask"] = 0x7ff;
    layout["entry.shape_shift"] = 12;
    layout["entry.shape_mask"] = 3;
    layout["entry.shape_flag"] = bit(15);
    layout["entry.position_shift"] = 16;
    layout["entry.position_mask"] = 0x3ff;
    layout["object_a.view"] = 0x18;
    layout["object_b.view"] = 0x18;
    layout["object_c.view"] = 0x38;
    layout["image.null_a"] = 0;
    layout["image.nulls_a"] = 5;
    layout["image.null_b"] = 0;
    layout["image.nulls_b"] = 5;
    layout["image.null_c"] = 0;
    layout["image.nulls_c"] = 1;
    layout["image.slot_resolve_a"] = 0;
    return layout;
}

// --- el mundo inventado ----------------------------------------------------------------

template <typename T>
void store(void* base, std::uint64_t offset, T value)
{
    std::memcpy(static_cast<std::uint8_t*>(base) + offset, &value, sizeof(T));
}

template <typename T>
T load(const void* base, std::uint64_t offset)
{
    T value;
    std::memcpy(&value, static_cast<const std::uint8_t*>(base) + offset, sizeof(T));
    return value;
}

std::uint64_t address(const void* pointer)
{
    return reinterpret_cast<std::uint64_t>(pointer);
}

constexpr std::uint64_t delta = 4096; // de dirección de procesador a la de la tarjeta

struct World {
    Layout layout;
    FlushLayout flush;
    std::vector<std::uint8_t> context = std::vector<std::uint8_t>(context_size);
    alignas(16) std::uint8_t draw_program[0x100] = {};
    alignas(16) std::uint8_t compute_program[0x100] = {};
    alignas(16) std::uint8_t shared[0x10] = {};
    alignas(16) std::uint8_t descriptions[4][0x40] = {};
    alignas(16) std::uint8_t wrapper[0x40] = {};       // operación dada a mano
    alignas(16) std::uint8_t record[0x40] = {};        // su registro
    alignas(16) std::uint8_t found[0x40] = {};         // lo que devuelve la búsqueda
    alignas(16) std::uint8_t found_record[0x40] = {};
    alignas(16) std::uint8_t found_object[0x100] = {};
    alignas(16) std::uint8_t compute_record[0x40] = {};
    alignas(16) std::uint8_t index_buffer[0x40] = {};
    alignas(16) std::uint8_t vertex_buffers[2][0x40] = {};
    alignas(16) std::uint8_t views[3][0x40] = {};      // dos de color, una de profundidad
    alignas(16) std::uint8_t resources[3][0x20] = {};
    alignas(16) std::uint8_t depth_state_on[0x50] = {};
    alignas(16) std::uint8_t depth_state_off[0x50] = {};
    std::uint64_t depth_states[2] = {};
    std::uint16_t track_count = 8;
    std::uint64_t descriptor_delta = delta;
    std::uint64_t depth_default = 0;
    std::uint8_t* list = nullptr;

    const DrawFields& d() const { return flush.draw; }
};

void build(World& world, std::uint8_t* list)
{
    world.layout = make_layout();
    std::string error;
    ImagePlaces places;
    LT_CHECK(read_flush_layout(world.layout, world.flush, places, error));
    LT_CHECK_EQ(error, std::string());
    world.flush.image.track_count = &world.track_count;
    world.flush.image.descriptor_delta = &world.descriptor_delta;
    world.flush.image.depth_states = world.depth_states;
    world.flush.image.depth_bounds_default = &world.depth_default;
    const float default_pair[2] = {0.0f, 1.0f};
    std::memcpy(&world.depth_default, default_pair, 8);
    world.list = list;

    std::uint8_t* c = world.context.data();
    const DrawFields& d = world.flush.draw;
    store(c, d.list, address(list));
    store(c, d.draw_program, address(world.draw_program));
    store(c, d.compute_program, address(world.compute_program));

    // Programa de dibujo: tablas en las raíces 3, 4, ninguna, 6; dos búferes de lectura
    // desde la raíz 7, uno de escritura en la 9 y tres constantes en la 10.
    std::uint8_t* p = world.draw_program;
    for (int index = 0; index < 4; ++index) {
        store(p, 8 * index, address(world.descriptions[index]));
        store<std::uint16_t>(world.descriptions[index], 0x8, static_cast<std::uint16_t>(index == 1 ? 0 : 2));
    }
    const std::uint8_t roots[4] = {3, 4, 0xff, 6};
    std::memcpy(p + 0x20, roots, 4);
    store<std::uint8_t>(p, 0x24, 10);
    store<std::uint8_t>(p, 0x25, 3);
    store<std::uint8_t>(p, 0x26, 7);
    store<std::uint8_t>(p, 0x27, 2);
    store<std::uint8_t>(p, 0x28, 9);
    store<std::uint8_t>(p, 0x29, 1);
    store<std::uint64_t>(p, 0x30, 7001); // firma raíz
    store(p, 0x38, address(world.shared));
    store<std::uint8_t>(world.shared, 0x4, 0x2); // bit de la orden 75 puesto

    store<std::uint64_t>(c, d.draw_read, 5001);
    store<std::uint64_t>(c, d.draw_read + 8, 5002);
    store<std::uint64_t>(c, d.draw_write, 5003);
    const std::uint32_t constants[3] = {11, 22, 33};
    std::memcpy(c + d.draw_constants, constants, sizeof(constants));

    // Tabla 1: emitida antes. Tabla 3: dada desde fuera.
    store<std::uint64_t>(c, d.draw_tables + 8, 9001);
    store<std::uint64_t>(c, d.given_tables + 24, 9003);

    // Programa de cálculo: tablas en las raíces 1 y 2, constantes dos en la 5.
    std::uint8_t* q = world.compute_program;
    store(q, 0, address(world.descriptions[0]));
    store(q, 8, address(world.descriptions[2]));
    const std::uint8_t compute_roots[4] = {1, 2, 0xff, 0xff};
    std::memcpy(q + 0x20, compute_roots, 4);
    store<std::uint8_t>(q, 0x24, 5);
    store<std::uint8_t>(q, 0x25, 2);
    store<std::uint64_t>(q, 0x30, 7002);
    store(q, 0x40, address(world.compute_record));
    for (int index = 0; index < 32; ++index) {
        world.compute_record[index] = static_cast<std::uint8_t>(index);
    }
    std::memcpy(c + d.compute_constants, constants, 8);

    // Operación dada a mano, ya compilada (bit alto del byte de estado).
    store(world.wrapper, 0x38, address(world.record));
    store<std::uint8_t>(world.wrapper, 0x1d, 0x80);
    for (int index = 0; index < 0x40; ++index) {
        world.record[index] = static_cast<std::uint8_t>(index * 3);
    }
    // Lo que devolvería la búsqueda.
    store(world.found, 0x38, address(world.found_record));
    store(world.found, 0x8, address(world.found_object));
    store<std::uint64_t>(world.found_object, 0x80, 7003);

    // Índices de 16 bits: 300 elementos. Vértices: dos búferes con paso y desplazamiento.
    store<std::uint32_t>(world.index_buffer, 0x8, 300);
    store<std::uint16_t>(world.index_buffer, 0xc, 2);
    store<std::uint64_t>(world.index_buffer, 0x38, 6000);
    store(c, d.index_buffer, address(world.index_buffer));
    for (int index = 0; index < 2; ++index) {
        store<std::uint32_t>(world.vertex_buffers[index], 0x8, 100);
        store<std::uint16_t>(world.vertex_buffers[index], 0xc, static_cast<std::uint16_t>(0xf000 | 16));
        store<std::uint64_t>(world.vertex_buffers[index], 0x38, 6100 + 1000 * index);
    }
    store<std::uint32_t>(c, d.vertex_count, 3);
    store(c, d.vertex_buffers, address(world.vertex_buffers[0]));
    store<std::uint64_t>(c, d.vertex_buffers + 8, 0); // hueco: se salta
    store(c, d.vertex_buffers + 16, address(world.vertex_buffers[1]));
    store<std::uint64_t>(c, d.vertex_layout, (32ull << 32) | 16);
    store<std::uint64_t>(c, d.vertex_layout + 16, 16);

    // Destinos: dos vistas de color pedidas pero la segunda vacía; profundidad con
    // recurso seguido.
    for (int index = 0; index < 3; ++index) {
        store(world.views[index], 0x8, address(world.resources[index]));
        store<std::uint64_t>(world.views[index], 0x20, 8000 + index);
        store<std::uint16_t>(world.resources[index], 0x12, static_cast<std::uint16_t>(index == 2 ? 3 : 0));
    }
    store<std::uint32_t>(c, d.color_count, 2);
    store(c, d.color_targets, address(world.views[0]));
    store(c, d.depth_target, address(world.views[2]));

    // Visor y recorte (el recorte se sale del visor por la derecha).
    const float viewport[6] = {10.0f, 20.0f, 100.0f, 50.0f, 0.0f, 1.0f};
    std::memcpy(c + d.viewport, viewport, sizeof(viewport));
    const std::int32_t scissor[4] = {5, 30, 200, 10};
    std::memcpy(c + d.scissor, scissor, sizeof(scissor));
    const float blend[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    std::memcpy(c + d.blend, blend, sizeof(blend));
    store<std::uint32_t>(c, d.stencil, 0x7f);
    store<std::uint64_t>(c, d.op142, 1234);
    store<std::uint64_t>(c, d.op142_applied, 99);
    store<std::uint8_t>(c, d.topology, 6); // abanico: se emula
    store<std::uint32_t>(c, d.op126, 0x030201);
    store<std::uint16_t>(c, d.key_state, 1);
    const float pair[2] = {0.125f, 0.875f};
    std::memcpy(c + d.depth_bounds, pair, sizeof(pair));
    store<std::uint32_t>(world.depth_state_on, 0x44, 1);
    world.depth_states[0] = address(world.depth_state_off);
    world.depth_states[1] = address(world.depth_state_on);
}

// El motor de mentira, para las llamadas «de verdad»: apunta en la serie del hilo lo
// mismo que apuntan los ganchos del juego.
class TestEngine final : public Engine {
public:
    explicit TestEngine(World& world) : world_(world) {}
    std::uint8_t* list(std::uint8_t*, bool) override { return world_.list; }
    std::uint64_t table(std::uint8_t*, const std::uint8_t* description, std::uint64_t, bool narrow) override
    {
        const std::uint64_t handle = 20000 + 100 * tables_++;
        if (!narrow) {
            capture::record(note_table_fill, 0, {address(description), handle - delta});
        }
        return handle;
    }
    void barriers(std::uint8_t*, bool) override { ++barriers_; }
    const std::uint8_t* pipeline(const std::uint8_t (&key)[key_bytes], bool wait, std::uint64_t) override
    {
        capture::record(note_pipeline_lookup, 0, {wait ? 1u : 0u}, key, key_bytes);
        std::memcpy(last_key, key, key_bytes);
        return world_.found;
    }
    void bindings(std::uint8_t*, std::uint64_t mask) override
    {
        capture::record(note_draw_bindings, 0, {mask});
        bindings_mask = mask;
    }

    int tables_ = 0;
    int barriers_ = 0;
    std::uint64_t bindings_mask = 0;
    std::uint8_t last_key[key_bytes] = {};

private:
    World& world_;
};

// Ejecuta un volcado como en «comprobar»: de verdad, apuntando lo que llega a la lista,
// y en seco sobre la copia de antes. Devuelve la serie de verdad y la diferencia.
template <typename Run>
std::string run_both(World& world, const Window* windows, std::size_t count, Run run, Sequence& real,
    TestEngine& engine)
{
    Context dry(world.context.data());
    LT_CHECK(dry.shadow(windows, count));
    const capture::Mark mark = capture::begin();
    {
        Context live(world.context.data());
        Out out(world.flush.slots, nullptr, 0);
        run(live, out, engine);
    }
    capture::take_level(mark, real);
    Sequence ours;
    DryEngine dry_engine(world.flush, dry, &ours, mark.depth);
    Out out(world.flush.slots, &ours, mark.depth);
    run(dry, out, dry_engine);
    capture::end();
    std::string text = compare_sequences(world.flush.slots, real, ours);
    std::uint64_t offset = 0;
    std::uint64_t theirs = 0;
    std::uint64_t mine = 0;
    if (text.empty() && dry.first_difference(offset, theirs, mine)) {
        text = "campo " + std::to_string(offset) + ": " + std::to_string(theirs) + " / " + std::to_string(mine);
    }
    if (text.empty() && dry.stray_writes() != 0) {
        text = "escrituras fuera de lo previsto";
    }
    return text;
}

std::uint64_t argument(const Sequence& sequence, std::size_t call, std::size_t index)
{
    return call < sequence.calls.size() ? sequence.calls[call].arguments[index] : ~0ull;
}

std::uint32_t slot_at(const Sequence& sequence, std::size_t call)
{
    return call < sequence.calls.size() ? sequence.calls[call].slot : ~0u;
}

// --- las pruebas -----------------------------------------------------------------------

void test_capture()
{
    LT_CHECK(!capture::active());
    capture::record(5, 0, {1}); // sin apuntar: no queda nada
    const capture::Mark outer = capture::begin();
    capture::record(5, 0, {1, 2}, "abcd", 4);
    const capture::Mark inner = capture::begin();
    capture::record(6, 0, {3});
    capture::end();
    capture::record(7, 0, {4}, "xy", 2, "z", 1);
    Sequence level;
    capture::take_level(outer, level);
    LT_CHECK_EQ(level.calls.size(), 2u);
    LT_CHECK_EQ(slot_at(level, 0), 5u);
    LT_CHECK_EQ(argument(level, 0, 1), 2u);
    LT_CHECK_EQ(std::string(reinterpret_cast<const char*>(level.data(level.calls[0])), 4), std::string("abcd"));
    LT_CHECK_EQ(std::string(reinterpret_cast<const char*>(level.data(level.calls[1])), 3), std::string("xyz"));
    LT_CHECK_EQ(inner.depth, outer.depth + 1);
    capture::end();
    LT_CHECK(!capture::active());
    LT_CHECK(capture::recorded().calls.empty());
}

void test_layout_errors()
{
    Layout layout = make_layout();
    layout.erase("ctx.viewport");
    FlushLayout flush;
    ImagePlaces places;
    std::string error;
    LT_CHECK(!read_flush_layout(layout, flush, places, error));
    LT_CHECK(lt_test::contains(error, "ctx.viewport"));
}

void test_table_fill()
{
    const Layout layout = make_layout();
    TableFill fill;
    TableFillPlaces places;
    std::string error;
    LT_CHECK(read_table_fill(layout, fill, places, error));
    // Descriptores vacíos: cinco formas para los grupos primero y segundo, uno para el tercero.
    static std::uint8_t null_descriptors[6][descriptor_bytes];
    static const std::uint8_t* null_table[6];
    for (int index = 0; index < 6; ++index) {
        std::memset(null_descriptors[index], 0xa0 + index, descriptor_bytes);
        null_table[index] = null_descriptors[index];
    }
    fill.groups[0].null = reinterpret_cast<const std::uint8_t*>(null_table);
    fill.groups[1].null = reinterpret_cast<const std::uint8_t*>(null_table);
    fill.groups[2].null = reinterpret_cast<const std::uint8_t*>(null_table + 5);
    static std::uint8_t resolved_object[0x40];
    static std::uint8_t resolved_descriptor[descriptor_bytes];
    std::memset(resolved_descriptor, 0x55, descriptor_bytes);
    store(resolved_object, 0x18, address(resolved_descriptor));
    fill.groups[0].resolve = [](std::uint8_t*, std::uint64_t, std::uint8_t*) -> std::uint8_t* { return resolved_object; };

    std::vector<std::uint8_t> context(context_size);
    std::uint8_t* block = context.data() + fill.list_block;
    const std::uint64_t slots_a = layout.at("ctx.slots_a");
    const std::uint64_t slots_c = layout.at("ctx.slots_c");
    const std::uint64_t pending_a = layout.at("ctx.slots_a_pending");
    // Ranura 1 del grupo primero: un objeto. Ranura 2: pendiente. Ranura 3: vacía, forma 2.
    // Grupo tercero, ranura 4: vacía.
    std::uint8_t object[0x40] = {};
    std::uint8_t descriptor[descriptor_bytes];
    std::memset(descriptor, 0x11, descriptor_bytes);
    store(object, 0x18, address(descriptor));
    store(context.data(), slots_a + 8, address(object));
    store<std::uint16_t>(context.data(), pending_a + 4, 1);
    (void)slots_c;

    std::uint8_t table[0x40] = {};
    table[0xb] = 3; // grupo primero
    table[0xf] = 1; // grupo tercero
    const std::uint32_t words[4] = {1u | (0u << 16), 2u | (1u << 16), 3u | (2u << 12) | (2u << 16), 4u | (3u << 16)};
    std::memcpy(table + 0x18, words, sizeof(words));

    std::uint8_t destination[4 * descriptor_bytes] = {};
    std::uint64_t entries = 0;
    LT_CHECK_EQ(compose(fill, block, table, destination, false, &entries), 1u); // la pendiente
    LT_CHECK_EQ(entries, 4u);
    LT_CHECK_EQ(destination[0], 0x11);
    LT_CHECK_EQ(destination[descriptor_bytes], 0); // no compuesta
    LT_CHECK_EQ(destination[2 * descriptor_bytes], 0xa2);
    LT_CHECK_EQ(destination[3 * descriptor_bytes], 0xa5);

    FillCounts counts;
    std::uint8_t engine[4 * descriptor_bytes];
    std::memcpy(engine, destination, sizeof(engine));
    compare_fill(fill, block, table, engine, counts);
    LT_CHECK_EQ(counts.same.load(), 3u);
    LT_CHECK_EQ(counts.still_pending.load(), 1u);
    engine[3 * descriptor_bytes] ^= 1;
    compare_fill(fill, block, table, engine, counts);
    LT_CHECK_EQ(counts.different.load(), 1u);
    LT_CHECK_EQ(counts.first_difference.load(), 2ull << 32 | 4);

    // Resolviendo: la pendiente se resuelve, se borra su marca y se guarda el objeto.
    LT_CHECK_EQ(compose(fill, block, table, destination, true, &entries), 0u);
    LT_CHECK_EQ(destination[descriptor_bytes], 0x55);
    LT_CHECK_EQ(load<std::uint16_t>(context.data(), pending_a + 4), 0);
    LT_CHECK_EQ(load<std::uint64_t>(context.data(), slots_a + 16), address(resolved_object));
}

void test_draw_bindings(std::uint8_t* list)
{
    World world;
    build(world, list);
    const DrawFields& d = world.d();
    Window windows[Context::max_windows];
    const std::size_t count = draw_bindings_writes(world.flush, windows);
    // Tabla 0 cambiada y sin dar (se compone); tabla 1 sin cambiar y emitida (se vuelve a
    // emitir por el bit); tabla 3 cambiada y dada.
    const std::uint64_t mask = bit(0) | bit(3 + 4) | bit(8) | bit(10) | bit(11) | bit(12);
    Sequence real;
    TestEngine engine(world);
    const std::string difference = run_both(
        world, windows, count,
        [&](Context& context, Out& out, Engine& with) { draw_bindings(world.flush, context, out, with, mask); }, real,
        engine);
    LT_CHECK_EQ(difference, std::string());
    LT_CHECK_EQ(real.calls.size(), 8u);
    LT_CHECK_EQ(slot_at(real, 0), static_cast<std::uint32_t>(note_table_fill));
    LT_CHECK_EQ(argument(real, 0, 0), address(world.descriptions[0]));
    LT_CHECK_EQ(slot_at(real, 1), 36u);
    LT_CHECK_EQ(argument(real, 1, 0), 3u);
    LT_CHECK_EQ(argument(real, 1, 1), 20000u);
    LT_CHECK_EQ(argument(real, 2, 0), 4u);
    LT_CHECK_EQ(argument(real, 2, 1), 9001u);
    LT_CHECK_EQ(argument(real, 3, 0), 6u);
    LT_CHECK_EQ(argument(real, 3, 1), 9003u);
    LT_CHECK_EQ(slot_at(real, 4), 44u);
    LT_CHECK_EQ(argument(real, 4, 0), 7u);
    LT_CHECK_EQ(argument(real, 5, 0), 8u);
    LT_CHECK_EQ(argument(real, 5, 1), 5002u);
    LT_CHECK_EQ(slot_at(real, 6), 46u);
    LT_CHECK_EQ(argument(real, 6, 0), 9u);
    LT_CHECK_EQ(slot_at(real, 7), 40u);
    LT_CHECK_EQ(argument(real, 7, 1), 3u);
    LT_CHECK_EQ(real.calls.size() > 7 ? real.calls[7].byte_count : 0u, 12u);
    LT_CHECK_EQ(load<std::uint64_t>(world.context.data(), d.draw_tables), 20000u);
    LT_CHECK_EQ(load<std::uint64_t>(world.context.data(), d.draw_tables + 24), 9003u);

    // Una tabla vacía que cambia sin estar dada no se compone ni se emite.
    Sequence second;
    TestEngine engine2(world);
    LT_CHECK_EQ(run_both(
                    world, windows, count,
                    [&](Context& context, Out& out, Engine& with) {
                        draw_bindings(world.flush, context, out, with, bit(1));
                    },
                    second, engine2),
        std::string());
    LT_CHECK_EQ(second.calls.size(), 0u);
}

void test_draw_state(std::uint8_t* list)
{
    World world;
    build(world, list);
    const DrawFields& d = world.d();
    std::uint8_t* c = world.context.data();
    Window windows[Context::max_windows];
    const std::size_t count = draw_state_writes(world.flush, windows);
    const Masks& m = world.flush.masks;

    // Primera vez: operación buscada por clave, todo el estado por volcar.
    store<std::uint8_t>(c, d.key_bits, 0xff);
    store<std::uint8_t>(c, d.key_byte, 0x5a);
    const std::uint64_t mask = m.pipeline_key | m.index | m.vertices | m.stencil | m.op142 | m.blend | m.targets |
        m.depth_bounds | m.scissor | m.viewport;
    Sequence real;
    TestEngine engine(world);
    LT_CHECK_EQ(run_both(
                    world, windows, count,
                    [&](Context& context, Out& out, Engine& with) { draw_state(world.flush, context, out, with, mask); },
                    real, engine),
        std::string());
    std::vector<std::uint32_t> order;
    for (const capture::Call& call : real.calls) {
        order.push_back(call.slot);
    }
    const std::vector<std::uint32_t> expected = {20, 126, note_pipeline_lookup, 25, 34, 75, 47, 48, 24, 142, 23, 50,
        70, 22, 21, note_draw_bindings};
    LT_CHECK(order == expected);
    LT_CHECK_EQ(argument(real, 0, 0), 4u);   // abanico emulado
    LT_CHECK_EQ(argument(real, 1, 0), 1u);   // orden 126: byte bajo
    LT_CHECK_EQ(load<std::uint32_t>(real.data(real.calls[1]), 0), 2u);
    LT_CHECK_EQ(load<std::uint32_t>(real.data(real.calls[1]), 4), 3u);
    LT_CHECK_EQ(argument(real, 3, 0), address(world.found_record));
    LT_CHECK_EQ(argument(real, 4, 0), 7003u);
    LT_CHECK_EQ(argument(real, 5, 0), 1u);
    // La clave: programa, bits recortados, clase de topología.
    LT_CHECK_EQ(load<std::uint64_t>(engine.last_key, 0), address(world.draw_program));
    LT_CHECK_EQ(engine.last_key[21], 0x7f);
    LT_CHECK_EQ(engine.last_key[20], 0x5a);
    LT_CHECK_EQ(engine.last_key[22], 4);
    // Índices de 16 bits, 600 bytes.
    LT_CHECK_EQ(load<std::uint64_t>(real.data(real.calls[6]), 0), 6000u);
    LT_CHECK_EQ(load<std::uint32_t>(real.data(real.calls[6]), 8), 600u);
    LT_CHECK_EQ(load<std::uint32_t>(real.data(real.calls[6]), 12), 57u);
    // Vértices: dos vistas (el hueco se salta), la primera desplazada.
    LT_CHECK_EQ(argument(real, 7, 1), 2u);
    LT_CHECK_EQ(load<std::uint64_t>(real.data(real.calls[7]), 0), 6132u);
    LT_CHECK_EQ(load<std::uint32_t>(real.data(real.calls[7]), 8), 1568u);
    LT_CHECK_EQ(load<std::uint64_t>(real.data(real.calls[7]), 16), 7100u);
    // Destinos: cuenta de dos, una sola asa escrita, profundidad.
    LT_CHECK_EQ(argument(real, 11, 0), 2u);
    LT_CHECK_EQ(argument(real, 11, 3), 1u);
    LT_CHECK_EQ(load<std::uint64_t>(real.data(real.calls[11]), 0), 8000u);
    LT_CHECK_EQ(load<std::uint64_t>(real.data(real.calls[11]), 16), 8002u);
    LT_CHECK_EQ(load<std::uint8_t>(c, d.emitted_any), 1); // el recurso de profundidad se sigue
    // Orden 70: el estado 1 usa el par del contexto.
    float minimum = 0;
    const std::uint32_t minimum_bits = static_cast<std::uint32_t>(argument(real, 12, 0));
    std::memcpy(&minimum, &minimum_bits, 4);
    LT_CHECK_EQ(minimum, 0.125f);
    // Recorte acotado al visor: x 10..110, y 20..70.
    const std::int32_t* rect = reinterpret_cast<const std::int32_t*>(real.data(real.calls[13]));
    LT_CHECK_EQ(rect[0], 10);
    LT_CHECK_EQ(rect[1], 30);
    LT_CHECK_EQ(rect[2], 110);
    LT_CHECK_EQ(rect[3], 40);
    LT_CHECK_EQ(engine.barriers_, 2);
    LT_CHECK_EQ(engine.bindings_mask & m.after_signature_op142, m.after_signature_op142);
    LT_CHECK_EQ(load<std::uint64_t>(c, d.op142_applied), 1234u);
    LT_CHECK_EQ(load<std::uint64_t>(c, d.applied_pipeline), address(world.found));
    LT_CHECK_EQ(load<std::uint64_t>(c, d.pipeline), address(world.found_record));

    // Segunda vez, nada cambiado salvo la operación dada a mano: solo operación, firma y
    // los enlaces; la topología y la orden 126 ya están aplicadas.
    store(c, d.given_pipeline, address(world.wrapper));
    store<std::uint8_t>(c, d.pipeline_wait, 1); // ya compilada: no espera
    store<std::uint64_t>(c, d.op142, ~0ull);
    Sequence again;
    TestEngine engine2(world);
    LT_CHECK_EQ(run_both(
                    world, windows, count,
                    [&](Context& context, Out& out, Engine& with) { draw_state(world.flush, context, out, with, 0); },
                    again, engine2),
        std::string());
    order.clear();
    for (const capture::Call& call : again.calls) {
        order.push_back(call.slot);
    }
    const std::vector<std::uint32_t> expected_again = {25, 34, note_draw_bindings};
    LT_CHECK(order == expected_again);
    LT_CHECK_EQ(argument(again, 0, 0), address(world.record));
    LT_CHECK_EQ(argument(again, 1, 0), 7001u); // la firma del programa, no la de la búsqueda
    LT_CHECK_EQ(engine2.bindings_mask, m.after_signature);
    LT_CHECK_EQ(std::memcmp(world.list + 0x100, world.record + 0x10, 32), 0); // copia en la lista

    // El seguimiento de estados activo con destinos por volcar se deja al motor.
    Context check(c);
    store<std::uint8_t>(c, d.track_active, 1);
    LT_CHECK(draw_state_needs_engine(world.flush, check, m.targets_emit));
    LT_CHECK(!draw_state_needs_engine(world.flush, check, m.viewport));
}

void test_compute(std::uint8_t* list)
{
    for (const bool narrow : {false, true}) {
        World world;
        build(world, list);
        const DrawFields& d = world.d();
        const NarrowFields& n = world.flush.narrow;
        std::uint8_t* c = world.context.data();
        store(c, n.list, address(list));
        const std::uint64_t mask_field = narrow ? n.mask : d.compute_mask;
        store<std::uint64_t>(c, mask_field, bit(0) | bit(12));
        store<std::uint64_t>(c, narrow ? n.given_tables + 8 : d.given_tables + 8, 9100);
        const std::uint32_t constants[2] = {44, 55};
        std::memcpy(c + (narrow ? n.constants : d.compute_constants), constants, sizeof(constants));
        Window windows[Context::max_windows];
        const std::size_t count = compute_writes(world.flush, narrow, windows);
        Sequence real;
        TestEngine engine(world);
        LT_CHECK_EQ(run_both(
                        world, windows, count,
                        [&](Context& context, Out& out, Engine& with) {
                            compute_state(world.flush, context, out, with, narrow);
                        },
                        real, engine),
            std::string());
        std::vector<std::uint32_t> order;
        for (const capture::Call& call : real.calls) {
            order.push_back(call.slot);
        }
        // Operación, firma, tabla 0 compuesta (con marca solo en el ancho), tabla 1 dada,
        // constantes (la firma nueva marca los argumentos por raíz).
        std::vector<std::uint32_t> expected = {25, 33};
        if (!narrow) {
            expected.push_back(note_table_fill);
        }
        expected.insert(expected.end(), {35, 35, 39});
        LT_CHECK(order == expected);
        LT_CHECK_EQ(load<std::uint64_t>(c, mask_field), 0u);
        LT_CHECK_EQ(load<std::uint64_t>(c, narrow ? n.signature : d.compute_signature), 7002u);
        if (!narrow) {
            LT_CHECK_EQ(load<std::uint64_t>(c, d.draw_mask), world.flush.masks.compute_reset);
        }
        LT_CHECK_EQ(load<std::uint32_t>(real.data(real.calls.back()), 4), 55u);
    }
}

void test_compare()
{
    World world;
    world.layout = make_layout();
    ImagePlaces places;
    std::string error;
    LT_CHECK(read_flush_layout(world.layout, world.flush, places, error));
    const ListSlots& slots = world.flush.slots;
    Sequence engine;
    Sequence ours;
    engine.add(36, 1, 0, {3, 100});
    ours.add(36, 1, 0, {3, 104});
    std::string text = compare_sequences(slots, engine, ours);
    LT_CHECK(lt_test::contains(text, "tabla de dibujo"));
    LT_CHECK(lt_test::contains(text, "argumento 2"));
    LT_CHECK(lt_test::contains(text, "0x64"));

    // Destinos: lo que el motor deja sin escribir en su pila no cuenta.
    engine.clear();
    ours.clear();
    const std::uint64_t engine_colors[3] = {8000, 0xdead, 8002};
    const std::uint64_t our_colors[3] = {8000, 0, 8002};
    engine.add(50, 1, 0, {2, 1, 0, 1}, engine_colors, 16, engine_colors + 2, 8);
    ours.add(50, 1, 0, {2, 1, 0, 1}, our_colors, 16, our_colors + 2, 8);
    LT_CHECK_EQ(compare_sequences(slots, engine, ours), std::string());

    engine.add(24, 1, 0, {1});
    text = compare_sequences(slots, engine, ours);
    LT_CHECK(lt_test::contains(text, "falta"));
}

} // namespace

int main()
{
    test_capture();
    test_layout_errors();
    test_table_fill();
    test_compare();
    std::uint8_t* list = create_list();
    if (list != nullptr) {
        test_draw_bindings(list);
        test_draw_state(list);
        test_compute(list);
    }
    return lt_test::finish("lt_port_tests");
}
