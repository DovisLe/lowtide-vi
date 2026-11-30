#include "lt/console/libraries.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <intrin.h>
#include <mutex>

#include <windows.h>

namespace lt::console {

namespace {

using Clock = std::chrono::steady_clock;
const Clock::time_point g_start = Clock::now();

std::mutex g_mutex;
std::vector<LibraryAsk> g_asks;
LibraryAnswerer g_answerer;
std::vector<void*> g_answered; // manejadores que dio la capa
std::vector<loader::OwnExport> g_overrides;
std::atomic<unsigned long long> g_overridden{0};

using HandleA = HMODULE(WINAPI*)(LPCSTR);
using HandleW = HMODULE(WINAPI*)(LPCWSTR);
HandleA g_handle_a = &GetModuleHandleA;
HandleW g_handle_w = &GetModuleHandleW;

std::string narrow(const std::wstring& text)
{
    std::string out;
    for (const wchar_t character : text) {
        out.push_back(character < 0x80 ? static_cast<char>(character) : '?');
    }
    return out;
}

std::wstring widen(const char* text)
{
    std::wstring out;
    for (; text != nullptr && *text != 0; ++text) {
        out.push_back(static_cast<unsigned char>(*text));
    }
    return out;
}

void note(const char* how, const std::string& name, bool found, void* caller)
{
    const std::lock_guard<std::mutex> lock(g_mutex);
    for (LibraryAsk& ask : g_asks) {
        if (ask.how == how && ask.name == name) {
            ++ask.count;
            return;
        }
    }
    LibraryAsk ask;
    ask.how = how;
    ask.name = name;
    ask.found = found;
    ask.caller = reinterpret_cast<std::uint64_t>(caller);
    ask.count = 1;
    ask.first_seconds = std::chrono::duration<double>(Clock::now() - g_start).count();
    g_asks.push_back(std::move(ask));
}

bool answered(const void* module)
{
    const std::lock_guard<std::mutex> lock(g_mutex);
    return std::find(g_answered.begin(), g_answered.end(), module) != g_answered.end();
}

// El nombre de una biblioteca por su manejador, para apuntar las búsquedas de funciones.
std::string module_name(HMODULE module)
{
    if (module == nullptr) {
        return "(nula)";
    }
    if (answered(module)) {
        return "(de la capa)";
    }
    wchar_t path[MAX_PATH];
    const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
    if (length == 0) {
        char text[32];
        std::snprintf(text, sizeof(text), "%p", static_cast<void*>(module));
        return text;
    }
    std::wstring full(path, length);
    const std::size_t slash = full.find_last_of(L"\\/");
    return narrow(slash == std::wstring::npos ? full : full.substr(slash + 1));
}

// La capa contesta primero; si no es suya, Windows.
HMODULE load_wide(const wchar_t* name, HANDLE file, DWORD flags, const char* how, void* caller)
{
    if (name != nullptr && g_answerer.load != nullptr) {
        if (void* own = g_answerer.load(name)) {
            {
                const std::lock_guard<std::mutex> lock(g_mutex);
                if (std::find(g_answered.begin(), g_answered.end(), own) == g_answered.end()) {
                    g_answered.push_back(own);
                }
            }
            note(how, narrow(name), true, caller);
            return static_cast<HMODULE>(own);
        }
    }
    const HMODULE module = LoadLibraryExW(name, file, flags);
    const DWORD error = GetLastError();
    note(how, name == nullptr ? std::string("(nulo)") : narrow(name), module != nullptr, caller);
    SetLastError(error);
    return module;
}

HMODULE WINAPI own_LoadLibraryA(LPCSTR name)
{
    const std::wstring wide = widen(name);
    return load_wide(name == nullptr ? nullptr : wide.c_str(), nullptr, 0, "LoadLibraryA", _ReturnAddress());
}

HMODULE WINAPI own_LoadLibraryW(LPCWSTR name)
{
    return load_wide(name, nullptr, 0, "LoadLibraryW", _ReturnAddress());
}

HMODULE WINAPI own_LoadLibraryExA(LPCSTR name, HANDLE file, DWORD flags)
{
    const std::wstring wide = widen(name);
    return load_wide(name == nullptr ? nullptr : wide.c_str(), file, flags, "LoadLibraryExA", _ReturnAddress());
}

HMODULE WINAPI own_LoadLibraryExW(LPCWSTR name, HANDLE file, DWORD flags)
{
    return load_wide(name, file, flags, "LoadLibraryExW", _ReturnAddress());
}

// Las bibliotecas de la capa también se encuentran ya cargadas.
HMODULE answered_by_name(const std::wstring& name)
{
    if (g_answerer.load == nullptr) {
        return nullptr;
    }
    void* own = g_answerer.load(name);
    return own != nullptr && answered(own) ? static_cast<HMODULE>(own) : nullptr;
}

HMODULE WINAPI own_GetModuleHandleA(LPCSTR name)
{
    if (name != nullptr) {
        if (const HMODULE own = answered_by_name(widen(name))) {
            return own;
        }
    }
    const HMODULE module = g_handle_a(name);
    if (module == nullptr && name != nullptr) {
        const DWORD error = GetLastError();
        note("GetModuleHandleA", name, false, _ReturnAddress());
        SetLastError(error);
    }
    return module;
}

HMODULE WINAPI own_GetModuleHandleW(LPCWSTR name)
{
    if (name != nullptr) {
        if (const HMODULE own = answered_by_name(name)) {
            return own;
        }
    }
    const HMODULE module = g_handle_w(name);
    if (module == nullptr && name != nullptr) {
        const DWORD error = GetLastError();
        note("GetModuleHandleW", narrow(name), false, _ReturnAddress());
        SetLastError(error);
    }
    return module;
}

BOOL WINAPI own_GetModuleHandleExW(DWORD flags, LPCWSTR name, HMODULE* out)
{
    const bool by_name = (flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS) == 0 && name != nullptr;
    if (by_name && out != nullptr) {
        if (const HMODULE own = answered_by_name(name)) {
            *out = own;
            return TRUE;
        }
    }
    const BOOL done = GetModuleHandleExW(flags, name, out);
    if (!done && by_name) {
        const DWORD error = GetLastError();
        note("GetModuleHandleExW", narrow(name), false, _ReturnAddress());
        SetLastError(error);
    }
    return done;
}

BOOL WINAPI own_GetModuleHandleExA(DWORD flags, LPCSTR name, HMODULE* out)
{
    if ((flags & GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS) != 0) {
        return GetModuleHandleExA(flags, name, out);
    }
    const std::wstring wide = widen(name);
    return own_GetModuleHandleExW(flags, name == nullptr ? nullptr : wide.c_str(), out);
}

bool same_library(const std::string& a, const std::string& b)
{
    return a.size() == b.size() &&
        std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); });
}

