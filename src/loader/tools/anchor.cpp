// Biblioteca ancla del experimento "el juego como ejecutable real".
//
// La copia preparada en modo ejecutable solo importa de aquí, así que Windows carga esta
// biblioteca y llama a DllMain antes de dar el control al ejecutable. DllMain anota lo
// que ve del proceso y lo termina: del ejecutable no llega a ejecutarse nada.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <intrin.h>
#include <windows.h>

extern "C" __declspec(dllexport) void lt_anchor() {}

namespace {

void append(char* text, std::size_t capacity, const char* key, unsigned long long value)
{
    const std::size_t used = std::strlen(text);
    std::snprintf(text + used, capacity - used, "%s=%llu\n", key, value);
}

void report_and_exit()
{
    char text[1024] = "";
    const auto* base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const std::uint64_t preferred = nt->OptionalHeader.ImageBase;

    append(text, sizeof(text), "ancla", 1);
    // Windows actualiza el campo de la cabecera en memoria con la base real, así que la
    // comparación útil la hace quien lanzó el proceso, que conoce la preferida.
    append(text, sizeof(text), "base_alta", reinterpret_cast<std::uint64_t>(base) >> 32);
    append(text, sizeof(text), "base_baja", reinterpret_cast<std::uint64_t>(base) & 0xFFFFFFFFu);
    append(text, sizeof(text), "base_cabecera_igual", preferred == reinterpret_cast<std::uint64_t>(base) ? 1 : 0);

    const IMAGE_DATA_DIRECTORY tls_directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
    if (tls_directory.VirtualAddress != 0) {
        const auto* tls = reinterpret_cast<const IMAGE_TLS_DIRECTORY64*>(base + tls_directory.VirtualAddress);
        const std::uint32_t index = *reinterpret_cast<const std::uint32_t*>(tls->AddressOfIndex);
        const std::size_t size = static_cast<std::size_t>(tls->EndAddressOfRawData - tls->StartAddressOfRawData);
        auto** blocks = reinterpret_cast<std::uint8_t**>(__readgsqword(0x58));
        const std::uint8_t* block = blocks != nullptr ? blocks[index] : nullptr;
        append(text, sizeof(text), "tls_indice", index);
        append(text, sizeof(text), "tls_bloque", block != nullptr ? 1 : 0);
        append(text, sizeof(text), "tls_plantilla_igual",
            block != nullptr &&
                    std::memcmp(block, reinterpret_cast<const void*>(tls->StartAddressOfRawData), size) == 0
                ? 1
                : 0);
        append(text, sizeof(text), "tls_avisos", tls->AddressOfCallBacks != 0 ? 1 : 0);
    }

    const IMAGE_DATA_DIRECTORY exceptions = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (exceptions.VirtualAddress != 0) {
        const auto* first = reinterpret_cast<const RUNTIME_FUNCTION*>(base + exceptions.VirtualAddress);
        DWORD64 found_base = 0;
        const PRUNTIME_FUNCTION entry =
            RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(base) + first->BeginAddress, &found_base, nullptr);
        append(text, sizeof(text), "tabla_funciones",
            entry != nullptr && found_base == reinterpret_cast<DWORD64>(base) ? 1 : 0);
    }

    wchar_t path[1024];
    const DWORD length = GetEnvironmentVariableW(L"LT_ANCHOR_REPORT", path, 1024);
    if (length != 0 && length < 1024) {
        const HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(file, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
            CloseHandle(file);
        }
    }
    TerminateProcess(GetCurrentProcess(), 0x4C54);
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        report_and_exit();
    }
    return TRUE;
}
