#include "lt/loader/title_tls.h"

#include <atomic>
#include <cstring>

#include <intrin.h>
#include <windows.h>

#include <tlhelp32.h>

namespace lt::loader {

namespace {

struct Installed {
    const std::uint8_t* image = nullptr; // plantilla, en la imagen cargada
    std::size_t size = 0;
    std::uint32_t index = 0;
};

Installed g_installed;
std::atomic<bool> g_active{false};

void fill_block(std::uint8_t** blocks)
{
    if (blocks != nullptr && blocks[g_installed.index] != nullptr) {
        std::memcpy(blocks[g_installed.index], g_installed.image, g_installed.size);
    }
}

// La tabla de bloques de otro hilo de este proceso: está en su bloque de entorno, en el
// mismo sitio del que la lee el código (gs:[58h]).
std::uint8_t** blocks_of(HANDLE thread)
{
    struct BasicInformation {
        LONG exit_status;
        void* teb;
        void* process_id;
        void* thread_id;
        ULONG_PTR affinity;
        LONG priority;
        LONG base_priority;
    };
    using Query = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
    static const auto query = reinterpret_cast<Query>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread")));
    BasicInformation info{};
    if (query == nullptr || query(thread, 0, &info, sizeof(info), nullptr) < 0 || info.teb == nullptr) {
        return nullptr;
    }
    return *reinterpret_cast<std::uint8_t***>(static_cast<std::uint8_t*>(info.teb) + 0x58);
}

} // namespace

bool install_title_tls(const LoadedModule& title, const HostTlsReserve& reserve, std::string& error)
{
    if (!title.has_tls) {
        return true;
    }
    const std::size_t needed = std::size_t{title.tls_template_size} + title.tls_zero_fill;
    if (!reserve.usable) {
        error = "el anfitrión no tiene libre el principio de su almacenamiento por hilo (puesto " +
            std::to_string(reserve.index) + ", la reserva empieza en el byte " + std::to_string(reserve.offset) + ")";
        return false;
    }
    if (needed > reserve.size) {
        error = "el almacenamiento por hilo del juego (" + std::to_string(needed) + " bytes) no cabe en la reserva del anfitrión";
        return false;
    }
    g_installed.image = title.base + title.tls_template_rva;
    g_installed.size = title.tls_template_size;
    g_installed.index = reserve.index;

    // El juego lee su número de puesto de una variable suya: ahora es el del anfitrión.
    auto* index = reinterpret_cast<std::uint32_t*>(title.base + title.tls_index_rva);
    DWORD previous = 0;
    if (!VirtualProtect(index, sizeof(*index), PAGE_READWRITE, &previous)) {
        error = "no se puede escribir el número de puesto del juego";
        return false;
    }
    *index = reserve.index;
    DWORD ignored = 0;
    VirtualProtect(index, sizeof(*index), previous, &ignored);

    // Los hilos que ya existen: cualquiera puede acabar ejecutando código del juego.
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot != INVALID_HANDLE_VALUE) {
        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        const DWORD process = GetCurrentProcessId();
        for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
            if (entry.th32OwnerProcessID != process || entry.th32ThreadID == GetCurrentThreadId()) {
                continue;
            }
            if (const HANDLE thread = OpenThread(THREAD_QUERY_INFORMATION, FALSE, entry.th32ThreadID)) {
                fill_block(blocks_of(thread));
                CloseHandle(thread);
            }
        }
        CloseHandle(snapshot);
    }
    g_active.store(true, std::memory_order_release);
    title_tls_thread_started();
    return true;
}

void title_tls_thread_started()
{
    if (g_active.load(std::memory_order_acquire)) {
        fill_block(reinterpret_cast<std::uint8_t**>(__readgsqword(0x58)));
    }
}

bool title_tls_installed()
{
    return g_active.load(std::memory_order_acquire);
}

} // namespace lt::loader