// La función propia de la capa para `symbol` en la biblioteca `module`, si la hay.
void* override_for(HMODULE module, const std::string& symbol)
{
    if (module == nullptr) {
        return nullptr;
    }
    const std::string library = module_name(module);
    const std::lock_guard<std::mutex> lock(g_mutex);
    for (const loader::OwnExport& own : g_overrides) {
        if (own.symbol == symbol && (own.library == "*" || same_library(own.library, library))) {
            return own.function;
        }
    }
    return nullptr;
}

FARPROC WINAPI own_GetProcAddress(HMODULE module, LPCSTR name)
{
    std::string symbol;
    if (reinterpret_cast<std::uintptr_t>(name) >> 16 == 0) {
        symbol = "#" + std::to_string(reinterpret_cast<std::uintptr_t>(name));
    } else {
        symbol = name;
    }
    FARPROC found = nullptr;
    DWORD error = ERROR_SUCCESS;
    if (module != nullptr && answered(module)) {
        found = g_answerer.find != nullptr ? reinterpret_cast<FARPROC>(g_answerer.find(module, symbol.c_str())) : nullptr;
        error = found != nullptr ? ERROR_SUCCESS : ERROR_PROC_NOT_FOUND;
    } else if (void* own = override_for(module, symbol)) {
        found = reinterpret_cast<FARPROC>(own);
        g_overridden.fetch_add(1, std::memory_order_relaxed);
    } else {
        found = GetProcAddress(module, name);
        error = GetLastError();
    }
    note("GetProcAddress", module_name(module) + "!" + symbol, found != nullptr, _ReturnAddress());
    SetLastError(error);
    return found;
}

BOOL WINAPI own_FreeLibrary(HMODULE module)
{
    if (answered(module)) {
        return TRUE; // las de la capa no se descargan
    }
    return FreeLibrary(module);
}

} // namespace

std::vector<loader::OwnExport> libraries_exports(const std::vector<loader::OwnExport>& underneath)
{
    for (const loader::OwnExport& own : underneath) {
        if (own.symbol == "GetModuleHandleA") {
            g_handle_a = reinterpret_cast<HandleA>(own.function);
        } else if (own.symbol == "GetModuleHandleW") {
            g_handle_w = reinterpret_cast<HandleW>(own.function);
        }
    }
    const auto entry = [](auto function) { return reinterpret_cast<void*>(function); };
    return {
        loader::OwnExport{"*", "LoadLibraryA", entry(&own_LoadLibraryA)},
        loader::OwnExport{"*", "LoadLibraryW", entry(&own_LoadLibraryW)},
        loader::OwnExport{"*", "LoadLibraryExA", entry(&own_LoadLibraryExA)},
        loader::OwnExport{"*", "LoadLibraryExW", entry(&own_LoadLibraryExW)},
        loader::OwnExport{"*", "GetModuleHandleA", entry(&own_GetModuleHandleA)},
        loader::OwnExport{"*", "GetModuleHandleW", entry(&own_GetModuleHandleW)},
        loader::OwnExport{"*", "GetModuleHandleExA", entry(&own_GetModuleHandleExA)},
        loader::OwnExport{"*", "GetModuleHandleExW", entry(&own_GetModuleHandleExW)},
        loader::OwnExport{"*", "GetProcAddress", entry(&own_GetProcAddress)},
        loader::OwnExport{"*", "FreeLibrary", entry(&own_FreeLibrary)},
    };
}

void set_library_answerer(const LibraryAnswerer& answerer)
{
    g_answerer = answerer;
}

void set_library_overrides(const std::vector<loader::OwnExport>& own)
{
    const std::lock_guard<std::mutex> lock(g_mutex);
    g_overrides = own;
}

std::vector<LibraryAsk> library_asks()
{
    const std::lock_guard<std::mutex> lock(g_mutex);
    return g_asks;
}

} // namespace lt::console
