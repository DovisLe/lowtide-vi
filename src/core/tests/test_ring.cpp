#include "lt/core/telemetry.h"

#include "check.h"
#include "mini_json.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>

namespace {

using lt_test::json::Value;

lt::Event make_event(std::uint64_t sequence) {
    lt::Event event;
    event.qpc = 1000 + sequence;
    event.a = sequence;
    event.b = ~sequence;
    event.id = static_cast<std::uint32_t>(sequence & 0xFFFFu);
    return event;
}

bool is_sequence(const std::vector<lt::Event>& events, std::uint64_t first) {
    for (std::size_t i = 0; i < events.size(); ++i) {
        if (!(events[i] == make_event(first + i))) {
            return false;
        }
    }
    return true;
}

// Una línea de telemetría ya leída, con lo que las pruebas necesitan mirar.
struct ParsedThread {
    std::uint64_t tid = 0;
    std::uint64_t lost = 0;
    std::vector<lt::Event> events;
};

struct ParsedLine {
    bool ok = false;
    bool has_threads = false;
    std::vector<ParsedThread> threads;
    Value root;
};

ParsedLine parse_line(const std::string& line) {
    ParsedLine parsed;
    std::string error;
    if (!lt_test::json::parse(line, parsed.root, error)) {
        std::printf("line does not parse: %s\n", error.c_str());
        return parsed;
    }
    bool ok = true;
    if (const Value* threads = parsed.root.find("threads")) {
        parsed.has_threads = true;
        for (const Value& thread : threads->items) {
            ParsedThread out;
            const Value* tid = thread.find("tid");
            const Value* lost = thread.find("lost");
            const Value* events = thread.find("events");
            if (tid == nullptr || lost == nullptr || events == nullptr) {
                return parsed;
            }
            out.tid = tid->as_uint(ok);
            out.lost = lost->as_uint(ok);
            for (const Value& item : events->items) {
                if (item.kind != Value::Kind::Array || item.items.size() != 4) {
                    return parsed;
                }
                lt::Event event;
                event.qpc = item.items[0].as_uint(ok);
                event.id = static_cast<std::uint32_t>(item.items[1].as_uint(ok));
                event.a = item.items[2].as_uint(ok);
                event.b = item.items[3].as_uint(ok);
                out.events.push_back(event);
            }
            parsed.threads.push_back(std::move(out));
        }
    }
    parsed.ok = ok;
    return parsed;
}

void test_ring_keeps_newest_in_order() {
    lt::EventRing ring(8);
    LT_CHECK_EQ(ring.capacity(), std::size_t{8});

    std::uint64_t cursor = 0;
    std::vector<lt::Event> events;

    // Sin llenar: sale todo, en orden, sin pérdidas.
    for (std::uint64_t i = 0; i < 5; ++i) {
        ring.push(make_event(i));
    }
    LT_CHECK_EQ(ring.drain(cursor, events), std::uint64_t{0});
    LT_CHECK_EQ(events.size(), std::size_t{5});
    LT_CHECK(is_sequence(events, 0));
    LT_CHECK_EQ(cursor, std::uint64_t{5});

    // Nada nuevo: nada sale.
    events.clear();
    LT_CHECK_EQ(ring.drain(cursor, events), std::uint64_t{0});
    LT_CHECK(events.empty());

    // 20 más con capacidad 8: quedan los 8 últimos (17..24) y se pierden 12.
    for (std::uint64_t i = 5; i < 25; ++i) {
        ring.push(make_event(i));
    }
    LT_CHECK_EQ(ring.written(), std::uint64_t{25});
    LT_CHECK_EQ(ring.drain(cursor, events), std::uint64_t{12});
    LT_CHECK_EQ(events.size(), std::size_t{8});
    LT_CHECK(is_sequence(events, 17));
    LT_CHECK_EQ(cursor, std::uint64_t{25});

    // Un cursor nuevo ve lo que queda en el anillo, sin afectar al otro.
    std::uint64_t fresh = 0;
    events.clear();
    LT_CHECK_EQ(ring.drain(fresh, events), std::uint64_t{17});
    LT_CHECK_EQ(events.size(), std::size_t{8});
    LT_CHECK(is_sequence(events, 17));

    // drain() añade al final de lo que ya hubiera.
    ring.push(make_event(25));
    LT_CHECK_EQ(ring.drain(cursor, events), std::uint64_t{0});
    LT_CHECK_EQ(events.size(), std::size_t{9});
    LT_CHECK(events.back() == make_event(25));
}

// Capacidades que no son potencia de dos, y muchas vueltas completas.
void test_ring_capacities() {
    for (const std::size_t capacity : {std::size_t{1}, std::size_t{3}, std::size_t{7},
                                       std::size_t{16}, std::size_t{100}}) {
        lt::EventRing ring(capacity);
        const std::uint64_t total = capacity * 5 + 3;
        for (std::uint64_t i = 0; i < total; ++i) {
            ring.push(make_event(i));
        }
        std::uint64_t cursor = 0;
        std::vector<lt::Event> events;
        const std::uint64_t lost = ring.drain(cursor, events);
        LT_CHECK_EQ(events.size(), capacity);
        LT_CHECK_EQ(lost, total - capacity);
        LT_CHECK(is_sequence(events, total - capacity));
    }

    // Capacidad cero no tiene sentido: se trata como uno en vez de romper.
    lt::EventRing ring(0);
    LT_CHECK_EQ(ring.capacity(), std::size_t{1});
}

// Un escritor a toda velocidad y un lector a la vez. Ningún evento puede salir a
// medias, el orden se conserva y entre leídos y perdidos tienen que salir las cuentas.
void test_ring_concurrent_reader() {
    constexpr std::uint64_t total = 3000000;
    lt::EventRing ring(64);

    std::atomic<bool> done{false};
    std::thread writer([&] {
        for (std::uint64_t i = 0; i < total; ++i) {
            ring.push(make_event(i));
        }
        done.store(true, std::memory_order_release);
    });

    std::uint64_t cursor = 0;
    std::uint64_t lost = 0;
    std::uint64_t read = 0;
    std::uint64_t next_expected = 0;
    std::uint64_t torn = 0;
    std::uint64_t out_of_order = 0;
    std::vector<lt::Event> events;
    for (;;) {
        // Leer la bandera antes de vaciar: si ya estaba puesta, este vaciado es el último.
        const bool finished = done.load(std::memory_order_acquire);
        events.clear();
        lost += ring.drain(cursor, events);
        for (const lt::Event& event : events) {
            if (!(event == make_event(event.a))) {
                ++torn;
            }
            if (event.a < next_expected) {
                ++out_of_order;
            }
            next_expected = event.a + 1;
        }
        read += events.size();
        if (finished) {
            break;
        }
    }
    writer.join();

    LT_CHECK_EQ(torn, std::uint64_t{0});
    LT_CHECK_EQ(out_of_order, std::uint64_t{0});
    LT_CHECK_EQ(read + lost, total);
    LT_CHECK_EQ(cursor, total);
    LT_CHECK(read > 0);
    std::printf("  concurrent reader: %llu read, %llu lost\n",
                static_cast<unsigned long long>(read), static_cast<unsigned long long>(lost));
}

void test_frame_wraparound() {
    lt::Telemetry telemetry(16);
    LT_CHECK_EQ(telemetry.ring_capacity(), std::size_t{16});

    std::vector<std::string> lines;
    telemetry.set_sink_callback([&](std::string_view line) { lines.emplace_back(line); });

    // Fotograma sin eventos: la lista de hilos existe y está vacía.
    telemetry.end_frame();
    // 100 eventos con capacidad 16: quedan los 16 últimos, en orden.
    for (std::uint64_t i = 0; i < 100; ++i) {
        telemetry.event(7, i, i * 2);
    }
    telemetry.end_frame();
    // Nada nuevo.
    telemetry.end_frame();
    // Tres eventos: solo esos tres.
    for (std::uint64_t i = 100; i < 103; ++i) {
        telemetry.event(9, i, i * 2);
    }
    telemetry.end_frame();

    LT_CHECK_EQ(lines.size(), std::size_t{4});
    if (lines.size() != 4) {
        return;
    }

    const ParsedLine empty = parse_line(lines[0]);
    LT_CHECK(empty.ok);
    LT_CHECK(empty.has_threads);
    LT_CHECK(empty.threads.empty());

    const ParsedLine wrapped = parse_line(lines[1]);
    LT_CHECK(wrapped.ok);
    LT_CHECK_EQ(wrapped.threads.size(), std::size_t{1});
    if (wrapped.threads.size() == 1) {
        const ParsedThread& thread = wrapped.threads[0];
        LT_CHECK_EQ(thread.tid, std::uint64_t{GetCurrentThreadId()});
        LT_CHECK_EQ(thread.lost, std::uint64_t{84});
        LT_CHECK_EQ(thread.events.size(), std::size_t{16});
        bool in_order = true;
        bool clock_ok = true;
        for (std::size_t i = 0; i < thread.events.size(); ++i) {
            const lt::Event& event = thread.events[i];
            if (event.a != 84 + i || event.b != (84 + i) * 2 || event.id != 7) {
                in_order = false;
            }
            if (event.qpc == 0 || (i > 0 && event.qpc < thread.events[i - 1].qpc)) {
                clock_ok = false;
            }
        }
        LT_CHECK(in_order);
        LT_CHECK(clock_ok);
    }

    const ParsedLine quiet = parse_line(lines[2]);
    LT_CHECK(quiet.ok);
    LT_CHECK(quiet.threads.empty());

    const ParsedLine three = parse_line(lines[3]);
    LT_CHECK(three.ok);
    LT_CHECK_EQ(three.threads.size(), std::size_t{1});
    if (three.threads.size() == 1) {
        const ParsedThread& thread = three.threads[0];
        LT_CHECK_EQ(thread.lost, std::uint64_t{0});
        LT_CHECK_EQ(thread.events.size(), std::size_t{3});
        if (thread.events.size() == 3) {
            LT_CHECK_EQ(thread.events[0].a, std::uint64_t{100});
            LT_CHECK_EQ(thread.events[2].a, std::uint64_t{102});
            LT_CHECK_EQ(thread.events[2].id, std::uint32_t{9});
        }
    }
}

// Cada hilo tiene su anillo: los eventos no se mezclan, y los de un hilo que ya terminó
// siguen saliendo en el fotograma siguiente (una sola vez).
void test_per_thread_rings() {
    constexpr std::size_t thread_count = 4;
    constexpr std::uint64_t per_thread = 10;

    lt::Telemetry telemetry(64);
    std::vector<std::string> lines;
    telemetry.set_sink_callback([&](std::string_view line) { lines.emplace_back(line); });

    std::vector<std::uint64_t> thread_ids(thread_count, 0);
    std::vector<std::thread> threads;
    for (std::size_t index = 0; index < thread_count; ++index) {
        threads.emplace_back([&, index] {
            thread_ids[index] = GetCurrentThreadId();
            for (std::uint64_t i = 0; i < per_thread; ++i) {
                telemetry.event(1, index, i);
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }

    telemetry.end_frame();
    telemetry.end_frame();
    LT_CHECK_EQ(lines.size(), std::size_t{2});
    if (lines.size() != 2) {
        return;
    }

    const ParsedLine first = parse_line(lines[0]);
    LT_CHECK(first.ok);
    LT_CHECK_EQ(first.threads.size(), thread_count);
    std::vector<int> seen(thread_count, 0);
    for (const ParsedThread& thread : first.threads) {
        LT_CHECK_EQ(thread.lost, std::uint64_t{0});
        LT_CHECK_EQ(thread.events.size(), std::size_t{per_thread});
        if (thread.events.empty()) {
            continue;
        }
        const std::size_t index = static_cast<std::size_t>(thread.events[0].a);
        LT_CHECK(index < thread_count);
        if (index >= thread_count) {
            continue;
        }
        ++seen[index];
        LT_CHECK_EQ(thread.tid, thread_ids[index]);
        bool consistent = true;
        for (std::size_t i = 0; i < thread.events.size(); ++i) {
            if (thread.events[i].a != index || thread.events[i].b != i) {
                consistent = false;
            }
        }
        LT_CHECK(consistent);
    }
    for (const int count : seen) {
        LT_CHECK_EQ(count, 1);
    }

    const ParsedLine second = parse_line(lines[1]);
    LT_CHECK(second.ok);
    LT_CHECK(second.threads.empty());
}

void test_event_switches() {
    lt::Telemetry telemetry(32);
    std::vector<std::string> lines;
    telemetry.set_sink_callback([&](std::string_view line) { lines.emplace_back(line); });

    // Apagados: no se graba nada.
    LT_CHECK(telemetry.events_enabled());
    telemetry.set_events_enabled(false);
    telemetry.event(1, 1, 1);
    telemetry.set_events_enabled(true);
    telemetry.end_frame();

    // Sin eventos en la línea: el fotograma los consume igualmente.
    telemetry.set_include_events(false);
    telemetry.event(2, 2, 2);
    telemetry.end_frame();
    telemetry.set_include_events(true);
    telemetry.event(3, 3, 3);
    telemetry.end_frame();

    LT_CHECK_EQ(lines.size(), std::size_t{3});
    if (lines.size() != 3) {
        return;
    }
    const ParsedLine disabled = parse_line(lines[0]);
    LT_CHECK(disabled.ok);
    LT_CHECK(disabled.threads.empty());

    const ParsedLine hidden = parse_line(lines[1]);
    LT_CHECK(hidden.ok);
    LT_CHECK(!hidden.has_threads);
    LT_CHECK(hidden.root.find("event_names") == nullptr);
    LT_CHECK(hidden.root.find("counters") != nullptr);

    const ParsedLine visible = parse_line(lines[2]);
    LT_CHECK(visible.ok);
    LT_CHECK_EQ(visible.threads.size(), std::size_t{1});
    if (visible.threads.size() == 1) {
        LT_CHECK_EQ(visible.threads[0].events.size(), std::size_t{1});
        if (visible.threads[0].events.size() == 1) {
            LT_CHECK_EQ(visible.threads[0].events[0].a, std::uint64_t{3});
        }
    }
}

void test_event_names() {
    lt::Telemetry telemetry(32);
    std::vector<std::string> lines;
    telemetry.set_sink_callback([&](std::string_view line) { lines.emplace_back(line); });

    const std::uint32_t present = telemetry.event_id("present");
    const std::uint32_t upload = telemetry.event_id("upload");
    LT_CHECK(present != 0);
    LT_CHECK(present != upload);
    LT_CHECK_EQ(telemetry.event_id("present"), present);

    // Solo se nombran los identificadores que aparecen en el fotograma.
    telemetry.event(upload, 1, 2);
    telemetry.event(5000, 3, 4);
    telemetry.end_frame();

    LT_CHECK_EQ(lines.size(), std::size_t{1});
    if (lines.size() != 1) {
        return;
    }
    const ParsedLine parsed = parse_line(lines[0]);
    LT_CHECK(parsed.ok);
    const Value* names = parsed.root.find("event_names");
    LT_CHECK(names != nullptr);
    if (names != nullptr) {
        LT_CHECK_EQ(names->keys.size(), std::size_t{1});
        const Value* name = names->find(std::to_string(upload));
        LT_CHECK(name != nullptr);
        if (name != nullptr) {
            LT_CHECK_EQ(name->text, std::string("upload"));
        }
    }
}

// Dos instancias en el mismo hilo no comparten anillo.
void test_instances_are_independent() {
    lt::Telemetry first(8);
    lt::Telemetry second(8);
    std::vector<std::string> first_lines;
    std::vector<std::string> second_lines;
    first.set_sink_callback([&](std::string_view line) { first_lines.emplace_back(line); });
    second.set_sink_callback([&](std::string_view line) { second_lines.emplace_back(line); });

    first.event(1, 11, 0);
    second.event(1, 22, 0);
    first.event(1, 12, 0);
    first.end_frame();
    second.end_frame();

    LT_CHECK_EQ(first_lines.size(), std::size_t{1});
    LT_CHECK_EQ(second_lines.size(), std::size_t{1});
    if (first_lines.size() != 1 || second_lines.size() != 1) {
        return;
    }
    const ParsedLine a = parse_line(first_lines[0]);
    const ParsedLine b = parse_line(second_lines[0]);
    LT_CHECK(a.ok && b.ok);
    LT_CHECK_EQ(a.threads.size(), std::size_t{1});
    LT_CHECK_EQ(b.threads.size(), std::size_t{1});
    if (a.threads.size() == 1 && b.threads.size() == 1) {
        LT_CHECK_EQ(a.threads[0].events.size(), std::size_t{2});
        LT_CHECK_EQ(b.threads[0].events.size(), std::size_t{1});
        if (a.threads[0].events.size() == 2 && b.threads[0].events.size() == 1) {
            LT_CHECK_EQ(a.threads[0].events[0].a, std::uint64_t{11});
            LT_CHECK_EQ(a.threads[0].events[1].a, std::uint64_t{12});
            LT_CHECK_EQ(b.threads[0].events[0].a, std::uint64_t{22});
        }
    }
}

// Hilos escribiendo eventos mientras otro cierra fotogramas: todo evento sale una vez o
// se cuenta como perdido, y dentro de cada hilo el orden no se rompe.
void test_frames_while_writing() {
    constexpr std::size_t thread_count = 4;
    constexpr std::uint64_t per_thread = 100000;

    lt::Telemetry telemetry(1024);
    std::vector<std::string> lines;
    telemetry.set_sink_callback([&](std::string_view line) { lines.emplace_back(line); });

    // La salida conjunta garantiza que los cuatro hilos conviven: así sus
    // identificadores son distintos y sirven para atribuir cada entrada.
    std::atomic<std::size_t> started{0};
    std::atomic<std::size_t> finished{0};
    std::vector<std::uint64_t> thread_ids(thread_count, 0);
    std::vector<std::thread> threads;
    for (std::size_t index = 0; index < thread_count; ++index) {
        threads.emplace_back([&, index] {
            thread_ids[index] = GetCurrentThreadId();
            started.fetch_add(1, std::memory_order_release);
            while (started.load(std::memory_order_acquire) < thread_count) {
                std::this_thread::yield();
            }
            for (std::uint64_t i = 0; i < per_thread; ++i) {
                telemetry.event(static_cast<std::uint32_t>(index + 1), i, ~i);
            }
            finished.fetch_add(1, std::memory_order_release);
        });
    }
    while (finished.load(std::memory_order_acquire) < thread_count) {
        telemetry.end_frame();
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    telemetry.end_frame();

    std::vector<std::uint64_t> accounted(thread_count, 0);
    std::vector<std::uint64_t> next(thread_count, 0);
    bool all_ok = true;
    bool intact = true;
    bool ordered = true;
    for (const std::string& line : lines) {
        const ParsedLine parsed = parse_line(line);
        if (!parsed.ok) {
            all_ok = false;
            break;
        }
        for (const ParsedThread& thread : parsed.threads) {
            // Se atribuye por identificador de hilo: una entrada puede traer solo pérdidas.
            std::size_t index = 0;
            while (index < thread_count && thread_ids[index] != thread.tid) {
                ++index;
            }
            if (index == thread_count) {
                intact = false;
                continue;
            }
            accounted[index] += thread.lost + thread.events.size();
            for (const lt::Event& event : thread.events) {
                if (event.b != ~event.a || event.id != index + 1) {
                    intact = false;
                }
                if (event.a < next[index]) {
                    ordered = false;
                }
                next[index] = event.a + 1;
            }
        }
    }
    LT_CHECK(all_ok);
    LT_CHECK(intact);
    LT_CHECK(ordered);
    for (const std::uint64_t count : accounted) {
        LT_CHECK_EQ(count, per_thread);
    }
    std::printf("  frames while writing: %zu frames\n", lines.size());
}

}  // namespace

int main() {
    test_ring_keeps_newest_in_order();
    test_ring_capacities();
    test_ring_concurrent_reader();
    test_frame_wraparound();
    test_per_thread_rings();
    test_event_switches();
    test_event_names();
    test_instances_are_independent();
    test_frames_while_writing();
    return lt_test::finish("lt_core.ring");
}
