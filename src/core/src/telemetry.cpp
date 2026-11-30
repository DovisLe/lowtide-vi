#include "lt/core/telemetry.h"

#include "lt/core/json.h"

#include <algorithm>
#include <bit>
#include <deque>
#include <map>
#include <mutex>
#include <utility>

#include <windows.h>

namespace lt {

// ---------------------------------------------------------------------------------
// EventRing
// ---------------------------------------------------------------------------------

// Los campos son atómicos para que la copia del lector, que puede coincidir con una
// escritura, no sea una carrera de datos. En x64 cada acceso relajado es un mov normal.
struct EventRing::Slot {
    std::atomic<std::uint64_t> qpc{0};
    std::atomic<std::uint64_t> a{0};
    std::atomic<std::uint64_t> b{0};
    std::atomic<std::uint64_t> id{0};
};

// Hay al menos un hueco más que la capacidad: el lector no puede fiarse del hueco que
// el escritor está rellenando, y con el hueco extra siguen cabiendo `capacity` eventos.
EventRing::EventRing(std::size_t capacity)
    : capacity_(std::max<std::size_t>(capacity, 1)),
      slot_count_(std::bit_ceil(capacity_ + 1)),
      slots_(std::make_unique<Slot[]>(slot_count_)) {}

EventRing::~EventRing() = default;

void EventRing::push(const Event& event) noexcept {
    const std::uint64_t index = head_.load(std::memory_order_relaxed);
    // La valla ordena la publicación del evento anterior antes de estas escrituras, de
    // modo que un lector que vea alguna de ellas también ve que el hueco ya no es suyo.
    std::atomic_thread_fence(std::memory_order_release);
    Slot& slot = slots_[static_cast<std::size_t>(index) & (slot_count_ - 1)];
    slot.qpc.store(event.qpc, std::memory_order_relaxed);
    slot.a.store(event.a, std::memory_order_relaxed);
    slot.b.store(event.b, std::memory_order_relaxed);
    slot.id.store(event.id, std::memory_order_relaxed);
    head_.store(index + 1, std::memory_order_release);
}

std::uint64_t EventRing::drain(std::uint64_t& cursor, std::vector<Event>& out) const {
    const std::uint64_t head = head_.load(std::memory_order_acquire);
    if (cursor >= head) {
        cursor = head;
        return 0;
    }

    std::uint64_t first = cursor;
    if (head - first > capacity_) {
        first = head - capacity_;
    }

    const std::size_t base = out.size();
    out.reserve(base + static_cast<std::size_t>(head - first));
    for (std::uint64_t index = first; index < head; ++index) {
        const Slot& slot = slots_[static_cast<std::size_t>(index) & (slot_count_ - 1)];
        Event event;
        event.qpc = slot.qpc.load(std::memory_order_relaxed);
        event.a = slot.a.load(std::memory_order_relaxed);
        event.b = slot.b.load(std::memory_order_relaxed);
        event.id = static_cast<std::uint32_t>(slot.id.load(std::memory_order_relaxed));
        out.push_back(event);
    }

    // El escritor empieza a pisar el hueco del índice i cuando publica i + slot_count_.
    // Todo lo copiado con un índice anterior a ese límite puede estar a medias: fuera.
    std::atomic_thread_fence(std::memory_order_acquire);
    const std::uint64_t head_after = head_.load(std::memory_order_acquire);
    std::uint64_t first_intact = first;
    if (head_after >= slot_count_) {
        first_intact = std::clamp<std::uint64_t>(head_after - slot_count_ + 1, first, head);
    }
    if (first_intact > first) {
        const auto begin = out.begin() + static_cast<std::ptrdiff_t>(base);
        out.erase(begin, begin + static_cast<std::ptrdiff_t>(first_intact - first));
    }

    const std::uint64_t lost = first_intact - cursor;
    cursor = head;
    return lost;
}

// ---------------------------------------------------------------------------------
// Estado interno de Telemetry
// ---------------------------------------------------------------------------------

namespace {

struct CounterSlot {
    explicit CounterSlot(std::string_view counter_name) : name(counter_name) {
        append_json_string(json_name, counter_name);
    }

