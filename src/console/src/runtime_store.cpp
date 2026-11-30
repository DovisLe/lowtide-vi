// La tienda (XStore) como la contesta una consola sin conexión: la licencia del propio
// juego es local y está activa (juego completo, comprado); el usuario no tiene ningún
// complemento; lo que necesita el servicio de la tienda (catálogo, consumibles, páginas
// de compra y de producto, identificadores de colección, actualizaciones) falla con el
// error documentado de red de la tienda.
// Comportamiento de cool_fox, `crates/victory-hle/src/modules/xstore.rs`.
#include "runtime_areas.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

namespace lt::console {

namespace {

using This = const RuntimeObject*;
using Handle = const void*;

// El error documentado de «no se pudo hablar con la red de la tienda».
constexpr HRESULT network_error = static_cast<HRESULT>(0x89245301u);

// Contextos y consultas no guardan nada (las consultas siempre están vacías): sus
// manejadores son direcciones fijas. Una licencia dice si vale por su dirección.
const char g_context = 0;
const char g_query = 0;
const char g_valid = 0;
const char g_invalid = 0;

// Identifican nuestras llamadas en un bloque: una por forma de resultado.
const char g_failed = 0;
const char g_query_call = 0;
const char g_license_call = 0;
const char g_game_license = 0;

HRESULT offline(AsyncBlock* block)
{
    return async_finished(block, &g_failed, network_error);
}

// Los resultados de las llamadas que fallaron: su estado.
HRESULT WINAPI status(This, AsyncBlock* block)
{
    return async_get_status(block, false);
}

HRESULT WINAPI size_status(This, AsyncBlock* block, std::size_t*)
{
    return async_get_status(block, false);
}

HRESULT WINAPI string_status(This, AsyncBlock* block, std::size_t, char*)
{
    return async_get_status(block, false);
}

HRESULT WINAPI count_status(This, AsyncBlock* block, std::uint32_t*)
{
    return async_get_status(block, false);
}

HRESULT WINAPI array_status(This, AsyncBlock* block, std::uint32_t, void*)
{
    return async_get_status(block, false);
}

HRESULT WINAPI create_context(This, const void*, Handle* out)
{
    return runtime::put(out, static_cast<Handle>(&g_context));
}

void WINAPI close(This, Handle) {}

HRESULT WINAPI products_offline(This, Handle, std::uint32_t, std::uint32_t, AsyncBlock* block)
{
    return offline(block);
}

// El usuario no tiene complementos: una consulta vacía.
HRESULT WINAPI entitled_products_async(This, Handle, std::uint32_t, std::uint32_t, AsyncBlock* block)
{
    return async_finished_with(block, &g_query_call, async_bytes(static_cast<Handle>(&g_query)));
}

HRESULT WINAPI query_result(This, AsyncBlock* block, Handle* out)
{
    return async_result(block, &g_query_call, out);
}

// Vacía: el aviso no corre.
HRESULT WINAPI enumerate_products(This, Handle, void*, const void*)
{
    return S_OK;
}

bool WINAPI has_more_pages(This, Handle)
{
    return false;
}

HRESULT WINAPI next_page_async(This, Handle, AsyncBlock* block)
{
    return async_finished(block, &g_query_call, E_ILLEGAL_METHOD_CALL);
}

std::string package_identifier_text()
{
    char text[16];
    std::snprintf(text, sizeof(text), "%08X", runtime_title().id);
    return text;
}

HRESULT license_for(bool owned, AsyncBlock* block)
{
    const Handle license = owned ? static_cast<Handle>(&g_valid) : static_cast<Handle>(&g_invalid);
    return async_finished_with(block, &g_license_call, async_bytes(license));
}

// Solo está instalado el paquete del juego: solo su licencia vale.
HRESULT WINAPI license_for_package_async(This, Handle, const char* package, AsyncBlock* block)
{
    return license_for(package != nullptr && package_identifier_text() == package, block);
}

// El usuario no tiene duraderos: sus licencias no valen.
HRESULT WINAPI license_for_durables_async(This, Handle, const char*, AsyncBlock* block)
{
    return license_for(false, block);
}

HRESULT WINAPI license_result(This, AsyncBlock* block, Handle* out)
{
    return async_result(block, &g_license_call, out);
}

bool WINAPI is_license_valid(This, Handle license)
{
    return license == &g_valid;
}

// La licencia del juego, con la forma de la interfaz pública.
struct GameLicense {
    char sku_store_id[18];
    bool is_active;
    bool is_trial_owned_by_this_user;
    bool is_disc_license;
    bool is_trial;
    std::uint32_t trial_seconds_remaining;
    char trial_unique_id[64];
    std::int64_t expiration;
};

// Completa y activa para la primera referencia de la tienda (`<id>/0010`), sin prueba
// y sin caducidad.
HRESULT WINAPI game_license_async(This, Handle, AsyncBlock* block)
{
    GameLicense license{};
    const std::string sku = runtime_title().store_id + "/0010";
    std::memcpy(license.sku_store_id, sku.data(), std::min(sku.size(), sizeof(license.sku_store_id) - 1));
    license.is_active = true;
    return async_finished_with(block, &g_game_license, async_bytes(license));
}

HRESULT WINAPI game_license_result(This, AsyncBlock* block, GameLicense* out)
{
    return async_result(block, &g_game_license, out);
}

HRESULT WINAPI consumable_balance_async(This, Handle, const char*, AsyncBlock* block)
{
    return offline(block);
}

HRESULT WINAPI report_fulfillment_async(This, Handle, const char*, std::uint32_t, const void*, AsyncBlock* block)
{
    return offline(block);
}

// Identificadores de colección y de compra por igual.
HRESULT WINAPI user_id_async(This, Handle, const char*, const char*, AsyncBlock* block)
{
    return offline(block);
}

HRESULT WINAPI purchase_ui_async(This, Handle, const char*, const char*, const char*, AsyncBlock* block)
{
    return offline(block);
}

HRESULT WINAPI product_page_ui_async(This, Handle, const char*, AsyncBlock* block)
{
    return offline(block);
}

HRESULT WINAPI redeem_ui_async(This, Handle, const char*, const char* const*, std::size_t, bool, AsyncBlock* block)
{
    return offline(block);
}

HRESULT WINAPI updates_async(This, Handle, AsyncBlock* block)
{
    return offline(block);
}

// Instalar actualizaciones o paquetes por identificador por igual.
HRESULT WINAPI install_async(This, Handle, const char* const*, std::size_t, AsyncBlock* block)
{
    return offline(block);
}

// El identificador de tienda del juego es su instalación; nada más está instalado.
HRESULT WINAPI package_identifier(This, const char* store_id, std::size_t size, char* buffer)
{
    const std::string own = runtime_title().store_id;
    if (store_id == nullptr || own.empty() || own != store_id) {
        return E_INVALIDARG;
    }
    return runtime::put_string(package_identifier_text().c_str(), size, buffer, nullptr);
}

// Las licencias no cambian sin conexión: los avisos no corren.
HRESULT WINAPI register_event(This, Handle, const void*, void*, const void*, std::uint64_t* out)
{
    return runtime::put(out, runtime::token());
}

bool WINAPI unregister_event(This, Handle, std::uint64_t, bool)
{
    return true;
}

const void* const* store_table()
{
    using runtime::slot;
    static const std::vector<const void*> table = [] {
        std::vector<const void*> t = runtime::missing_table<77>();
        t[3] = slot(&create_context);              // 0x18
        t[4] = slot(&close);                       // 0x20
        t[5] = slot(&products_offline);            // 0x28 productos asociados
        t[6] = slot(&query_result);                // 0x30
        t[9] = slot(&entitled_products_async);     // 0x48
        t[10] = slot(&query_result);               // 0x50
        t[15] = slot(&enumerate_products);         // 0x78
        t[16] = slot(&has_more_pages);             // 0x80
        t[17] = slot(&next_page_async);            // 0x88
        t[18] = slot(&query_result);               // 0x90
        t[19] = slot(&close);                      // 0x98 una consulta
        t[20] = slot(&license_for_package_async);  // 0xa0
        t[21] = slot(&license_result);             // 0xa8
        t[22] = slot(&is_license_valid);           // 0xb0
        t[23] = slot(&close);                      // 0xb8 una licencia
        t[28] = slot(&game_license_async);         // 0xe0
        t[29] = slot(&game_license_result);        // 0xe8
        t[33] = slot(&consumable_balance_async);   // 0x108
        t[34] = slot(&count_status);               // 0x110
        t[35] = slot(&report_fulfillment_async);   // 0x118
        t[36] = slot(&count_status);               // 0x120
        t[37] = slot(&user_id_async);              // 0x128 colecciones
        t[38] = slot(&size_status);                // 0x130
        t[39] = slot(&string_status);              // 0x138
        t[40] = slot(&user_id_async);              // 0x140 compras
        t[41] = slot(&size_status);                // 0x148
        t[42] = slot(&string_status);              // 0x150
        t[49] = slot(&purchase_ui_async);          // 0x188
        t[50] = slot(&status);                     // 0x190
        t[53] = slot(&redeem_ui_async);            // 0x1a8
        t[54] = slot(&status);                     // 0x1b0
        t[55] = slot(&updates_async);              // 0x1b8
        t[56] = slot(&count_status);               // 0x1c0
        t[57] = slot(&array_status);               // 0x1c8
        t[60] = slot(&install_async);              // 0x1e0 actualizaciones
        t[61] = slot(&status);                     // 0x1e8
        t[62] = slot(&install_async);              // 0x1f0 paquetes por identificador
        t[63] = slot(&count_status);               // 0x1f8
        t[64] = slot(&array_status);               // 0x200
        t[65] = slot(&package_identifier);         // 0x208
        t[66] = slot(&register_event);             // 0x210 licencia del juego cambiada
        t[67] = slot(&unregister_event);           // 0x218
        t[68] = slot(&register_event);             // 0x220 licencia de paquete perdida
        t[69] = slot(&unregister_event);           // 0x228
        t[71] = slot(&license_for_durables_async); // 0x238
        t[72] = slot(&license_result);             // 0x240
        t[75] = slot(&product_page_ui_async);      // 0x258
        t[76] = slot(&status);                     // 0x260
        return t;
    }();
    return table.data();
}

} // namespace

std::vector<RuntimeInterface> runtime_store_interfaces()
{
    static const RuntimeGuid provider{0x0dd112ac, 0x7c24, 0x448c, {0xb9, 0x2b, 0x39, 0x60, 0xfb, 0x5b, 0xd3, 0x0c}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid iid{0xb09d803c, 0x2414, 0x4a05, {0x82, 0xc6, 0x66, 0xdf, 0xdc, 0x9e, 0x9a, 0x44}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid durables_iid{0x2d42fea5, 0xe71d, 0x4b76, {0x97, 0xcd, 0xc5, 0x0a, 0xfb, 0xb3, 0xae, 0x5d}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeObject object{store_table(), "tienda"};
    return {
        RuntimeInterface{provider, iid, &object},
        RuntimeInterface{provider, durables_iid, &object},
    };
}

} // namespace lt::console
