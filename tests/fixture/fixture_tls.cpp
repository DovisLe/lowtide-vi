// Almacenamiento por hilo implícito, su función de aviso y los dos modos de crear
// hilos. El objetivo es que el ejecutable tenga un directorio TLS con plantilla no
// vacía y una lista de funciones de aviso, como un ejecutable grande real.
#include "fixture.h"

#include <array>
#include <atomic>
#include <cstring>
#include <latch>
#include <system_error>
#include <thread>

#include <windows.h>

namespace lt::fixture {

namespace {

// Contadores de inicialización constante: la función de aviso se ejecuta antes de
// que arranque la biblioteca de C, así que no pueden depender de constructores.
volatile LONG g_tls_stats[kTlsStatCount] = {};

void bump(TlsStat which)
{
    InterlockedIncrement(&g_tls_stats[which]);
}

struct TlsOwner {
    TlsOwner() : thread_id(GetCurrentThreadId()) { bump(kTlsStatOwnerBuilt); }
    ~TlsOwner() { bump(kTlsStatOwnerDestroyed); }
    TlsOwner(const TlsOwner&) = delete;
    TlsOwner& operator=(const TlsOwner&) = delete;

    std::uint32_t thread_id;
};

// Tres clases de variable por hilo: a cero, con valor en la plantilla y con
// constructor ejecutado al nacer cada hilo.
thread_local std::uint32_t t_zero;
thread_local std::uint32_t t_seed = kTlsSeed;
thread_local char t_tag[sizeof(kTlsTag)] = "lt-fixture-tls";
thread_local TlsOwner t_owner;

constexpr DWORD kExitBias = 500;

struct NativeTask {
    std::uint32_t index;
    std::uint32_t rounds;
    ThreadReport* report;
    HANDLE gate;
    HANDLE exit_gate;
    std::atomic<std::uint32_t>* finished;
};

DWORD WINAPI native_entry(LPVOID parameter)
{
    const auto* task = static_cast<const NativeTask*>(parameter);
    WaitForSingleObject(task->gate, INFINITE);
    fx_thread_body(task->index, task->rounds, task->report);
    // Nadie se va hasta que todos han terminado: si un hilo muriera antes de que otro
    // llegase a nacer, Windows podría darle al segundo el bloque del primero.
    task->finished->fetch_add(1);
    WaitForSingleObject(task->exit_gate, INFINITE);
    return task->index + kExitBias;
}

}  // namespace

extern "C" {

LT_FX_NOINLINE std::uint64_t fx_tls_touch(std::uint32_t index, std::uint32_t rounds)
{
    for (std::uint32_t round = 0; round < rounds; ++round) {
        t_zero += index + round;
        t_seed = t_seed * 31u + t_zero;
    }
    return (std::uint64_t{t_seed} << 32) | t_zero;
}

LT_FX_NOINLINE std::uintptr_t fx_tls_cell()
{
    return reinterpret_cast<std::uintptr_t>(&t_zero);
}

LT_FX_NOINLINE std::uint32_t fx_tls_owner_id()
{
    return t_owner.thread_id;
}

LT_FX_NOINLINE std::uint32_t fx_tls_stat(std::uint32_t which)
{
    if (which >= kTlsStatCount) {
        return 0;
    }
    return static_cast<std::uint32_t>(InterlockedCompareExchange(&g_tls_stats[which], 0, 0));
}

LT_FX_NOINLINE void __stdcall fx_tls_callback(void*, unsigned long reason, void*)
{
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        bump(kTlsStatProcessAttach);
        break;
    case DLL_THREAD_ATTACH:
        bump(kTlsStatThreadAttach);
        break;
    case DLL_THREAD_DETACH:
        bump(kTlsStatThreadDetach);
        return;
    default:
        return;
    }
    // Al nacer el hilo su bloque ya es una copia de la plantilla del ejecutable.
    if (t_seed == kTlsSeed && t_zero == 0) {
        bump(kTlsStatTemplateSeen);
    }
}

LT_FX_NOINLINE void fx_thread_body(std::uint32_t index, std::uint32_t rounds, ThreadReport* report)
{
    const bool fresh = t_zero == 0 && t_seed == kTlsSeed
        && std::memcmp(t_tag, kTlsTag, sizeof(kTlsTag)) == 0;
    report->template_ok = fresh ? 1u : 0u;
    report->owner_ok = fx_tls_owner_id() == GetCurrentThreadId() ? 1u : 0u;
    report->tls_cell = fx_tls_cell();
    report->first = fx_tls_touch(index, rounds);
    report->second = fx_tls_touch(index + 1, rounds);
}

LT_FX_NOINLINE std::uint32_t fx_thread_native(std::uint32_t count, std::uint32_t rounds,
                                              ThreadReport* reports)
{
    if (count == 0 || count > kMaxThreads) {
        return 0;
    }
    // Dos barreras: una para que ninguno empiece antes de que todos estén creados, y
    // otra para que ninguno acabe antes de que todos hayan terminado su trabajo. Así
    // todos los bloques por hilo existen a la vez y sus direcciones son distintas.
    const HANDLE gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const HANDLE exit_gate = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (gate == nullptr || exit_gate == nullptr) {
        if (gate != nullptr) {
            CloseHandle(gate);
        }
        if (exit_gate != nullptr) {
            CloseHandle(exit_gate);
        }
        return 0;
    }
    std::atomic<std::uint32_t> finished{0};
    NativeTask tasks[kMaxThreads] = {};
    HANDLE handles[kMaxThreads] = {};
    DWORD started = 0;
    for (std::uint32_t index = 0; index < count; ++index) {
        tasks[index] = NativeTask{index, rounds, &reports[index], gate, exit_gate, &finished};
        handles[started] = CreateThread(nullptr, 0, native_entry, &tasks[index], 0, nullptr);
        if (handles[started] == nullptr) {
            break;
        }
        ++started;
    }
    SetEvent(gate);
    while (finished.load() < started) {
        SwitchToThread();
    }
    SetEvent(exit_gate);
    std::uint32_t completed = 0;
    if (started != 0) {
        WaitForMultipleObjects(started, handles, TRUE, INFINITE);
    }
    for (DWORD index = 0; index < started; ++index) {
        DWORD exit_code = 0;
        if (GetExitCodeThread(handles[index], &exit_code) && exit_code == index + kExitBias) {
            ++completed;
        }
        CloseHandle(handles[index]);
    }
    CloseHandle(gate);
    CloseHandle(exit_gate);
    return completed;
}

LT_FX_NOINLINE std::uint32_t fx_thread_std(std::uint32_t count, std::uint32_t rounds,
                                           ThreadReport* reports)
{
    if (count == 0 || count > kMaxThreads) {
        return 0;
    }
    std::latch gate(1);
    std::latch exit_gate(1);
    std::atomic<std::uint32_t> completed{0};
    std::array<std::thread, kMaxThreads> threads;
    std::uint32_t launched = 0;
    try {
        for (std::uint32_t index = 0; index < count; ++index) {
            threads[index] = std::thread([&gate, &exit_gate, &completed, reports, rounds, index] {
                gate.wait();
                fx_thread_body(index, rounds, &reports[index]);
                completed.fetch_add(1);
                // Igual que en la variante nativa: nadie se va hasta que todos acaban.
                exit_gate.wait();
            });
            ++launched;
        }
    } catch (const std::system_error&) {
        // Los hilos ya creados se liberan y se esperan abajo; el recuento delata el fallo.
    }
    gate.count_down();
    while (completed.load() < launched) {
        std::this_thread::yield();
    }
    exit_gate.count_down();
    for (std::thread& thread : threads) {
        if (thread.joinable()) {
            thread.join();
        }
    }
    return completed.load();
}

}  // extern "C"

}  // namespace lt::fixture

// Registro de la función de aviso en la sección que la biblioteca de C reserva para
// ello. Las directivas /INCLUDE impiden que el enlazador descarte el directorio TLS o
// la entrada, que nadie referencia desde el código.
#pragma section(".CRT$XLF", long, read)
extern "C" __declspec(allocate(".CRT$XLF")) const PIMAGE_TLS_CALLBACK fx_tls_callback_slot =
    &lt::fixture::fx_tls_callback;
#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:fx_tls_callback_slot")