    std::atomic<std::uint64_t> value{0};
    std::string name;
    std::string json_name;  // ya escapado: el volcado por fotograma solo lo copia
};

// Cada hueco se reserva por separado y ocupa más de una línea de caché, así que dos
// contadores nunca comparten línea aunque los sumen hilos distintos.
static_assert(sizeof(CounterSlot) >= 64);

struct ThreadRing {
    ThreadRing(std::size_t capacity, std::uint32_t owner_thread_id)
        : ring(capacity), thread_id(owner_thread_id) {}

    EventRing ring;
    std::uint32_t thread_id;
    std::uint64_t cursor = 0;           // solo lo toca end_frame()
    bool reclaimable = false;           // solo lo toca end_frame()
    std::atomic<bool> retired{false};   // el hilo dueño ha terminado
    std::atomic<bool> orphaned{false};  // la instancia de telemetría ha muerto
};

// Camino rápido de event(): datos triviales, sin inicialización dinámica ni destructor,
// para que el acceso no pague la guarda de las variables de hilo con constructor.
struct ThreadCache {
    std::uint64_t instance_id;
    EventRing* ring;
    bool finished;
};
thread_local ThreadCache t_cache{};

// Dueño real de los anillos del hilo. Al terminar el hilo los marca como retirados
// para que la siguiente frontera de fotograma los vacíe por última vez y los suelte.
struct ThreadRings {
    struct Entry {
        std::uint64_t instance_id;
        std::shared_ptr<ThreadRing> ring;
    };

    std::vector<Entry> entries;

    ~ThreadRings() {
        for (const Entry& entry : entries) {
            entry.ring->retired.store(true, std::memory_order_release);
        }
        t_cache = ThreadCache{0, nullptr, true};
    }
};
thread_local ThreadRings t_rings;

std::atomic<std::uint64_t> g_next_instance_id{1};

std::uint64_t query_counter() noexcept {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<std::uint64_t>(now.QuadPart);
}

void write_all(HANDLE file, std::string_view data) noexcept {
    while (!data.empty()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(data.size(), 1u << 30));
        DWORD written = 0;
        if (!WriteFile(file, data.data(), chunk, &written, nullptr) || written == 0) {
            return;
        }
        data.remove_prefix(written);
    }
}

}  // namespace

struct Telemetry::Impl {
    explicit Impl(std::size_t capacity) : ring_capacity(std::max<std::size_t>(capacity, 1)) {
        LARGE_INTEGER frequency;
        QueryPerformanceFrequency(&frequency);
        qpc_frequency = static_cast<std::uint64_t>(frequency.QuadPart);
    }

    std::size_t ring_capacity;
    std::uint64_t qpc_frequency = 0;

    // Protege el registro de contadores, los nombres de evento y la lista de anillos.
    // Nunca se toma al sumar un contador ni al escribir un evento ya con anillo.
    mutable std::mutex registry_mutex;
    std::deque<CounterSlot> counter_slots;
    std::map<std::string, CounterSlot*, std::less<>> counters_by_name;
    std::vector<std::string> event_json_names;  // posición = identificador - 1
    std::map<std::string, std::uint32_t, std::less<>> events_by_name;
    std::vector<std::shared_ptr<ThreadRing>> rings;

    // Serializa end_frame() y los cambios de destino. Orden: frame_mutex, registry_mutex.
    std::mutex frame_mutex;
    std::atomic<std::uint64_t> frames_emitted{0};
    bool include_events = true;
    HANDLE file = INVALID_HANDLE_VALUE;
    LineCallback callback;

    // Memoria reutilizada entre fotogramas para no reservar en cada frontera.
    std::string line;
    std::vector<Event> scratch;
    std::vector<std::shared_ptr<ThreadRing>> ring_snapshot;
    std::vector<std::uint32_t> seen_ids;

    void close_file() noexcept {
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
            file = INVALID_HANDLE_VALUE;
        }
    }
};

// ---------------------------------------------------------------------------------
// Telemetry
// ---------------------------------------------------------------------------------

Telemetry::Telemetry(std::size_t ring_capacity)
    : instance_id_(g_next_instance_id.fetch_add(1, std::memory_order_relaxed)),
      impl_(std::make_unique<Impl>(ring_capacity)) {}

Telemetry::~Telemetry() {
    // Los hilos vivos conservan su anillo hasta que lo vean huérfano o terminen.
    for (const auto& ring : impl_->rings) {
        ring->orphaned.store(true, std::memory_order_release);
    }
    impl_->close_file();
}

