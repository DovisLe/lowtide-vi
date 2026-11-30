#include "lt/loader/process_identity.h"

#include <atomic>
#include <cstring>
#include <string>

#include <windows.h>

namespace lt::loader {

namespace {

HMODULE g_title = nullptr;
std::wstring g_path;
std::string g_path_narrow;
std::atomic<LPTOP_LEVEL_EXCEPTION_FILTER> g_filter{nullptr};

bool is_title(HMODULE module)
{
    return g_title != nullptr && (module == nullptr || module == g_title);
}

// Mismo contrato que GetModuleFileName: copia lo que quepa, y si no cabe entero
// devuelve el tamaño del búfer y deja el error de búfer insuficiente.
template <typename Char>
DWORD copy_path(const std::basic_string<Char>& path, Char* buffer, DWORD size)
{
    if (size == 0) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return 0;
    }
    if (path.size() < size) {
        std::memcpy(buffer, path.c_str(), (path.size() + 1) * sizeof(Char));
        SetLastError(ERROR_SUCCESS);
        return static_cast<DWORD>(path.size());
    }
    std::memcpy(buffer, path.data(), (size - 1) * sizeof(Char));
    buffer[size - 1] = 0;
    SetLastError(ERROR_INSUFFICIENT_BUFFER);
    return size;
}

HMODULE WINAPI own_GetModuleHandleA(LPCSTR name)
{
    return name == nullptr && g_title != nullptr ? g_title : GetModuleHandleA(name);
}

HMODULE WINAPI own_GetModuleHandleW(LPCWSTR name)
{
    return name == nullptr && g_title != nullptr ? g_title : GetModuleHandleW(name);
}

DWORD WINAPI own_GetModuleFileNameA(HMODULE module, LPSTR buffer, DWORD size)
{
    return is_title(module) ? copy_path(g_path_narrow, buffer, size) : GetModuleFileNameA(module, buffer, size);
}

DWORD WINAPI own_GetModuleFileNameW(HMODULE module, LPWSTR buffer, DWORD size)
{
    return is_title(module) ? copy_path(g_path, buffer, size) : GetModuleFileNameW(module, buffer, size);
}

// El filtro del juego se apunta pero no se instala: el del anfitrión sigue mandando.
LPTOP_LEVEL_EXCEPTION_FILTER WINAPI own_SetUnhandledExceptionFilter(LPTOP_LEVEL_EXCEPTION_FILTER filter)
{
    return g_filter.exchange(filter);
}

} // namespace

std::vector<OwnExport> process_identity_exports()
{
    return {
        OwnExport{"*", "GetModuleHandleA", reinterpret_cast<void*>(&own_GetModuleHandleA)},
        OwnExport{"*", "GetModuleHandleW", reinterpret_cast<void*>(&own_GetModuleHandleW)},
        OwnExport{"*", "GetModuleFileNameA", reinterpret_cast<void*>(&own_GetModuleFileNameA)},
        OwnExport{"*", "GetModuleFileNameW", reinterpret_cast<void*>(&own_GetModuleFileNameW)},
        OwnExport{"*", "SetUnhandledExceptionFilter", reinterpret_cast<void*>(&own_SetUnhandledExceptionFilter)},
    };
}

void set_process_identity(void* title_base, const std::filesystem::path& executable)
{
    g_title = static_cast<HMODULE>(title_base);
    g_path = executable.wstring();
    const int needed = WideCharToMultiByte(CP_ACP, 0, g_path.c_str(), -1, nullptr, 0, nullptr, nullptr);
    g_path_narrow.assign(needed > 0 ? static_cast<std::size_t>(needed - 1) : 0, '\0');
    if (needed > 1) {
        WideCharToMultiByte(CP_ACP, 0, g_path.c_str(), -1, g_path_narrow.data(), needed, nullptr, nullptr);
    }
}

void* title_exception_filter()
{
    return reinterpret_cast<void*>(g_filter.load());
}

} // namespace lt::loader
