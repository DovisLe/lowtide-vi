#include "lt/port/port.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>

#include <windows.h>

#include "flush.h"
#include "layout.h"
#include "lt/graphics/capture.h"
#include "lt/hook/hook_manager.h"
#include "table_fill.h"

namespace lt::port {

namespace capture = graphics::capture;

namespace {

// --- cuentas por función ---------------------------------------------------------------

struct Tally {
    const char* name = "";
    std::atomic<std::uint64_t> calls{0};
    std::atomic<std::uint64_t> same{0};
    std::atomic<std::uint64_t> different{0};
    std::atomic<std::uint64_t> unchecked{0}; // en comprobar: no se pudo comparar
    std::atomic<std::uint64_t> to_engine{0}; // en sustituir: se dejó al motor
    std::atomic<std::uint64_t> tracking{0};  // con el seguimiento de estados activo
    std::atomic<std::uint64_t> orders{0};    // órdenes a la lista comparadas
    std::atomic<std::uint64_t> notes{0};     // entradas en otras funciones del motor comparadas
    std::atomic<std::uint64_t> late{0};      // registros de operación compilados mientras tanto
    std::atomic<std::uint64_t> by_slot[256] = {}; // órdenes comparadas por posición de la lista
    std::atomic<std::uint64_t> by_note[8] = {};   // y entradas por marca
    std::mutex mutex;
    std::string first;
    bool installed = false;
};

void note_difference(Tally& tally, const std::string& text)
{
    tally.different.fetch_add(1, std::memory_order_relaxed);
    const std::lock_guard<std::mutex> lock(tally.mutex);
    if (tally.first.empty()) {
        tally.first = text;
    }
}

std::string hex(std::uint64_t value)
{
    char text[24];
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
    return text;
}

// --- lo instalado ----------------------------------------------------------------------

using FillRoutine = void (*)(std::uint8_t* block, const std::uint8_t* table, std::uint8_t* destination);
using FlushRoutine = void (*)(std::uint8_t* context, std::uint64_t mask, std::uint64_t, std::uint64_t);
using ComputeRoutine = void (*)(std::uint8_t* context);
using LookupRoutine = const std::uint8_t* (*)(const std::uint8_t* key, std::uint64_t wait, std::uint64_t,
    std::uint64_t);
using BlockRoutine = void (*)(std::uint8_t* block);
using AllocRoutine = void (*)(std::uint8_t* block, std::uint64_t* out, std::uint32_t count);
using EntryRoutine = void (*)(std::uint8_t* context, const std::uint8_t* description, std::uint64_t destination);

struct Installed {
    Mode mode = Mode::off;
    TableFill fill;
    FlushLayout flush;
    // Funciones del motor que nuestros volcados llaman de verdad.
    BlockRoutine list_get = nullptr;
    BlockRoutine list_get_b = nullptr;
    AllocRoutine table_alloc = nullptr;
    AllocRoutine table_alloc_b = nullptr;
    EntryRoutine table_fill_entry = nullptr;
    EntryRoutine table_fill_entry_b = nullptr;
    BlockRoutine barriers = nullptr;
    BlockRoutine barriers_b = nullptr;
    LookupRoutine lookup = nullptr;   // de verdad: la del motor (por su entrada)
    FlushRoutine bindings_entry = nullptr; // la entrada enganchada del volcado de enlaces
    // Las originales de lo enganchado.
    FillRoutine fill_original = nullptr;
    FlushRoutine bindings_original = nullptr;
    FlushRoutine state_original = nullptr;
    ComputeRoutine compute_original = nullptr;
    ComputeRoutine compute_b_original = nullptr;
    LookupRoutine lookup_original = nullptr;
    bool lookup_hooked = false;
};

Installed g;
FillCounts g_fill_counts;
Tally g_bindings;
Tally g_state;
Tally g_compute;
Tally g_compute_b;

// De verdad: llama a las funciones del motor.
class RealEngine final : public Engine {
public:
    std::uint8_t* list(std::uint8_t* context, bool narrow) override
    {
        const std::uint64_t field = narrow ? g.flush.narrow.list : g.flush.draw.list;
        std::uint8_t* list = nullptr;
        std::memcpy(&list, context + field, sizeof(list));
        if (list == nullptr) {
            (narrow ? g.list_get_b : g.list_get)(context + (narrow ? g.flush.narrow.list_block : g.flush.draw.list_block));
            std::memcpy(&list, context + field, sizeof(list));
        }
        return list;
    }
    std::uint64_t table(std::uint8_t* context, const std::uint8_t* description, std::uint64_t, bool narrow) override
    {
        std::uint16_t count = 0;
        std::memcpy(&count, description + g.flush.objects.table_count, sizeof(count));
        std::uint64_t destination = 0;
        if (narrow) {
            g.table_alloc_b(context + g.flush.narrow.list_block, &destination, count);
            g.table_fill_entry_b(context, description, destination);
        } else {
            g.table_alloc(context + g.flush.draw.list_block, &destination, count);
            g.table_fill_entry(context, description, destination);
        }
        return destination + *g.flush.image.descriptor_delta;
    }
    void barriers(std::uint8_t* context, bool narrow) override
    {
        if (narrow) {
            g.barriers_b(context + g.flush.narrow.list_block);
        } else {
            g.barriers(context + g.flush.draw.list_block);
        }
    }
    const std::uint8_t* pipeline(const std::uint8_t (&key)[key_bytes], bool wait, std::uint64_t) override
    {
        return g.lookup(key, wait ? 1 : 0, 0, 0);
    }
    void bindings(std::uint8_t* context, std::uint64_t mask) override { g.bindings_entry(context, mask, 0, 0); }
};

// Comprobar: el motor primero, apuntando lo que manda a la lista; después la nuestra en
// seco, sobre el contexto tal como estaba; y se compara.
template <typename Original, typename Ours>
void verify(Tally& tally, std::uint8_t* live, const Window* windows, std::size_t count, Original original, Ours ours)
{
    Context context(live);
    if (!context.shadow(windows, count)) {
        original();
        tally.unchecked.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const capture::Mark mark = capture::begin();
    original();
    Sequence engine;
    capture::take_level(mark, engine);
    Sequence mine;
    DryEngine dry(g.flush, context, &mine, mark.depth);
    dry.lookup_hooked = g.lookup_hooked;
    Out out(g.flush.slots, &mine, mark.depth);
    ours(context, out, dry);
    capture::end();
    if (dry.late_records != 0) {
        tally.late.fetch_add(dry.late_records, std::memory_order_relaxed);
    }

    for (const capture::Call& call : engine.calls) {
        (call.slot >= capture::note_base ? tally.notes : tally.orders).fetch_add(1, std::memory_order_relaxed);
        if (call.slot < 256) {
            tally.by_slot[call.slot].fetch_add(1, std::memory_order_relaxed);
        } else if (call.slot - capture::note_base < 8) {
            tally.by_note[call.slot - capture::note_base].fetch_add(1, std::memory_order_relaxed);
        }
    }
    std::string text = compare_sequences(g.flush.slots, engine, mine);
    std::uint64_t offset = 0;
    std::uint64_t engine_value = 0;
    std::uint64_t our_value = 0;
    if (text.empty() && context.first_difference(offset, engine_value, our_value)) {
        text = "campo +" + hex(offset) + " del contexto: motor " + hex(engine_value) + ", nuestra " + hex(our_value);
    }
    if (text.empty() && context.stray_writes() != 0) {
        text = std::to_string(context.stray_writes()) + " bytes escritos fuera de los campos previstos";
    }
    if (text.empty()) {
        tally.same.fetch_add(1, std::memory_order_relaxed);
    } else {
        note_difference(tally, text);
    }
}

// --- los ganchos -----------------------------------------------------------------------

void table_fill_hook(std::uint8_t* block, const std::uint8_t* table, std::uint8_t* destination)
{
    // Para quien compare un volcado: con qué se llamó al relleno.
    capture::record(note_table_fill, 0, {reinterpret_cast<std::uint64_t>(table),
        reinterpret_cast<std::uint64_t>(destination)});
    g_fill_counts.calls.fetch_add(1, std::memory_order_relaxed);
    if (g.mode == Mode::replace) {
        std::uint64_t entries = 0;
        compose(g.fill, block, table, destination, true, &entries);
        g_fill_counts.entries.fetch_add(entries, std::memory_order_relaxed);
        return;
    }
    // Comprobar: primero el motor, que resuelve lo pendiente; después la nuestra, sin
    // tocar nada, sobre memoria aparte.
    g.fill_original(block, table, destination);
    compare_fill(g.fill, block, table, destination, g_fill_counts);
}

void draw_bindings_hook(std::uint8_t* context, std::uint64_t mask, std::uint64_t third, std::uint64_t fourth)
{
    capture::record(note_draw_bindings, 0, {mask});
    g_bindings.calls.fetch_add(1, std::memory_order_relaxed);
    if (g.mode == Mode::replace) {
        Context live(context);
        RealEngine engine;
        Out out(g.flush.slots, nullptr, 0);
        draw_bindings(g.flush, live, out, engine, mask);
        return;
    }
    Window windows[Context::max_windows];
    const std::size_t count = draw_bindings_writes(g.flush, windows);
    verify(
        g_bindings, context, windows, count, [&] { g.bindings_original(context, mask, third, fourth); },
        [&](Context& ours, Out& out, Engine& engine) { draw_bindings(g.flush, ours, out, engine, mask); });
}

void draw_state_hook(std::uint8_t* context, std::uint64_t mask, std::uint64_t third, std::uint64_t fourth)
{
    g_state.calls.fetch_add(1, std::memory_order_relaxed);
    Context live(context);
    const bool tracking = draw_state_needs_engine(g.flush, live, mask);
    if (tracking) {
        g_state.tracking.fetch_add(1, std::memory_order_relaxed);
    }
    if (g.mode == Mode::replace) {
        if (tracking) {
            // El seguimiento de estados de los destinos no es nuestro todavía.
            g_state.to_engine.fetch_add(1, std::memory_order_relaxed);
            g.state_original(context, mask, third, fourth);
            return;
        }
        RealEngine engine;
        Out out(g.flush.slots, nullptr, 0);
        draw_state(g.flush, live, out, engine, mask);
        return;
    }
    Window windows[Context::max_windows];
    const std::size_t count = draw_state_writes(g.flush, windows);
    verify(
        g_state, context, windows, count, [&] { g.state_original(context, mask, third, fourth); },
        [&](Context& ours, Out& out, Engine& engine) { draw_state(g.flush, ours, out, engine, mask); });
}

template <bool Narrow>
void compute_hook(std::uint8_t* context)
{
    Tally& tally = Narrow ? g_compute_b : g_compute;
    tally.calls.fetch_add(1, std::memory_order_relaxed);
    if (g.mode == Mode::replace) {
        Context live(context);
        RealEngine engine;
        Out out(g.flush.slots, nullptr, 0);
        compute_state(g.flush, live, out, engine, Narrow);
        return;
    }
    Window windows[Context::max_windows];
    const std::size_t count = compute_writes(g.flush, Narrow, windows);
    verify(
        tally, context, windows, count, [&] { (Narrow ? g.compute_b_original : g.compute_original)(context); },
        [&](Context& ours, Out& out, Engine& engine) { compute_state(g.flush, ours, out, engine, Narrow); });
}

// Solo en comprobar: apunta con qué clave busca el motor su operación de dibujo.
const std::uint8_t* lookup_hook(const std::uint8_t* key, std::uint64_t wait, std::uint64_t third,
    std::uint64_t fourth)
{
    capture::record(note_pipeline_lookup, 0, {(wait & 0xff) != 0 ? 1u : 0u}, key, key_bytes);
    return g.lookup_original(key, wait, third, fourth);
}

// --- instalar --------------------------------------------------------------------------

std::uint32_t function_rva(loader::LoadedTitle& title, const char* name, std::string& error)
{
    const titledb::NameEntry* entry = title.names().find_name(name);
    if (entry == nullptr) {
        error = std::string("la base de nombres no tiene «") + name + "»";
        return 0;
    }
    return entry->rva;
}

void* hook_function(loader::LoadedTitle& title, const char* name, void* replacement, std::string& error)
{
    const std::uint32_t rva = function_rva(title, name, error);
    if (rva == 0) {
        return nullptr;
    }
    hook::HookResult result;
    hook::Hook* hook = title.hooks().install(rva, replacement, result);
    if (hook == nullptr || !result.ok()) {
        error = std::string("no se pudo enganchar ") + name + ": " + result.message;
        return nullptr;
    }
    return hook->original();
}

} // namespace

bool install(loader::LoadedTitle& title, const Options& options, std::string& error)
{
    if (options.mode == Mode::off) {
        return true;
    }
    Layout layout;
    if (!load_layout(options.layout, layout, error)) {
        return false;
    }
    Installed in;
    in.mode = options.mode;
    TableFillPlaces fill_places;
    ImagePlaces image_places;
    if (!read_table_fill(layout, in.fill, fill_places, error) ||
        !read_flush_layout(layout, in.flush, image_places, error)) {
        return false;
    }
    std::uint8_t* const image = title.title().base;
    for (int index = 0; index < 3; ++index) {
        in.fill.groups[index].null = image + fill_places.null_at[index];
        if (fill_places.resolve_at[index] != 0) {
            in.fill.groups[index].resolve = reinterpret_cast<ResolveRoutine>(image + fill_places.resolve_at[index]);
        }
    }
    in.flush.image.track_count = reinterpret_cast<const std::uint16_t*>(image + image_places.track_count);
    in.flush.image.descriptor_delta = reinterpret_cast<const std::uint64_t*>(image + image_places.descriptor_delta);
    in.flush.image.depth_states = reinterpret_cast<const std::uint64_t*>(image + image_places.depth_states);
    in.flush.image.depth_bounds_default =
        reinterpret_cast<const std::uint64_t*>(image + image_places.depth_bounds_default);
    in.table_fill_entry = reinterpret_cast<EntryRoutine>(image + image_places.table_fill_entry);
    in.table_fill_entry_b = reinterpret_cast<EntryRoutine>(image + image_places.table_fill_entry_b);
    in.table_alloc_b = reinterpret_cast<AllocRoutine>(image + image_places.table_alloc_b);
    in.barriers = reinterpret_cast<BlockRoutine>(image + image_places.barriers);
    in.barriers_b = reinterpret_cast<BlockRoutine>(image + image_places.barriers_b);

    // Funciones del motor que se llaman por su nombre.
    struct Named {
        const char* name;
        void** out;
    };
    std::uint32_t bindings_rva = 0;
    std::uint32_t lookup_rva = 0;
    const Named named[] = {
        {"gfx::context_list_get", reinterpret_cast<void**>(&in.list_get)},
        {"gfx::context_list_get_b", reinterpret_cast<void**>(&in.list_get_b)},
        {"gfx::table_alloc", reinterpret_cast<void**>(&in.table_alloc)},
    };
    for (const Named& entry : named) {
        const std::uint32_t rva = function_rva(title, entry.name, error);
        if (rva == 0) {
            return false;
        }
        *entry.out = image + rva;
    }
    if ((bindings_rva = function_rva(title, "gfx::draw_bindings_flush", error)) == 0 ||
        (lookup_rva = function_rva(title, "gfx::pipeline_lookup", error)) == 0) {
        return false;
    }
    in.bindings_entry = reinterpret_cast<FlushRoutine>(image + bindings_rva);
    in.lookup = reinterpret_cast<LookupRoutine>(image + lookup_rva);
    g = in;

    // Los ganchos. Las originales se guardan antes de que pase el primer hilo: el título
    // todavía no se ha sellado.
    struct Hooked {
        const char* name;
        void* replacement;
        void** original;
        Tally* tally;
    };
    const Hooked hooked[] = {
        {"gfx::table_fill", reinterpret_cast<void*>(&table_fill_hook), reinterpret_cast<void**>(&g.fill_original),
            nullptr},
        {"gfx::draw_bindings_flush", reinterpret_cast<void*>(&draw_bindings_hook),
            reinterpret_cast<void**>(&g.bindings_original), &g_bindings},
        {"gfx::draw_state_flush", reinterpret_cast<void*>(&draw_state_hook),
            reinterpret_cast<void**>(&g.state_original), &g_state},
        {"gfx::compute_state_flush", reinterpret_cast<void*>(&compute_hook<false>),
            reinterpret_cast<void**>(&g.compute_original), &g_compute},
        {"gfx::compute_state_flush_b", reinterpret_cast<void*>(&compute_hook<true>),
            reinterpret_cast<void**>(&g.compute_b_original), &g_compute_b},
    };
    g_bindings.name = "volcado de enlaces de dibujo";
    g_state.name = "volcado de estado de dibujo";
    g_compute.name = "volcado de cálculo";
    g_compute_b.name = "volcado de cálculo del contexto estrecho";
    for (const Hooked& entry : hooked) {
        void* original = hook_function(title, entry.name, entry.replacement, error);
        if (original == nullptr) {
            g.mode = Mode::off;
            return false;
        }
        *entry.original = original;
        if (entry.tally != nullptr) {
            entry.tally->installed = true;
        }
    }
    if (g.mode == Mode::verify) {
        // La búsqueda de operación solo se engancha para ver la clave; si no se puede,
        // se compara todo lo demás igual.
        std::string ignored;
        void* original = hook_function(title, "gfx::pipeline_lookup", reinterpret_cast<void*>(&lookup_hook), ignored);
        if (original != nullptr) {
            g.lookup_original = reinterpret_cast<LookupRoutine>(original);
            g.lookup_hooked = true;
        }
    }
    return true;
}

std::vector<std::string> summary()
{
    std::vector<std::string> out;
    if (g.mode == Mode::off) {
        return out;
    }
    const auto value = [](const std::atomic<std::uint64_t>& counter) { return counter.load(std::memory_order_relaxed); };
    const bool verifying = g.mode == Mode::verify;
    const char* how = verifying ? "comprobando" : "sustituido";

    std::string line = std::string("relleno de tablas, ") + how + ": " + std::to_string(value(g_fill_counts.calls)) +
        " tablas, " + std::to_string(value(g_fill_counts.entries)) + " recursos";
    if (verifying) {
        line += "; iguales a los del motor " + std::to_string(value(g_fill_counts.same)) + ", distintos " +
            std::to_string(value(g_fill_counts.different)) + ", sin poder comparar " +
            std::to_string(value(g_fill_counts.still_pending));
    }
    out.push_back(line);
    const std::uint64_t first = value(g_fill_counts.first_difference);
    if (first != ~0ull) {
        out.push_back("relleno de tablas, primera diferencia: grupo " + std::to_string(first >> 32) + ", ranura " +
            std::to_string(first & 0xffffffffu));
    }

    for (Tally* tally : {&g_bindings, &g_state, &g_compute, &g_compute_b}) {
        if (!tally->installed) {
            continue;
        }
        line = std::string(tally->name) + ", " + how + ": " + std::to_string(value(tally->calls)) + " llamadas";
        if (verifying) {
            line += "; iguales al motor " + std::to_string(value(tally->same)) + ", distintas " +
                std::to_string(value(tally->different)) + " (" + std::to_string(value(tally->orders)) +
                " órdenes a la lista y " + std::to_string(value(tally->notes)) + " entradas en el motor comparadas)";
            if (value(tally->unchecked) != 0) {
                line += ", sin poder comparar " + std::to_string(value(tally->unchecked));
            }
        } else if (value(tally->to_engine) != 0) {
            line += ", " + std::to_string(value(tally->to_engine)) + " dejadas al motor";
        }
        if (value(tally->late) != 0) {
            line += "; operación compilada mientras tanto (se toma la que vio el motor) " +
                std::to_string(value(tally->late));
        }
        if (value(tally->tracking) != 0) {
            line += "; con seguimiento de estados de destinos " + std::to_string(value(tally->tracking)) +
                (verifying ? " (esa parte no se compara)" : "");
        }
        out.push_back(line);
        if (verifying && value(tally->orders) + value(tally->notes) != 0) {
            // Qué se ha comparado de verdad: lo que no sale aquí no se ha visto.
            line = std::string(tally->name) + ", comparadas por orden:";
            const char* separator = " ";
            for (std::uint32_t slot = 0; slot < 256; ++slot) {
                if (value(tally->by_slot[slot]) != 0) {
                    line += separator + slot_name(g.flush.slots, slot) + " " + std::to_string(value(tally->by_slot[slot]));
                    separator = ", ";
                }
            }
            for (std::uint32_t note = 0; note < 8; ++note) {
                if (value(tally->by_note[note]) != 0) {
                    line += separator + slot_name(g.flush.slots, capture::note_base + note) + " " +
                        std::to_string(value(tally->by_note[note]));
                    separator = ", ";
                }
            }
            out.push_back(line);
        }
        const std::lock_guard<std::mutex> lock(tally->mutex);
        if (!tally->first.empty()) {
            out.push_back(std::string(tally->name) + ", primera diferencia: " + tally->first);
        }
    }
    if (verifying) {
        out.push_back(g.lookup_hooked ? "búsqueda de operación: enganchada para comparar su clave"
                                      : "búsqueda de operación: no se pudo enganchar; su clave no se compara");
    }
    return out;
}

} // namespace lt::port
