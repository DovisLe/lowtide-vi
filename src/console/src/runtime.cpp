#include "lt/console/runtime.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <intrin.h>
#include <mutex>

#include <windows.h>

#include "runtime_areas.h"

namespace lt::console {

namespace {

using Clock = std::chrono::steady_clock;
const Clock::time_point g_start = Clock::now();

// HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED): lo que devuelve el motor por un área que no
// tiene.
const HRESULT not_supported = HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);

// El manejador que se da por la biblioteca: la dirección de algo nuestro, que no es de
// ningún módulo cargado.
alignas(64) const char g_runtime_handle[64] = "motor de juego de la consola (capa)";

std::mutex g_mutex;
std::vector<RuntimeQuery> g_queries;
std::atomic<unsigned long long> g_initialized{0};
std::atomic<unsigned long long> g_errors{0};
std::vector<std::string> g_error_notes;

HRESULT WINAPI XGameRuntimeInitialize()
{
    g_initialized.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}

void WINAPI XGameRuntimeUninitialize() {}

// Los argumentos dicen qué versión del trozo enlazado lleva el juego; no se comprueban.
HRESULT WINAPI InitializeApiImpl(std::uint64_t, std::uint64_t)
{
    g_initialized.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}

HRESULT WINAPI InitializeApiImplEx(std::uint64_t, std::uint64_t, std::uint64_t)
{
    g_initialized.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}

// El trozo prefiere esta si está; el cuarto argumento son opciones de inicio (nulo).
HRESULT WINAPI InitializeApiImplEx2(std::uint64_t, std::uint64_t, std::uint64_t, const void*)
{
    g_initialized.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}

void WINAPI UninitializeApiImpl() {}

HRESULT WINAPI QueryApiImpl(const RuntimeGuid* provider, const RuntimeGuid* iid, void** out)
{
    if (provider == nullptr || iid == nullptr) {
        return not_supported;
    }
    const RuntimeInterface* found = nullptr;
    for (const RuntimeInterface& one : runtime_interfaces()) {
        if (one.provider == *provider && one.iid == *iid) {
            found = &one;
            break;
        }
    }
    {
        const std::lock_guard<std::mutex> lock(g_mutex);
        auto it = std::find_if(g_queries.begin(), g_queries.end(),
            [&](const RuntimeQuery& query) { return query.provider == *provider && query.iid == *iid; });
        if (it == g_queries.end()) {
            RuntimeQuery query;
            query.provider = *provider;
            query.iid = *iid;
            query.area = found != nullptr ? found->object->area : nullptr;
            query.caller = reinterpret_cast<std::uint64_t>(_ReturnAddress());
            query.first_seconds = std::chrono::duration<double>(Clock::now() - g_start).count();
            g_queries.push_back(query);
            it = g_queries.end() - 1;
        }
        ++it->count;
    }
    if (found == nullptr || out == nullptr) {
        return not_supported;
    }
    *out = const_cast<RuntimeObject*>(found->object);
    return S_OK;
}

void WINAPI XErrorReport(HRESULT code, const char* message)
{
    g_errors.fetch_add(1, std::memory_order_relaxed);
    const std::lock_guard<std::mutex> lock(g_mutex);
    if (g_error_notes.size() < 16) {
        char text[300];
        std::snprintf(text, sizeof(text), "error que el juego avisa: %#010lx %.200s", static_cast<unsigned long>(code),
            message != nullptr ? message : "");
        g_error_notes.emplace_back(text);
    }
}

struct Named {
    const char* name;
    void* function;
};

const Named g_functions[] = {
    {"XGameRuntimeInitialize", reinterpret_cast<void*>(&XGameRuntimeInitialize)},
    {"XGameRuntimeUninitialize", reinterpret_cast<void*>(&XGameRuntimeUninitialize)},
    {"InitializeApiImpl", reinterpret_cast<void*>(&InitializeApiImpl)},
    {"InitializeApiImplEx", reinterpret_cast<void*>(&InitializeApiImplEx)},
    {"InitializeApiImplEx2", reinterpret_cast<void*>(&InitializeApiImplEx2)},
    {"UninitializeApiImpl", reinterpret_cast<void*>(&UninitializeApiImpl)},
    {"QueryApiImpl", reinterpret_cast<void*>(&QueryApiImpl)},
    {"XErrorReport", reinterpret_cast<void*>(&XErrorReport)},
};

// La biblioteca es nuestra si el nombre, sin carpeta y sin distinguir mayúsculas, es el
// suyo (con o sin extensión).
void* load(const std::wstring& name)
{
    std::wstring file = name;
    const std::size_t slash = file.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        file = file.substr(slash + 1);
    }
    for (wchar_t& character : file) {
        character = static_cast<wchar_t>(std::towlower(character));
    }
    if (file == L"xgameruntime.dll" || file == L"xgameruntime") {
        return const_cast<char*>(g_runtime_handle);
    }
    return nullptr;
}

void* find(void* module, const char* name)
{
    if (module != g_runtime_handle) {
        return nullptr;
    }
    return runtime_function(name);
}

} // namespace

LibraryAnswerer runtime_answerer()
{
    return LibraryAnswerer{&load, &find};
}

void* runtime_function(const char* name)
{
    if (name == nullptr || name[0] == '#') {
        return nullptr; // solo se exporta por nombre
    }
    for (const Named& function : g_functions) {
        if (std::strcmp(function.name, name) == 0) {
            return function.function;
        }
    }
    return nullptr;
}

std::vector<RuntimeQuery> runtime_queries()
{
    const std::lock_guard<std::mutex> lock(g_mutex);
    return g_queries;
}

std::vector<std::string> runtime_notes()
{
    std::vector<std::string> notes;
    char text[160];
    std::snprintf(text, sizeof(text), "iniciado %llu veces, %llu errores avisados por el juego",
        g_initialized.load(), g_errors.load());
    notes.emplace_back(text);
    const std::lock_guard<std::mutex> lock(g_mutex);
    notes.insert(notes.end(), g_error_notes.begin(), g_error_notes.end());
    const std::vector<std::string> missing = runtime_missing_notes();
    notes.insert(notes.end(), missing.begin(), missing.end());
    return notes;
}

} // namespace lt::console
