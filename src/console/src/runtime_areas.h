#pragma once

// Lo común a las áreas del motor de juego de la consola (uso interno de lt_console).

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <windows.h>

#include "lt/console/runtime.h"

namespace lt::console {

// Todas las parejas (proveedor, interfaz) que tienen objeto.
const std::vector<RuntimeInterface>& runtime_interfaces();

// Los métodos sin escribir que el juego ha llamado, para el informe.
std::vector<std::string> runtime_missing_notes();

// Las parejas de cada área (cada una en su fichero).
std::vector<RuntimeInterface> runtime_async_interfaces();
std::vector<RuntimeInterface> runtime_user_interfaces();
std::vector<RuntimeInterface> runtime_title_interfaces();   // juego, paquete, almacenamiento
std::vector<RuntimeInterface> runtime_system_interfaces();  // sistema, red, pantalla, voz
std::vector<RuntimeInterface> runtime_saves_interfaces();   // guardados
std::vector<RuntimeInterface> runtime_store_interfaces();   // tienda

// Lo que las áreas saben del juego, leído de su manifiesto al arrancar.
struct RuntimeTitle {
    std::uint32_t id = 0;
    std::uint64_t storage_bytes = 0;      // cuota del almacenamiento local persistente
    std::wstring storage_folder;          // dónde está en este equipo
    wchar_t storage_drive = L'T';         // con qué letra lo ve el juego
    std::wstring package_folder;          // la carpeta del juego
    std::wstring saves_folder;            // los guardados
    std::string store_id;                 // el identificador de tienda del manifiesto
    std::string console_name;             // "Xbox Series S" o "Xbox Series X"
};
RuntimeTitle runtime_title();

// Colas de tareas y llamadas asíncronas (runtime_async.cpp), para las demás áreas.
struct AsyncBlock {
    void* queue;
    void* context;
    void(WINAPI* callback)(AsyncBlock*);
    std::uintptr_t internal[4]; // nuestro: [sin uso, estado, tamaño del resultado, sin uso]
};
static_assert(sizeof(AsyncBlock) == 56);

struct AsyncProviderData {
    AsyncBlock* block;
    std::size_t buffer_size;
    void* buffer;
    void* context;
};
using AsyncProvider = HRESULT(WINAPI*)(std::uint32_t operation, const AsyncProviderData* data);

namespace async_operation {
constexpr std::uint32_t begin = 0;
constexpr std::uint32_t do_work = 1;
constexpr std::uint32_t get_result = 2;
constexpr std::uint32_t cancel = 3;
constexpr std::uint32_t cleanup = 4;
} // namespace async_operation

HRESULT async_begin(AsyncBlock* block, void* context, const void* identity, const char* name, AsyncProvider provider);
HRESULT async_schedule(AsyncBlock* block, std::uint32_t delay_ms);
void async_complete(AsyncBlock* block, HRESULT result, std::size_t required_size);
HRESULT async_get_status(AsyncBlock* block, bool wait);
HRESULT async_get_result_size(AsyncBlock* block, std::size_t* out);
HRESULT async_get_result(AsyncBlock* block, const void* identity, std::size_t size, void* buffer, std::size_t* used);
void async_cancel(AsyncBlock* block);
// Una llamada que ya ha terminado: con `code` y sin datos, o con estos bytes.
HRESULT async_finished(AsyncBlock* block, const void* identity, HRESULT code);
HRESULT async_finished_with(AsyncBlock* block, const void* identity, std::vector<std::uint8_t> bytes);
template <typename T>
std::vector<std::uint8_t> async_bytes(const T& value)
{
    const auto* first = reinterpret_cast<const std::uint8_t*>(&value);
    return std::vector<std::uint8_t>(first, first + sizeof(T));
}
// El resultado de una llamada de `async_finished_with`, escrito por `out`.
template <typename T>
HRESULT async_result(AsyncBlock* block, const void* identity, T* out)
{
    return async_get_result(block, identity, sizeof(T), out, nullptr);
}

namespace runtime {

// Cuentas de referencias: nuestros objetos son estáticos.
ULONG WINAPI add_ref(const RuntimeObject*);

// Un método que nadie ha necesitado todavía: se cuenta y devuelve E_NOTIMPL.
void count_missing(const RuntimeObject* object, unsigned slot) noexcept;
template <unsigned Slot>
HRESULT WINAPI missing(const RuntimeObject* object) noexcept
{
    count_missing(object, Slot);
    return E_NOTIMPL;
}

template <typename Function>
const void* slot(Function function)
{
    return reinterpret_cast<const void*>(function);
}

// Escribe `value` por `out` si no es nulo.
template <typename T>
HRESULT put(T* out, const T& value)
{
    if (out == nullptr) {
        return E_INVALIDARG;
    }
    *out = value;
    return S_OK;
}

// Copia `text` y su cero al búfer de `size` bytes del juego y dice cuántos usó, como los
// métodos de cadenas del motor.
HRESULT put_string(const char* text, std::size_t size, char* buffer, std::size_t* used);

// Un resguardo nuevo para avisos que no se llaman nunca.
std::uint64_t token();

// Una tabla en la que todas las posiciones a partir de la 3 dicen cuál son al llamarse;
// la 0 no da ninguna interfaz y la 1 y la 2 son las cuentas.
template <std::size_t Count, std::size_t... Index>
std::vector<const void*> missing_table_of(std::index_sequence<Index...>)
{
    return {reinterpret_cast<const void*>(&missing<static_cast<unsigned>(Index)>)...};
}
template <std::size_t Count>
std::vector<const void*> missing_table()
{
    std::vector<const void*> table = missing_table_of<Count>(std::make_index_sequence<Count>{});
    table[1] = slot(&add_ref);
    table[2] = slot(&add_ref);
    return table;
}

} // namespace runtime

} // namespace lt::console
