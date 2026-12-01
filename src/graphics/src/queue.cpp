// Colas de órdenes: por donde el juego envía sus listas a la tarjeta y presenta.
//
// Este dispositivo solo escucha: una lista enviada se da por ejecutada al momento, y una
// señal pedida a la cola queda puesta en cuanto se pide. Orden de la tabla y forma de
// los argumentos, de `crates/victory-gpu/src/queue.rs` de la capa de referencia.
#include "queue.h"

#include "device.h"
#include "fence.h"
#include "host/host.h"
#include "list.h"

namespace lt::graphics {

namespace {

struct QueueDescription {
    std::uint32_t kind;
    std::int32_t priority;
    std::uint32_t flags;
    std::uint32_t nodes;
};

// La descripción de la consola: un motor y una cola en él, en vez de prioridad y nodos.
struct QueueDescriptionX {
    std::uint32_t kind;
    std::uint32_t flags;
    std::uint32_t engine_or_pipe;
    std::uint32_t queue;
};

// El juego lee el tipo de lista justo detrás de la cabecera.
struct Queue {
    Object object;
    std::uint32_t kind = 0;
    QueueDescription description{};
};
static_assert(offsetof(Queue, kind) == 0x10);

// Cada tramo de páginas de destino: cómo se ponen (0 = páginas del almacén a partir de
// `start`, 1 = la página `start` repetida, 2 = sin página, 3 = se dejan como están).
struct PageRange {
    std::uint32_t kind;
    std::uint32_t start;
    std::uint32_t count;
};
struct PageBatch {
    std::uint64_t destination;
    std::uint32_t count;
    const PageRange* ranges;
};

// Pulsos por segundo del reloj de la tarjeta.
constexpr std::uint64_t timestamp_frequency = 100'000'000;

// Lo que grabó cada lista pasa a la tarjeta, en el orden en que se envían.
void submit(std::uint32_t count, const This* lists)
{
    counters().lists_executed.fetch_add(count, std::memory_order_relaxed);
    for (std::uint32_t index = 0; lists != nullptr && index < count; ++index) {
        list_submit(lists[index]);
    }
}

void WINAPI execute(This, std::uint32_t count, const This* lists)
{
    tally(Kind::queue, 10);
    submit(count, lists);
}

// Envío marcado con el fotograma al que pertenece.
void WINAPI execute_x(This, std::uint32_t count, const This* lists, std::uint64_t, std::uint32_t)
{
    tally(Kind::queue, 33);
    submit(count, lists);
}

// Lo enviado ya está «hecho» al volver, así que la señal se pone al momento.
HRESULT WINAPI signal(This, This fence, std::uint64_t value)
{
    tally(Kind::queue, 14);
    if (fence == nullptr) {
        return E_INVALIDARG;
    }
    host::finish(); // la tarjeta termina de verdad lo enviado antes de darlo por hecho
    fence_set(fence, value);
    return S_OK;
}

HRESULT WINAPI signal_x(This, This fence, std::uint64_t value, const void*, const void*)
{
    tally(Kind::queue, 32);
    if (fence == nullptr) {
        return E_INVALIDARG;
    }
    host::finish(); // la tarjeta termina de verdad lo enviado antes de darlo por hecho
    fence_set(fence, value);
    return S_OK;
}

// La cola espera a una señal antes de seguir: aquí no hay nada que retener.
HRESULT WINAPI wait(This, This fence, std::uint64_t)
{
    tally(Kind::queue, 15);
    return fence == nullptr ? E_INVALIDARG : S_OK;
}

HRESULT WINAPI clock_frequency(This, std::uint64_t* out)
{
    tally(Kind::queue, 16);
    if (out == nullptr) {
        return E_INVALIDARG;
    }
    *out = timestamp_frequency;
    return S_OK;
}

void WINAPI describe(This self, QueueDescription* out)
{
    tally(Kind::queue, 26);
    if (out != nullptr) {
        *out = reinterpret_cast<Queue*>(self)->description;
    }
}

// El juego pone páginas de su almacén (`pool`, memoria donde ya mostró páginas físicas)
// en direcciones del rango de la tarjeta: así coloca lo que carga por partes. Se hace al
// momento, con la tarjeta ya al día: todo lo enviado antes ha terminado. Si nadie
// reparte la memoria (el dispositivo solo escucha), se cuenta y nada más. Forma de la
// llamada, de `crates/victory-gpu/src/queue.rs` de la capa de referencia.
HRESULT WINAPI copy_page_mappings(This, std::uint32_t count, const PageBatch* batches, std::uint64_t pool,
    std::uint32_t pool_pages, std::uint32_t)
{
    tally(Kind::queue, 29);
    Counters& all = counters();
    all.page_mapping_calls.fetch_add(1, std::memory_order_relaxed);
    const PageMapperRoutine map = page_mapper();
    if (map != nullptr) {
        host::finish();
    }
    constexpr std::uint64_t page = 64 << 10;
    for (std::uint32_t batch = 0; batches != nullptr && batch < count; ++batch) {
        std::uint64_t at = batches[batch].destination;
        for (std::uint32_t index = 0; batches[batch].ranges != nullptr && index < batches[batch].count; ++index) {
            const PageRange& range = batches[batch].ranges[index];
            const std::uint64_t bytes = std::uint64_t{range.count} * page;
            const std::uint64_t source = pool + std::uint64_t{range.start} * page;
            bool done = true;
            if (range.kind == 0) {
                all.pages_mapped.fetch_add(range.count, std::memory_order_relaxed);
                done = map == nullptr || (std::uint64_t{range.start} + range.count <= pool_pages && map(at, source, bytes));
            } else if (range.kind == 1) {
                // La misma página del almacén en cada una de las de destino.
                all.pages_mapped.fetch_add(range.count, std::memory_order_relaxed);
                for (std::uint32_t one = 0; map != nullptr && one < range.count; ++one) {
                    done = range.start < pool_pages && map(at + one * page, source, page) && done;
                }
            } else if (range.kind == 2) {
                all.pages_unmapped.fetch_add(range.count, std::memory_order_relaxed);
                done = map == nullptr || map(at, 0, bytes);
            }
            if (!done) {
                all.page_mappings_failed.fetch_add(1, std::memory_order_relaxed);
            }
            at += bytes;
        }
    }
    return S_OK;
}

// El principio de cada plano que se presenta: el número del fotograma y sus recursos.
struct PresentPlane {
    std::uint64_t token;
    std::uint32_t count;
    const This* resources;
};

// Cada plano ocupa 72 bytes en la presentación de la consola; el principio es el de
// arriba. Lee el primer recurso del plano `index`; nulo si no lo hay o no se deja leer.
This plane_resource(const PresentPlane* parameters, std::uint32_t index)
{
    __try {
        const PresentPlane* plane =
            reinterpret_cast<const PresentPlane*>(reinterpret_cast<const std::uint8_t*>(parameters) + std::size_t{index} * 72);
        return plane->count != 0 && plane->resources != nullptr ? plane->resources[0] : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// Se enseña el primer plano (la escena) y, mezclado encima, el segundo (la interfaz).
HRESULT WINAPI present(This, std::uint32_t planes, const PresentPlane* parameters, const void*)
{
    tally(Kind::queue, 30);
    counters().frames_presented.fetch_add(1, std::memory_order_relaxed);
    if (host::active() && planes != 0 && parameters != nullptr) {
        const This scene = plane_resource(parameters, 0);
        if (scene != nullptr) {
            host::present(scene, planes > 1 ? plane_resource(parameters, 1) : nullptr);
        }
    }
    return S_OK;
}

// Las colas nuevas tienen dos métodos más delante de la señal: todo lo que va de la
// posición 14 en adelante está dos más allá.
unsigned placed(unsigned position, bool newer)
{
    return newer && position >= 14 ? position + 2 : position;
}

Table build_table(bool newer)
{
    Table made = missing_table<Kind::queue>();
    fill_object_methods(made);
    made[0] = slot(&query_created<Kind::queue>);
    made[2] = slot(&release_owned<Queue>);
    made[7] = slot(&parent_device);
    made[10] = slot(&execute);
    made[11] = heard<Kind::queue, 11>(); // marcas y eventos: solo sirven a los perfiladores
    made[12] = heard<Kind::queue, 12>();
    made[13] = heard<Kind::queue, 13>();
    made[placed(14, newer)] = slot(&signal);
    made[placed(15, newer)] = slot(&wait);
    made[placed(16, newer)] = slot(&clock_frequency);
    made[placed(26, newer)] = slot(&describe);
    made[placed(29, newer)] = slot(&copy_page_mappings);
    made[placed(30, newer)] = slot(&present);
    made[placed(32, newer)] = slot(&signal_x);
    made[placed(33, newer)] = slot(&execute_x);
    return made;
}

HRESULT create(const QueueDescription& description, const Guid* asked, This* out)
{
    static const Table older = build_table(false);
    static const Table newer = build_table(true);
    Queue* queue = new Queue;
    queue->object.table = (newer_layouts() ? newer : older).data();
    queue->kind = description.kind;
    queue->description = description;
    return hand_out(Kind::queue, queue, asked, out);
}

} // namespace

HRESULT WINAPI queue_create(This, const void* description, const Guid* asked, This* out)
{
    tally(Kind::device, 8);
    if (description == nullptr) {
        return E_INVALIDARG;
    }
    return create(*static_cast<const QueueDescription*>(description), asked, out);
}

HRESULT WINAPI queue_create_x(This, const void* description, const Guid* asked, This* out)
{
    tally(Kind::device, 48);
    if (description == nullptr) {
        return E_INVALIDARG;
    }
    const QueueDescriptionX& console = *static_cast<const QueueDescriptionX*>(description);
    return create(QueueDescription{console.kind, 0, console.flags, 1}, asked, out);
}

} // namespace lt::graphics
