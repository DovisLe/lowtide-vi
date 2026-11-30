// Sistema, red, pantalla y voz en el motor de juego.
//
// Sistema: identificadores de consola, de entorno (el de venta) y de dispositivo, y los
// datos de analítica. Red: como la contesta una consola sin conexión: la pila está en
// marcha (los juegos esperan a eso antes de nada) pero no llega a ningún sitio, la pista
// de conectividad no cambia y la lista de seguridad del juego, que viene del servicio,
// no se puede traer. Pantalla: HDR apagado, aplazamientos del apagado de pantalla, URI
// que no se abren y capturas que no se hacen. Voz: no hay voces instaladas y cada flujo
// es un WAVE válido sin muestras, así que la narración es muda.
// Comportamiento de cool_fox, `crates/victory-hle/src/modules/{xsystem,xnetworking,display,speech}.rs`.
#include "runtime_areas.h"

#include <algorithm>
#include <cstring>
#include <string>

namespace lt::console {

namespace {

using This = const RuntimeObject*;

// --- sistema ---------------------------------------------------------------------------------

constexpr const char* console_id = "00000000000000000000000000000000000001"; // 38 caracteres
constexpr const char* sandbox = "RETAIL";
constexpr const char* device_id = "TG93dGlkZSBWSTogZGlzcG9zaXRpdm8gc2luIHJlZCE="; // base64 de 32 bytes

HRESULT WINAPI get_console_id(This, std::size_t size, char* buffer, std::size_t* used)
{
    return runtime::put_string(console_id, size, buffer, used);
}

HRESULT WINAPI get_sandbox_id(This, std::size_t size, char* buffer, std::size_t* used)
{
    return runtime::put_string(sandbox, size, buffer, used);
}

HRESULT WINAPI get_device_id(This, std::size_t size, char* buffer, std::size_t* used)
{
    return runtime::put_string(device_id, size, buffer, used);
}

struct Version {
    std::uint16_t major;
    std::uint16_t minor;
    std::uint16_t build;
    std::uint16_t revision;
};

struct AnalyticsInfo {
    Version os;
    Version hosting_os;
    char family[64];
    char form[64];
};

// Una estructura así de grande vuelve por el búfer de quien llama, cuya dirección es
// también lo que se devuelve.
AnalyticsInfo* WINAPI analytics_info(This, AnalyticsInfo* out)
{
    AnalyticsInfo info{};
    info.os = Version{10, 0, 22000, 0};
    info.hosting_os = info.os;
    const std::string form = runtime_title().console_name;
    std::memcpy(info.family, "Xbox", 4);
    std::memcpy(info.form, form.data(), std::min(form.size(), sizeof(info.form) - 1));
    *out = info;
    return out;
}

// --- red -------------------------------------------------------------------------------------

// HRESULT_FROM_WIN32(ERROR_NETWORK_UNREACHABLE): lo que necesita el servicio.
const HRESULT unreachable = HRESULT_FROM_WIN32(ERROR_NETWORK_UNREACHABLE);
constexpr std::uint16_t udp_port = 3074; // el puerto documentado por defecto

struct ConnectivityHint {
    std::uint32_t level;
    std::uint32_t cost;
    std::uint32_t interface_type;
    bool initialized;
    bool approaching_data_limit;
    bool over_data_limit;
    bool roaming;
};

const char g_port = 0;
const char g_security = 0;

HRESULT WINAPI get_udp_port(This, std::uint16_t* out)
{
    return runtime::put(out, udp_port);
}

HRESULT WINAPI udp_port_async(This, AsyncBlock* block)
{
    return async_finished_with(block, &g_port, async_bytes(udp_port));
}

HRESULT WINAPI udp_port_result(This, AsyncBlock* block, std::uint16_t* out)
{
    return async_result(block, &g_port, out);
}

// La lista de seguridad viene del servicio: inalcanzable sin conexión.
HRESULT WINAPI security_info_async(This, const void*, AsyncBlock* block)
{
    return async_finished(block, &g_security, unreachable);
}

HRESULT WINAPI security_info_size(This, AsyncBlock* block, std::size_t* out)
{
    return async_get_result_size(block, out);
}

HRESULT WINAPI security_info_result(This, AsyncBlock* block, std::size_t size, std::size_t* used, void* buffer, const void**)
{
    return async_get_result(block, &g_security, size, buffer, used);
}

// Sin lista de seguridad no pasa ningún certificado.
HRESULT WINAPI verify_certificate(This, void*, const void*)
{
    return unreachable;
}

// Iniciada, sin conectividad (nivel 1), coste desconocido.
HRESULT WINAPI connectivity_hint(This, ConnectivityHint* out)
{
    return runtime::put(out, ConnectivityHint{1, 0, 0, true, false, false, false});
}

// La pista y el puerto no cambian nunca sin conexión: los avisos no corren.
HRESULT WINAPI register_event(This, const void*, void*, const void*, std::uint64_t* out)
{
    return runtime::put(out, runtime::token());
}

bool WINAPI unregister_event(This, std::uint64_t, bool)
{
    return true;
}

// --- pantalla --------------------------------------------------------------------------------

// 2: apagado. Se presenta en SDR, así que el juego debe dibujar en SDR.
std::uint32_t WINAPI try_enable_hdr(This, std::uint32_t, void*)
{
    return 2;
}

// Nada abre URI para el juego: no hay tienda, navegador ni aplicación de la consola.
HRESULT WINAPI launch_uri(This, const void*, const char*)
{
    return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
}

// Un aplazamiento mantiene encendida la pantalla de este equipo, como en la consola, con
// una petición de energía; el manejador es esa petición.
HRESULT WINAPI acquire_deferral(This, HANDLE* out)
{
    if (out == nullptr) {
        return E_INVALIDARG;
    }
    wchar_t reason[] = L"Aplazamiento de pantalla del juego";
    REASON_CONTEXT context{};
    context.Version = POWER_REQUEST_CONTEXT_VERSION;
    context.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
    context.Reason.SimpleReasonString = reason;
    const HANDLE request = PowerCreateRequest(&context);
    if (request == INVALID_HANDLE_VALUE) {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    if (!PowerSetRequest(request, PowerRequestDisplayRequired)) {
        const HRESULT code = HRESULT_FROM_WIN32(GetLastError());
        CloseHandle(request);
        return code;
    }
    *out = request;
    return S_OK;
}

void WINAPI close_deferral(This, HANDLE request)
{
    if (request != nullptr) {
        PowerClearRequest(request, PowerRequestDisplayRequired);
        CloseHandle(request);
    }
}

// Atajo: las capturas fallan como si no hubiera captura (el dispositivo solo escucha).
HRESULT WINAPI take_screenshot(This, const void*, void*)
{
    return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
}

// --- voz -------------------------------------------------------------------------------------

// Un WAVE de 16 kHz, mono, 16 bits, sin muestras.
constexpr std::uint8_t silence[44] = {'R', 'I', 'F', 'F', 36, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0,
    0, 1, 0, 1, 0, 0x80, 0x3e, 0, 0, 0, 0x7d, 0, 0, 2, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0, 0, 0};

// Los sintetizadores y flujos no guardan nada: sus manejadores son direcciones fijas.
const char g_synthesizer = 0;
const char g_stream = 0;

// No hay voces: el aviso no corre.
HRESULT WINAPI enumerate_voices(This, void*, const void*)
{
    return S_OK;
}

HRESULT WINAPI create_synthesizer(This, const void** out)
{
    return runtime::put(out, static_cast<const void*>(&g_synthesizer));
}

HRESULT WINAPI close_handle(This, const void*)
{
    return S_OK;
}

HRESULT WINAPI set_custom_voice(This, const void*, const char*)
{
    return S_OK;
}

HRESULT WINAPI create_stream(This, const void*, const char*, const void** out)
{
    return runtime::put(out, static_cast<const void*>(&g_stream));
}

HRESULT WINAPI stream_size(This, const void*, std::size_t* out)
{
    return runtime::put(out, sizeof(silence));
}

HRESULT WINAPI stream_data(This, const void*, std::size_t size, std::uint8_t* buffer, std::size_t* used)
{
    if (buffer == nullptr || size < sizeof(silence)) {
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }
    std::memcpy(buffer, silence, sizeof(silence));
    if (used != nullptr) {
        *used = sizeof(silence);
    }
    return S_OK;
}

template <std::size_t Count, typename Fill>
const void* const* build(Fill fill)
{
    static const std::vector<const void*> table = [&fill] {
        std::vector<const void*> made = runtime::missing_table<Count>();
        fill(made);
        return made;
    }();
    return table.data();
}

} // namespace

std::vector<RuntimeInterface> runtime_system_interfaces()
{
    using runtime::slot;
    static const RuntimeObject system_object{build<6>([](std::vector<const void*>& t) {
        t[3] = slot(&get_console_id); // 0x18
        t[4] = slot(&get_sandbox_id); // 0x20
        t[5] = slot(&get_device_id);  // 0x28
    }), "sistema"};
    static const RuntimeObject analytics_object{build<4>([](std::vector<const void*>& t) {
        t[3] = slot(&analytics_info); // 0x18
    }), "analítica"};
    static const RuntimeObject network_object{build<18>([](std::vector<const void*>& t) {
        t[3] = slot(&get_udp_port);          // 0x18
        t[4] = slot(&udp_port_async);        // 0x20
        t[5] = slot(&udp_port_result);       // 0x28
        t[6] = slot(&register_event);        // 0x30 cambio de puerto (nunca)
        t[7] = slot(&unregister_event);      // 0x38
        t[8] = slot(&security_info_async);   // 0x40
        t[9] = slot(&security_info_size);    // 0x48
        t[10] = slot(&security_info_result); // 0x50
        t[11] = slot(&security_info_async);  // 0x58 la misma, en UTF-16
        t[12] = slot(&security_info_size);   // 0x60
        t[13] = slot(&security_info_result); // 0x68
        t[14] = slot(&verify_certificate);   // 0x70
        t[15] = slot(&connectivity_hint);    // 0x78
        t[16] = slot(&register_event);       // 0x80 cambio de pista (nunca)
        t[17] = slot(&unregister_event);     // 0x88
    }), "red"};
    static const RuntimeObject hdr_object{build<5>([](std::vector<const void*>& t) {
        t[4] = slot(&try_enable_hdr); // 0x20
    }), "HDR"};
    static const RuntimeObject shell_object{build<6>([](std::vector<const void*>& t) {
        t[3] = slot(&launch_uri);       // 0x18
        t[4] = slot(&acquire_deferral); // 0x20
        t[5] = slot(&close_deferral);   // 0x28
    }), "sistema de ventanas"};
    static const RuntimeObject capture_object{build<6>([](std::vector<const void*>& t) {
        t[5] = slot(&take_screenshot); // 0x28
    }), "captura"};
    static const RuntimeObject speech_object{build<22>([](std::vector<const void*>& t) {
        t[8] = slot(&enumerate_voices);    // 0x40
        t[9] = slot(&create_synthesizer);  // 0x48
        t[10] = slot(&close_handle);       // 0x50
        t[11] = slot(&close_handle);       // 0x58 voz por defecto
        t[12] = slot(&set_custom_voice);   // 0x60
        t[13] = slot(&create_stream);      // 0x68 desde texto
        t[14] = slot(&close_handle);       // 0x70 un flujo
        t[15] = slot(&stream_size);        // 0x78
        t[16] = slot(&stream_data);        // 0x80
        t[21] = slot(&create_stream);      // 0xa8 desde SSML
    }), "accesibilidad"};

    static const RuntimeGuid system_provider{0xe349bd1a, 0xfc20, 0x4e40, {0xb9, 0x9c, 0x41, 0x78, 0xcc, 0x6b, 0x40, 0x9f}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid system_iid{0x6fd71f09, 0x7513, 0x49f0, {0x89, 0xbc, 0xbf, 0xaf, 0x5d, 0xf6, 0xf8, 0x52}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid system_iid_new{0x1861cf2e, 0xe18b, 0x4834, {0xa9, 0xf5, 0xb4, 0xa4, 0xe6, 0xef, 0xb4, 0xcf}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid analytics{0xb884675d, 0xb738, 0x4a9c, {0x81, 0x5d, 0x9a, 0x9a, 0x1e, 0x0c, 0x6c, 0x9b}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid network_provider{0x37e56907, 0x2f10, 0x41e8, {0xb7, 0x2f, 0x36, 0xed, 0xb1, 0x85, 0x33, 0x1a}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid network_iid_new{0xbf2346b2, 0x39af, 0x4658, {0xb5, 0xea, 0x44, 0x71, 0x3c, 0x7e, 0x83, 0xb3}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid hdr_provider{0x03f0fe74, 0xfdd9, 0x4e5c, {0xb6, 0x30, 0xf9, 0x33, 0x9c, 0x47, 0xac, 0xc5}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid hdr_iid{0x35f07670, 0x706e, 0x4bfb, {0x94, 0x76, 0x09, 0x07, 0x98, 0xc5, 0xeb, 0xf3}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid shell{0x1b339674, 0x328d, 0x4283, {0xa2, 0x00, 0x31, 0x71, 0xf1, 0x8d, 0x36, 0x39}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid capture_provider{0xa4f1aee2, 0x4bf1, 0x4485, {0xb0, 0x08, 0xa7, 0xc2, 0x6d, 0x52, 0xac, 0x27}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid capture_iid{0x22e672d7, 0xb4e3, 0x406c, {0xbd, 0x50, 0x8f, 0x0d, 0x25, 0x23, 0x6f, 0x9e}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid speech_provider{0x3e241977, 0x6237, 0x41e9, {0x85, 0x59, 0x10, 0x2c, 0x2d, 0x99, 0x83, 0xf1}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid speech_iid{0xd722b373, 0x8c4d, 0x4692, {0x9e, 0x51, 0xd6, 0xad, 0x9b, 0x37, 0xaa, 0x7d}}; // lt-guard: allow identificador público de interfaz
    return {
        RuntimeInterface{system_provider, system_iid, &system_object},
        RuntimeInterface{system_provider, system_iid_new, &system_object},
        RuntimeInterface{analytics, analytics, &analytics_object},
        RuntimeInterface{network_provider, network_provider, &network_object},
        RuntimeInterface{network_provider, network_iid_new, &network_object},
        RuntimeInterface{hdr_provider, hdr_iid, &hdr_object},
        RuntimeInterface{shell, shell, &shell_object},
        RuntimeInterface{capture_provider, capture_iid, &capture_object},
        RuntimeInterface{speech_provider, speech_iid, &speech_object},
    };
}

} // namespace lt::console
