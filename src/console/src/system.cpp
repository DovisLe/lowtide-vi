#include "lt/console/system.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>

#include <windows.h>

namespace lt::console {

namespace {

// Lo que la consola guarda en su registro para decir qué modelo es.
constexpr wchar_t model_key[] = L"Software\\Microsoft\\Windows NT\\CurrentVersion\\OEM";
constexpr wchar_t model_value[] = L"ConsoleMode";
constexpr DWORD mode_series_s = 0x60;
constexpr DWORD mode_series_x = 0x64;

std::atomic<ConsoleModel> g_model{ConsoleModel::series_s};
std::mutex g_notes_mutex;
std::vector<std::string> g_notes;

// La única clave que existe en nuestro registro. Su manejador es la dirección de esta
// variable: no es un manejador de Windows y no se le pasa nunca a Windows.
int g_model_key_token = 0;

HKEY model_handle()
{
    return reinterpret_cast<HKEY>(&g_model_key_token);
}

std::string narrow(const wchar_t* text)
{
    std::string out;
    for (; text != nullptr && *text != 0; ++text) {
        out.push_back(*text < 128 ? static_cast<char>(*text) : '?');
    }
    return out;
}

void note(const char* what, const wchar_t* name)
{
    std::string line = std::string(what) + ": " + narrow(name);
    const std::lock_guard<std::mutex> lock(g_notes_mutex);
    if (g_notes.size() < 200 && std::find(g_notes.begin(), g_notes.end(), line) == g_notes.end()) {
        g_notes.push_back(std::move(line));
    }
}

LSTATUS WINAPI own_RegOpenKeyW(HKEY parent, const wchar_t* name, HKEY* out)
{
    if (out == nullptr) {
        return ERROR_INVALID_PARAMETER;
    }
    *out = nullptr;
    if (parent == HKEY_LOCAL_MACHINE && name != nullptr && _wcsicmp(name, model_key) == 0) {
        *out = model_handle();
        return ERROR_SUCCESS;
    }
    note("clave del registro que no existe para el juego", name);
    return ERROR_FILE_NOT_FOUND;
}

LSTATUS WINAPI own_RegQueryValueExW(HKEY key, const wchar_t* name, DWORD*, DWORD* type, BYTE* data, DWORD* size)
{
    if (key != model_handle() || name == nullptr || _wcsicmp(name, model_value) != 0) {
        note("valor del registro que no existe para el juego", name);
        return ERROR_FILE_NOT_FOUND;
    }
    const DWORD value = g_model.load() == ConsoleModel::series_x ? mode_series_x : mode_series_s;
    note(value == mode_series_s ? "el juego pregunta qué consola es: Series S" : "el juego pregunta qué consola es: Series X", L"");
    if (type != nullptr) {
        *type = REG_DWORD;
    }
    if (size == nullptr) {
        return data == nullptr ? ERROR_SUCCESS : ERROR_INVALID_PARAMETER;
    }
    const DWORD room = *size;
    *size = sizeof(value);
    if (data == nullptr) {
        return ERROR_SUCCESS;
    }
    if (room < sizeof(value)) {
        return ERROR_MORE_DATA;
    }
    std::memcpy(data, &value, sizeof(value));
    return ERROR_SUCCESS;
}

LSTATUS WINAPI own_RegCloseKey(HKEY key)
{
    return key == model_handle() ? ERROR_SUCCESS : ERROR_INVALID_HANDLE;
}

} // namespace

void system_reset(ConsoleModel model)
{
    g_model.store(model);
    const std::lock_guard<std::mutex> lock(g_notes_mutex);
    g_notes.clear();
}

std::vector<loader::OwnExport> system_exports()
{
    return {
        loader::OwnExport{"advapi32.dll", "RegOpenKeyW", reinterpret_cast<void*>(&own_RegOpenKeyW)},
        loader::OwnExport{"advapi32.dll", "RegQueryValueExW", reinterpret_cast<void*>(&own_RegQueryValueExW)},
        loader::OwnExport{"advapi32.dll", "RegCloseKey", reinterpret_cast<void*>(&own_RegCloseKey)},
    };
}

std::vector<std::string> system_notes()
{
    const std::lock_guard<std::mutex> lock(g_notes_mutex);
    return g_notes;
}

} // namespace lt::console
