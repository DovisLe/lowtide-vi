#include "lt/core/telemetry.h"

#include "check.h"
#include "mini_json.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

void test_registration() {
    lt::Telemetry telemetry;

    const lt::Counter first = telemetry.counter("draws");
    const lt::Counter again = telemetry.counter("draws");
    const lt::Counter other = telemetry.counter("uploads");

    LT_CHECK(first.valid());
    LT_CHECK(first == again);
    LT_CHECK(!(first == other));

    first.increment();
    again.add(4);
    LT_CHECK_EQ(first.value(), std::uint64_t{5});
    LT_CHECK_EQ(other.value(), std::uint64_t{0});

    // Un asa sin registrar no apunta a nada y sumar en ella no debe romper.
    const lt::Counter empty;
    LT_CHECK(!empty.valid());
    empty.increment();
    LT_CHECK_EQ(empty.value(), std::uint64_t{0});

    const std::vector<lt::CounterValue> snapshot = telemetry.counters();
    LT_CHECK_EQ(snapshot.size(), std::size_t{2});
    if (snapshot.size() == 2) {
        LT_CHECK_EQ(snapshot[0].name, std::string("draws"));
        LT_CHECK_EQ(snapshot[0].value, std::uint64_t{5});
        LT_CHECK_EQ(snapshot[1].name, std::string("uploads"));
    }
}

// Varios hilos suman a la vez mientras el hilo principal cierra fotogramas. Los totales
// tienen que ser exactos y cada línea intermedia, JSON válido con valores que no bajan.
void test_concurrent_increments() {
    constexpr int thread_count = 8;
    constexpr std::uint64_t iterations = 250000;

    lt::Telemetry telemetry;

    std::mutex lines_mutex;
    std::vector<std::string> lines;
    telemetry.set_sink_callback([&](std::string_view line) {
        std::lock_guard lock(lines_mutex);
        lines.emplace_back(line);
    });

    // Registrado antes de arrancar los hilos: el primer fotograma puede cerrarse antes de
    // que ninguno haya llegado a registrar nada, y la línea ya tiene que traerlo.
    telemetry.counter("shared");

    std::atomic<bool> go{false};
    std::atomic<int> finished{0};
    std::vector<std::thread> threads;
    threads.reserve(thread_count);
    for (int index = 0; index < thread_count; ++index) {
        threads.emplace_back([&, index] {
            // Cada hilo registra por su cuenta: mismo nombre, mismo contador.
            const lt::Counter shared = telemetry.counter("shared");
            const lt::Counter weighted = telemetry.counter("weighted");
            const lt::Counter own = telemetry.counter("thread." + std::to_string(index));
            while (!go.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (std::uint64_t i = 0; i < iterations; ++i) {
                shared.increment();
                weighted.add(3);
                own.increment();
            }
            finished.fetch_add(1, std::memory_order_release);
        });
    }

    go.store(true, std::memory_order_release);
    while (finished.load(std::memory_order_acquire) < thread_count) {
        telemetry.end_frame();
        std::this_thread::yield();
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    telemetry.end_frame();

    const std::uint64_t expected = iterations * thread_count;
    LT_CHECK_EQ(telemetry.counter("shared").value(), expected);
    LT_CHECK_EQ(telemetry.counter("weighted").value(), expected * 3);
    for (int index = 0; index < thread_count; ++index) {
        LT_CHECK_EQ(telemetry.counter("thread." + std::to_string(index)).value(), iterations);
    }
    LT_CHECK_EQ(telemetry.counters().size(), std::size_t{thread_count + 2});

    std::lock_guard lock(lines_mutex);
    LT_CHECK(lines.size() >= 2);
    LT_CHECK_EQ(static_cast<std::uint64_t>(lines.size()), telemetry.frames_emitted());

    std::uint64_t previous_shared = 0;
    bool all_parsed = true;
    bool monotonic = true;
    bool numbered = true;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        lt_test::json::Value root;
        std::string error;
        if (!lt_test::json::parse(lines[i], root, error)) {
            all_parsed = false;
            std::printf("line %zu does not parse: %s\n", i, error.c_str());
            break;
        }
        bool ok = true;
        const lt_test::json::Value* frame = root.find("frame");
        if (frame == nullptr || frame->as_uint(ok) != i || !ok) {
            numbered = false;
        }
        const lt_test::json::Value* counters = root.find("counters");
        const lt_test::json::Value* shared = counters != nullptr ? counters->find("shared") : nullptr;
        if (shared == nullptr) {
            monotonic = false;
            continue;
        }
        const std::uint64_t value = shared->as_uint(ok);
        if (!ok || value < previous_shared) {
            monotonic = false;
        }
        previous_shared = value;
    }
    LT_CHECK(all_parsed);
    LT_CHECK(numbered);
    LT_CHECK(monotonic);
    // La última línea se emitió con todos los hilos ya terminados: lleva el total exacto.
    LT_CHECK_EQ(previous_shared, expected);
}

// Registrar muchos contadores no puede mover los ya entregados.
void test_handles_stay_valid() {
    lt::Telemetry telemetry;
    const lt::Counter first = telemetry.counter("first");
    first.add(7);
    for (int i = 0; i < 2000; ++i) {
        telemetry.counter("filler." + std::to_string(i)).add(static_cast<std::uint64_t>(i));
    }
    first.add(1);
    LT_CHECK_EQ(first.value(), std::uint64_t{8});
    LT_CHECK(telemetry.counter("first") == first);
    LT_CHECK_EQ(telemetry.counter("filler.1999").value(), std::uint64_t{1999});
    LT_CHECK_EQ(telemetry.counters().size(), std::size_t{2001});
}

void test_process_instance() {
    lt::Telemetry& a = lt::telemetry();
    lt::Telemetry& b = lt::telemetry();
    LT_CHECK(&a == &b);
    const lt::Counter counter = a.counter("process.counter");
    counter.increment();
    LT_CHECK_EQ(b.counter("process.counter").value(), std::uint64_t{1});
}

}  // namespace

int main() {
    test_registration();
    test_concurrent_increments();
    test_handles_stay_valid();
    test_process_instance();
    return lt_test::finish("lt_core.counters");
}