Counter Telemetry::counter(std::string_view name) {
    Impl& state = *impl_;
    std::lock_guard lock(state.registry_mutex);
    if (const auto found = state.counters_by_name.find(name);
        found != state.counters_by_name.end()) {
        return Counter(&found->second->value);
    }
    CounterSlot& slot = state.counter_slots.emplace_back(name);
    try {
        state.counters_by_name.emplace(std::string(name), &slot);
    } catch (...) {
        state.counter_slots.pop_back();
        throw;
    }
    return Counter(&slot.value);
}

std::uint32_t Telemetry::event_id(std::string_view name) {
    Impl& state = *impl_;
    std::lock_guard lock(state.registry_mutex);
    if (const auto found = state.events_by_name.find(name);
        found != state.events_by_name.end()) {
        return found->second;
    }
    std::string json_name;
    append_json_string(json_name, name);
    state.event_json_names.push_back(std::move(json_name));
    const auto id = static_cast<std::uint32_t>(state.event_json_names.size());
    try {
        state.events_by_name.emplace(std::string(name), id);
    } catch (...) {
        state.event_json_names.pop_back();
        throw;
    }
    return id;
}

void Telemetry::event(std::uint32_t id, std::uint64_t a, std::uint64_t b) noexcept {
    if (!events_enabled_.load(std::memory_order_relaxed)) {
        return;
    }
    EventRing* ring =
        t_cache.instance_id == instance_id_ ? t_cache.ring : acquire_thread_ring();
    if (ring == nullptr) {
        return;
    }
    Event event;
    event.qpc = query_counter();
    event.a = a;
    event.b = b;
    event.id = id;
    ring->push(event);
}

// Camino lento: primera escritura del hilo en esta instancia, o cambio de instancia.
EventRing* Telemetry::acquire_thread_ring() noexcept {
    // Un evento escrito mientras el hilo destruye sus variables ya no tiene dónde ir.
    if (t_cache.finished) {
        return nullptr;
    }
    try {
        ThreadRings& mine = t_rings;
        std::erase_if(mine.entries, [](const ThreadRings::Entry& entry) {
            return entry.ring->orphaned.load(std::memory_order_acquire);
        });
        for (const ThreadRings::Entry& entry : mine.entries) {
            if (entry.instance_id == instance_id_) {
                t_cache = ThreadCache{instance_id_, &entry.ring->ring, false};
                return t_cache.ring;
            }
        }

        auto created = std::make_shared<ThreadRing>(impl_->ring_capacity, GetCurrentThreadId());
        // Reservar antes de publicar: si algo falla, que no quede un anillo a medias.
        mine.entries.reserve(mine.entries.size() + 1);
        {
            std::lock_guard lock(impl_->registry_mutex);
            impl_->rings.push_back(created);
        }
        mine.entries.push_back(ThreadRings::Entry{instance_id_, created});
        t_cache = ThreadCache{instance_id_, &created->ring, false};
        return t_cache.ring;
    } catch (...) {
        return nullptr;
    }
}

void Telemetry::set_include_events(bool include) {
    std::lock_guard lock(impl_->frame_mutex);
    impl_->include_events = include;
}

bool Telemetry::set_sink_file(const std::filesystem::path& path, bool append) {
    // Solo permiso de añadir: cada línea va al final aunque otro proceso lea el fichero.
    const HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                                    append ? OPEN_ALWAYS : CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    std::lock_guard lock(impl_->frame_mutex);
    impl_->close_file();
    impl_->callback = nullptr;
    impl_->file = file;
    return true;
}

void Telemetry::set_sink_callback(LineCallback callback) {
    std::lock_guard lock(impl_->frame_mutex);
    impl_->close_file();
    impl_->callback = std::move(callback);
}

void Telemetry::clear_sink() {
    std::lock_guard lock(impl_->frame_mutex);
    impl_->close_file();
    impl_->callback = nullptr;
}

