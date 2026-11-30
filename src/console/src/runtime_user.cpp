// Usuarios (XUser): un único usuario local, sin conexión, con la sesión iniciada, nunca
// invitado y con todos los permisos. Añadirlo acaba por las llamadas asíncronas como
// cualquier otra. Ningún dispositivo de entrada va asociado al usuario.
// Comportamiento de cool_fox, `crates/victory-hle/src/modules/xuser.rs`.
#include "runtime_areas.h"

namespace lt::console {

namespace {

// El error documentado de «no hay tal usuario» y el de «no se pudo obtener el token».
constexpr HRESULT user_not_found = static_cast<HRESULT>(0x89245104u);
constexpr HRESULT failed_to_get_token = user_not_found + 0xd; // ...5111

constexpr std::uint64_t xuid = (std::uint64_t{9} << 48) | 1;
constexpr std::uint64_t local_id = 1;
constexpr const char* gamertag = "Player";

// El único usuario; un manejador es su dirección, y duplicarlo y cerrarlo no cuestan.
const char g_user = 0;
using Handle = const void*;

Handle user()
{
    return &g_user;
}

HRESULT found(bool yes, Handle* out)
{
    return yes ? runtime::put(out, user()) : user_not_found;
}

using This = const RuntimeObject*;

HRESULT WINAPI duplicate(This, Handle, Handle* out)
{
    return runtime::put(out, user());
}

void WINAPI close(This, Handle) {}

std::int32_t WINAPI compare(This, Handle a, Handle b)
{
    return a != b ? 1 : 0;
}

// El proveedor de añadir un usuario: acaba en el acto y su resultado es un manejador.
HRESULT WINAPI add_provider(std::uint32_t operation, const AsyncProviderData* data)
{
    if (operation == async_operation::begin) {
        async_complete(data->block, S_OK, sizeof(Handle));
    } else if (operation == async_operation::get_result) {
        return runtime::put(static_cast<Handle*>(data->buffer), user());
    }
    return S_OK;
}

// Distinguen nuestras llamadas de otras en el mismo bloque.
const char g_add = 0;
const char g_resolve = 0;
const char g_token = 0;

// Con cualquier opción se añade el único usuario, sin preguntar.
HRESULT WINAPI add_async(This, std::uint32_t, AsyncBlock* block)
{
    return async_begin(block, nullptr, &g_add, nullptr, &add_provider);
}

HRESULT WINAPI add_result(This, AsyncBlock* block, Handle* out)
{
    return async_get_result(block, &g_add, sizeof(Handle), out, nullptr);
}

HRESULT WINAPI get_local_id(This, Handle, std::uint64_t* out)
{
    return runtime::put(out, local_id);
}

HRESULT WINAPI find_by_local_id(This, std::uint64_t id, Handle* out)
{
    return found(id == local_id, out);
}

HRESULT WINAPI get_id(This, Handle, std::uint64_t* out)
{
    return runtime::put(out, xuid);
}

HRESULT WINAPI find_by_id(This, std::uint64_t id, Handle* out)
{
    return found(id == xuid, out);
}

HRESULT WINAPI get_is_guest(This, Handle, bool* out)
{
    return runtime::put(out, false);
}

// 0: con la sesión iniciada.
HRESULT WINAPI get_state(This, Handle, std::uint32_t* out)
{
    return runtime::put(out, 0u);
}

// El nombre en la parte que se pida: no tiene sufijo, así que el sufijo moderno está
// vacío y las demás partes son el nombre.
HRESULT WINAPI get_gamertag(This, Handle, std::uint32_t component, std::size_t size, char* buffer, std::size_t* used)
{
    constexpr std::uint32_t modern_suffix = 2;
    return runtime::put_string(component == modern_suffix ? "" : gamertag, size, buffer, used);
}

// 3: adulto.
HRESULT WINAPI get_age_group(This, Handle, std::uint32_t* out)
{
    return runtime::put(out, 3u);
}

// Concedido; motivo de negativa 0 (ninguno).
HRESULT WINAPI check_privilege(This, Handle, std::uint32_t, std::uint32_t, bool* has, std::uint32_t* reason)
{
    if (reason != nullptr) {
        *reason = 0;
    }
    return runtime::put(has, true);
}

// Todo permiso está concedido: no hay nada que resolver.
HRESULT WINAPI resolve_privilege_async(This, Handle, std::uint32_t, std::uint32_t, AsyncBlock* block)
{
    return async_finished(block, &g_resolve, S_OK);
}

HRESULT WINAPI resolve_privilege_result(This, AsyncBlock* block)
{
    return async_get_result(block, &g_resolve, 0, nullptr, nullptr);
}

// Los tokens vienen del servicio en línea: sin red, el error documentado.
HRESULT WINAPI token_async(This, Handle, std::uint32_t, const char*, const char*, std::size_t, const void*, std::size_t,
    const void*, AsyncBlock* block)
{
    return async_finished(block, &g_token, failed_to_get_token);
}

HRESULT WINAPI token_size(This, AsyncBlock* block, std::size_t* out)
{
    return async_get_result_size(block, out);
}

HRESULT WINAPI token_result(This, AsyncBlock* block, std::size_t size, void* buffer, const void**, std::size_t* used)
{
    return async_get_result(block, &g_token, size, buffer, used);
}

// El usuario no cambia nunca y no se le asocia ningún dispositivo: estos avisos no se
// llaman nunca.
HRESULT WINAPI register_event(This, const void*, void*, const void*, std::uint64_t* out)
{
    return runtime::put(out, runtime::token());
}

bool WINAPI unregister_event(This, std::uint64_t, bool)
{
    return true;
}

// Ningún dispositivo de entrada es de un usuario.
HRESULT WINAPI find_for_device(This, const void*, Handle*)
{
    return user_not_found;
}

const void* const* user_table()
{
    using runtime::slot;
    static const std::vector<const void*> table = [] {
        std::vector<const void*> made = runtime::missing_table<35>();
        made[3] = slot(&duplicate);                 // 0x18
        made[4] = slot(&close);                     // 0x20
        made[5] = slot(&compare);                   // 0x28
        made[7] = slot(&add_async);                 // 0x38
        made[8] = slot(&add_result);                // 0x40
        made[9] = slot(&get_local_id);              // 0x48
        made[10] = slot(&find_by_local_id);         // 0x50
        made[11] = slot(&get_id);                   // 0x58
        made[12] = slot(&find_by_id);               // 0x60
        made[13] = slot(&get_is_guest);             // 0x68
        made[14] = slot(&get_state);                // 0x70
        made[15] = slot(&get_gamertag);             // 0x78
        made[19] = slot(&get_age_group);            // 0x98
        made[20] = slot(&check_privilege);          // 0xa0
        made[21] = slot(&resolve_privilege_async);  // 0xa8
        made[22] = slot(&resolve_privilege_result); // 0xb0
        made[23] = slot(&token_async);              // 0xb8
        made[24] = slot(&token_size);               // 0xc0
        made[25] = slot(&token_result);             // 0xc8
        made[33] = slot(&register_event);           // 0x108 cambios del usuario
        made[34] = slot(&unregister_event);         // 0x110
        return made;
    }();
    return table.data();
}

const void* const* gamertag_table()
{
    static const std::vector<const void*> table = [] {
        std::vector<const void*> made = runtime::missing_table<4>();
        made[3] = runtime::slot(&get_gamertag);
        return made;
    }();
    return table.data();
}

const void* const* device_table()
{
    static const std::vector<const void*> table = [] {
        std::vector<const void*> made = runtime::missing_table<6>();
        made[3] = runtime::slot(&find_for_device);
        made[4] = runtime::slot(&register_event); // cambios de dispositivo asociado
        made[5] = runtime::slot(&unregister_event);
        return made;
    }();
    return table.data();
}

} // namespace

std::vector<RuntimeInterface> runtime_user_interfaces()
{
    static const RuntimeGuid provider{0x01acd177, 0x91f9, 0x4763, {0xa3, 0x8e, 0xcc, 0xbb, 0x55, 0xce, 0x32, 0xe0}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid primary{0xeb9bf948, 0x18dc, 0x4d82, {0xbb, 0xcc, 0x40, 0xe0, 0xa8, 0x09, 0xc4, 0xc0}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid gamertag_iid{0xcef4fac0, 0x7676, 0x4a94, {0xa1, 0x19, 0x4c, 0x43, 0xf9, 0xeb, 0x5b, 0x74}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid devices{0x7d824997, 0x10dc, 0x45ab, {0x86, 0xb7, 0x27, 0x37, 0x76, 0x7c, 0x0b, 0xf1}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid devices_iid{0x0cc6a956, 0xe7e1, 0x4fdf, {0x93, 0x41, 0x9d, 0x5d, 0xa6, 0x49, 0xeb, 0xc8}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeObject object{user_table(), "usuario"};
    static const RuntimeObject gamertag_object{gamertag_table(), "nombre del usuario"};
    static const RuntimeObject device_object{device_table(), "dispositivos del usuario"};
    return {
        RuntimeInterface{provider, primary, &object},
        // El juego pide con el identificador del proveedor; usa las mismas posiciones.
        RuntimeInterface{provider, provider, &object},
        RuntimeInterface{provider, gamertag_iid, &gamertag_object},
        RuntimeInterface{devices, devices_iid, &device_object},
    };
}

} // namespace lt::console
