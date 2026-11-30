#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace lt {

// Asa de un contador con nombre. Copiarla es gratis; sumar es una sola operación
// atómica sin cerrojo. Un asa por defecto no apunta a nada y sumar en ella no hace nada.
class Counter {
public:
    constexpr Counter() noexcept = default;

    void add(std::uint64_t amount) const noexcept {
        if (cell_ != nullptr) {
            cell_->fetch_add(amount, std::memory_order_relaxed);
        }
    }
    void increment() const noexcept { add(1); }

    [[nodiscard]] std::uint64_t value() const noexcept {
        return cell_ != nullptr ? cell_->load(std::memory_order_relaxed) : 0;
    }
    [[nodiscard]] bool valid() const noexcept { return cell_ != nullptr; }

    friend bool operator==(const Counter& a, const Counter& b) noexcept {
        return a.cell_ == b.cell_;
    }

private:
    friend class Telemetry;
    explicit constexpr Counter(std::atomic<std::uint64_t>* cell) noexcept : cell_(cell) {}

    std::atomic<std::uint64_t>* cell_ = nullptr;
};

struct Event {
    std::uint64_t qpc = 0;  // QueryPerformanceCounter en el momento de escribir
    std::uint64_t a = 0;
    std::uint64_t b = 0;
    std::uint32_t id = 0;

    friend bool operator==(const Event&, const Event&) = default;
};

// Anillo de capacidad fija con un único hilo escritor. Al llenarse pisa lo más antiguo.
// Un lector puede vaciarlo desde otro hilo sin parar al escritor: no hay cerrojo, y lo
// que el escritor pise durante la copia se descarta y se cuenta como perdido.
class EventRing {
public:
    explicit EventRing(std::size_t capacity);
    ~EventRing();

    EventRing(const EventRing&) = delete;
    EventRing& operator=(const EventRing&) = delete;

    // Solo desde el hilo dueño.
    void push(const Event& event) noexcept;

    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
    // Eventos escritos desde que se creó el anillo, incluidos los ya pisados.
    [[nodiscard]] std::uint64_t written() const noexcept {
        return head_.load(std::memory_order_acquire);
    }

    // Añade a `out`, en orden de escritura, los eventos posteriores a `cursor` que sigan
    // en el anillo y avanza `cursor`. Devuelve cuántos se perdieron por haber sido
    // pisados. Con cursor 0 se obtiene todo lo que queda. Un lector a la vez por cursor.
    std::uint64_t drain(std::uint64_t& cursor, std::vector<Event>& out) const;

private:
    struct Slot;

    std::size_t capacity_;
    std::size_t slot_count_;
    std::unique_ptr<Slot[]> slots_;
    std::atomic<std::uint64_t> head_{0};
};

struct CounterValue {
    std::string name;
    std::uint64_t value = 0;
};

// Contadores con nombre, un anillo de eventos por hilo y un volcado por fotograma en
// JSON Lines. Los caminos calientes (sumar, escribir un evento) no comparten cerrojo.
class Telemetry {
public:
    using LineCallback = std::function<void(std::string_view line)>;

    static constexpr std::size_t default_ring_capacity = 4096;

    explicit Telemetry(std::size_t ring_capacity = default_ring_capacity);
    // Ningún otro hilo puede estar usando la instancia cuando se destruye.
    ~Telemetry();

    Telemetry(const Telemetry&) = delete;
    Telemetry& operator=(const Telemetry&) = delete;

    // Registra el contador o devuelve el ya existente con ese nombre. El asa vale
    // mientras viva la instancia. Pensado para llamarse una vez y guardar el asa.
    Counter counter(std::string_view name);

    // Da un identificador estable a un nombre de evento para que el volcado lo pueda
    // nombrar. Mismo nombre, mismo identificador. Empiezan en 1; el 0 queda sin nombre.
    std::uint32_t event_id(std::string_view name);

    // Escribe un evento en el anillo del hilo que llama.
    void event(std::uint32_t id, std::uint64_t a = 0, std::uint64_t b = 0) noexcept;

    // Con los eventos apagados, event() cuesta una lectura y un salto.
    void set_events_enabled(bool enabled) noexcept {
        events_enabled_.store(enabled, std::memory_order_relaxed);
    }
    [[nodiscard]] bool events_enabled() const noexcept {
        return events_enabled_.load(std::memory_order_relaxed);
    }

    // Decide si la línea de cada fotograma lleva los eventos (por defecto, sí). Aunque
    // no los lleve, el fotograma los consume: "desde el fotograma anterior" no acumula.
    void set_include_events(bool include);

    // Destino de las líneas. Solo hay uno a la vez; fijar uno sustituye al anterior.
    // El fichero recibe cada línea terminada en '\n'; la retrollamada, sin el salto.
    // La retrollamada se ejecuta dentro de end_frame() y no debe volver a entrar en él.
    bool set_sink_file(const std::filesystem::path& path, bool append = false);
    void set_sink_callback(LineCallback callback);
    void clear_sink();

    // Frontera de fotograma: emite UNA línea JSON con el número de fotograma, todos los
    // contadores y, si procede, los eventos desde la frontera anterior. Devuelve el
    // número del fotograma emitido (el primero es 0). Se puede llamar mientras otros
    // hilos cuentan o escriben eventos.
    std::uint64_t end_frame();

    [[nodiscard]] std::uint64_t frames_emitted() const noexcept;
    [[nodiscard]] std::vector<CounterValue> counters() const;
    [[nodiscard]] std::size_t ring_capacity() const noexcept;

private:
    struct Impl;

    EventRing* acquire_thread_ring() noexcept;

    std::uint64_t instance_id_;
    std::atomic<bool> events_enabled_{true};
    std::unique_ptr<Impl> impl_;
};

// Instancia de proceso, creada en el primer uso.
Telemetry& telemetry();

}  // namespace lt