std::uint64_t Telemetry::end_frame() {
    Impl& state = *impl_;
    std::lock_guard frame_lock(state.frame_mutex);

    const std::uint64_t frame = state.frames_emitted.load(std::memory_order_relaxed);
    const bool include_events = state.include_events;

    std::string& line = state.line;
    line.clear();
    line.append("{\"frame\":");
    append_json_uint(line, frame);
    line.append(",\"qpc\":");
    append_json_uint(line, query_counter());
    line.append(",\"qpc_hz\":");
    append_json_uint(line, state.qpc_frequency);

    line.append(",\"counters\":{");
    {
        std::lock_guard registry_lock(state.registry_mutex);
        bool first = true;
        for (const CounterSlot& slot : state.counter_slots) {
            if (!first) {
                line.push_back(',');
            }
            first = false;
            line.append(slot.json_name);
            line.push_back(':');
            append_json_uint(line, slot.value.load(std::memory_order_relaxed));
        }
        state.ring_snapshot = state.rings;
    }
    line.push_back('}');

    // Los anillos se vacían siempre, se emitan o no, para que el siguiente fotograma
    // solo vea lo ocurrido desde este.
    if (include_events) {
        line.append(",\"threads\":[");
    }
    state.seen_ids.clear();
    bool first_thread = true;
    bool any_reclaimable = false;
    for (const auto& thread_ring : state.ring_snapshot) {
        // Leer "retirado" antes de vaciar: si ya lo estaba, este vaciado es el último.
        const bool retired = thread_ring->retired.load(std::memory_order_acquire);
        state.scratch.clear();
        const std::uint64_t lost = thread_ring->ring.drain(thread_ring->cursor, state.scratch);
        if (retired) {
            thread_ring->reclaimable = true;
            any_reclaimable = true;
        }
        if (!include_events || (lost == 0 && state.scratch.empty())) {
            continue;
        }

        if (!first_thread) {
            line.push_back(',');
        }
        first_thread = false;
        line.append("{\"tid\":");
        append_json_uint(line, thread_ring->thread_id);
        line.append(",\"lost\":");
        append_json_uint(line, lost);
        line.append(",\"events\":[");
        bool first_event = true;
        for (const Event& event : state.scratch) {
            if (!first_event) {
                line.push_back(',');
            }
            first_event = false;
            line.push_back('[');
            append_json_uint(line, event.qpc);
            line.push_back(',');
            append_json_uint(line, event.id);
            line.push_back(',');
            append_json_uint(line, event.a);
            line.push_back(',');
            append_json_uint(line, event.b);
            line.push_back(']');
            state.seen_ids.push_back(event.id);
        }
        line.append("]}");
    }
    state.ring_snapshot.clear();

    if (include_events) {
        line.append("],\"event_names\":{");
        std::sort(state.seen_ids.begin(), state.seen_ids.end());
        state.seen_ids.erase(std::unique(state.seen_ids.begin(), state.seen_ids.end()),
                             state.seen_ids.end());
        std::lock_guard registry_lock(state.registry_mutex);
        bool first = true;
        for (const std::uint32_t id : state.seen_ids) {
            if (id == 0 || id > state.event_json_names.size()) {
                continue;
            }
            if (!first) {
                line.push_back(',');
            }
            first = false;
            line.push_back('"');
            append_json_uint(line, id);
            line.append("\":");
            line.append(state.event_json_names[id - 1]);
        }
        line.push_back('}');
    }

    if (any_reclaimable) {
        std::lock_guard registry_lock(state.registry_mutex);
        std::erase_if(state.rings, [](const std::shared_ptr<ThreadRing>& thread_ring) {
            return thread_ring->reclaimable;
        });
    }

    line.append("}\n");
    state.frames_emitted.store(frame + 1, std::memory_order_relaxed);

    if (state.file != INVALID_HANDLE_VALUE) {
        write_all(state.file, line);
    } else if (state.callback) {
        state.callback(std::string_view(line).substr(0, line.size() - 1));
    }
    return frame;
}

std::uint64_t Telemetry::frames_emitted() const noexcept {
    return impl_->frames_emitted.load(std::memory_order_relaxed);
}

std::vector<CounterValue> Telemetry::counters() const {
    std::vector<CounterValue> result;
    std::lock_guard lock(impl_->registry_mutex);
    result.reserve(impl_->counter_slots.size());
    for (const CounterSlot& slot : impl_->counter_slots) {
        result.push_back(CounterValue{slot.name, slot.value.load(std::memory_order_relaxed)});
    }
    return result;
}

std::size_t Telemetry::ring_capacity() const noexcept {
    return impl_->ring_capacity;
}

Telemetry& telemetry() {
    static Telemetry instance;
    return instance;
}

}  // namespace lt
