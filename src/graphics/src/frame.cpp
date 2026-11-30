// El ritmo de fotogramas: el juego pide un intervalo y espera a cada pulso.
//
// Los pulsos son absolutos (inicio más intervalos enteros), así que los retrasos no se
// acumulan. Comportamiento de `crates/victory-gpu/src/frame.rs` de la capa de referencia.
#include "frame.h"

#include <algorithm>
#include <mutex>

namespace lt::graphics {

namespace {

constexpr HRESULT timed_out = S_FALSE;
constexpr std::uint32_t origin_event = 0;      // el que empieza fotogramas y da su número
constexpr std::uint32_t token_on_timeout = 2;  // dar el número aunque la espera se agote
constexpr std::uint64_t sixtieth_ns = 16'666'667;

struct Clock {
    bool started = false;
    std::uint64_t start_ns = 0;
    std::uint64_t interval_ns = sixtieth_ns;
    std::uint64_t first_tick = 0; // los pulsos siguen contando al cambiar de intervalo
};

std::mutex g_mutex;
Clock g_clock;
std::atomic<std::uint64_t> g_frame{0};
std::atomic<std::uint64_t> g_last[3]; // por clase de evento: último pulso en que acabó una espera

std::uint64_t now_ns()
{
    LARGE_INTEGER frequency;
    LARGE_INTEGER now;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);
    const std::uint64_t ticks = static_cast<std::uint64_t>(now.QuadPart);
    const std::uint64_t per_second = static_cast<std::uint64_t>(frequency.QuadPart);
    return ticks / per_second * 1'000'000'000ull + ticks % per_second * 1'000'000'000ull / per_second;
}

std::atomic<std::uint64_t>& last_of(std::uint32_t kind)
{
    return g_last[std::min<std::uint32_t>(kind, 2)];
}

// El siguiente pulso después de ahora y del último en que acabó una espera de esa
// clase, y cuánto falta.
void next_tick(std::uint32_t kind, std::uint64_t& tick, std::uint64_t& wait_ns)
{
    const std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_clock.started) {
        g_clock.started = true;
        g_clock.start_ns = now_ns();
    }
    const std::uint64_t elapsed = now_ns() - g_clock.start_ns;
    const std::uint64_t interval = std::max<std::uint64_t>(g_clock.interval_ns, 1);
    tick = std::max(g_clock.first_tick + elapsed / interval + 1, last_of(kind).load(std::memory_order_relaxed) + 1);
    const std::uint64_t at = (tick - g_clock.first_tick) * interval;
    wait_ns = at > elapsed ? at - elapsed : 0;
}

} // namespace

HRESULT WINAPI frame_set_interval(This, This, std::uint32_t length_us, std::uint32_t, std::uint32_t)
{
    tally(Kind::device, 78);
    const std::lock_guard<std::mutex> lock(g_mutex);
    std::uint64_t first = 0;
    for (const std::atomic<std::uint64_t>& last : g_last) {
        first = std::max(first, last.load(std::memory_order_relaxed));
    }
    g_clock.started = true;
    g_clock.start_ns = now_ns();
    g_clock.interval_ns = length_us == 0 ? sixtieth_ns : static_cast<std::uint64_t>(length_us) * 1000;
    g_clock.first_tick = first;
    return S_OK;
}

// Los eventos quedan programados en cada pulso.
HRESULT WINAPI frame_schedule(This, std::uint32_t, std::uint32_t, const void*, std::uint32_t)
{
    tally(Kind::device, 79);
    return S_OK;
}

HRESULT WINAPI frame_wait(This, std::uint32_t kind, std::uint32_t timeout_ms, const void*, std::uint32_t flags,
    std::uint64_t* token)
{
    tally(Kind::device, 80);
    std::uint64_t tick = 0;
    std::uint64_t wait_ns = 0;
    next_tick(kind, tick, wait_ns);
    const std::uint64_t limit_ns = static_cast<std::uint64_t>(timeout_ms) * 1'000'000;
    // Un evento que ya pasó desde la última espera (el fotograma tardó más de un pulso)
    // se da por llegado, en el pulso que pasó.
    if (limit_ns >= wait_ns && tick > last_of(kind).load(std::memory_order_relaxed) + 1) {
        tick -= 1;
        wait_ns = 0;
    }
    HRESULT result = S_OK;
    if (wait_ns > limit_ns) {
        Sleep(timeout_ms);
        result = timed_out;
    } else {
        if (wait_ns != 0) {
            Sleep(static_cast<DWORD>((wait_ns + 999'999) / 1'000'000));
        }
        std::uint64_t seen = last_of(kind).load(std::memory_order_relaxed);
        while (seen < tick && !last_of(kind).compare_exchange_weak(seen, tick, std::memory_order_relaxed)) {
        }
    }
    // Los números cuentan fotogramas, no pulsos.
    if (kind == origin_event && (result == S_OK || (flags & token_on_timeout) != 0)) {
        const std::uint64_t frame = g_frame.fetch_add(1, std::memory_order_relaxed) + 1;
        if (token != nullptr) {
            *token = frame;
        }
    }
    return result;
}

// No se llevan estadísticas: se dice que no hay ninguna.
HRESULT WINAPI frame_statistics(This, std::uint64_t, std::uint32_t, std::uint32_t* count, void*)
{
    tally(Kind::device, 81);
    if (count != nullptr) {
        *count = 0;
    }
    return S_OK;
}

std::uint64_t frames_begun()
{
    return g_frame.load(std::memory_order_relaxed);
}

} // namespace lt::graphics
