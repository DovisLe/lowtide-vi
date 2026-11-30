// Lo del juego en el motor: su identificador (de su manifiesto), qué áreas del motor hay,
// invitaciones y sucesos (sin conexión no llega ninguna invitación y los sucesos no van a
// ningún sitio), su paquete (instalado entero y listo, sin ningún otro) y el
// almacenamiento local persistente (una carpeta de este equipo, que el juego ve como una
// unidad, con la cuota de su manifiesto).
// Comportamiento de cool_fox, `crates/victory-hle/src/modules/{xgame,xpackage,storage}.rs`.
#include "runtime_areas.h"

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <mutex>

namespace lt::console {

namespace {

namespace fs = std::filesystem;
using This = const RuntimeObject*;

std::atomic<unsigned long long> g_events_written{0};

// --- el juego --------------------------------------------------------------------------------

HRESULT WINAPI title_id(This, std::uint32_t* out)
{
    return runtime::put(out, runtime_title().id);
}

// Como está documentado: el juego acaba y empieza otro en un proceso nuevo; no vuelve.
// Atajo: aquí no se lanza nada; el hilo que lo pide se queda parado.
void WINAPI launch_new_game(This, const char*, const char*, const void*)
{
    Sleep(INFINITE);
}

// Áreas del motor por número, en el orden de la lista pública, que hay aquí: accesibilidad
// (0), captura (1), llamadas asíncronas (2, 3), pantalla (4), juego (5), invitaciones (6),
// guardados (7), interfaz del sistema (8), lanzador (9), red (10), paquetes (11),
// almacenamiento local (12), voz (13), tienda (14), sistema (15), colas (16), usuarios
// (18), informes de error (19), sucesos (20). Ni hilos (17) ni juego en la nube (21).
bool WINAPI is_feature_available(This, std::uint32_t feature)
{
    return feature <= 20 && feature != 17;
}

// Nada provoca estos sucesos sin conexión: el aviso no corre nunca.
HRESULT WINAPI register_event(This, const void*, void*, const void*, std::uint64_t* out)
{
    return runtime::put(out, runtime::token());
}

bool WINAPI unregister_event(This, std::uint64_t, bool)
{
    return true;
}

// Se aceptan y se tiran.
HRESULT WINAPI write_event(This, const void*, const char*, const char*, const char*, const char*, const char*)
{
    g_events_written.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}

// --- el paquete ------------------------------------------------------------------------------

// El error documentado de «no se pudo resolver un identificador para el paquete».
constexpr HRESULT no_package = static_cast<HRESULT>(0x89245208u);

// El identificador de nuestra instalación: el del juego en hexadecimal (el juego lo
// guarda en 33 bytes y nos lo devuelve).
std::string identifier()
{
    char text[16];
    std::snprintf(text, sizeof(text), "%08X", runtime_title().id);
    return text;
}

bool is_ours(const char* id)
{
    return id != nullptr && identifier() == id;
}

// Bytes de la carpeta del paquete, contados una vez.
std::uint64_t package_bytes()
{
    static std::once_flag once;
    static std::uint64_t bytes = 0;
    std::call_once(once, [] {
        std::error_code code;
        const fs::path folder = runtime_title().package_folder;
        if (folder.empty()) {
            return;
        }
        for (fs::recursive_directory_iterator it(folder, code), end; !code && it != end; it.increment(code)) {
            if (it->is_regular_file(code)) {
                bytes += it->file_size(code);
            }
        }
    });
    return bytes;
}

// Todos los vigilantes de instalación miran la misma instalación acabada: su manejador es
// una dirección fija.
const char g_monitor = 0;

HRESULT WINAPI current_identifier(This, std::size_t size, char* buffer)
{
    return runtime::put_string(identifier().c_str(), size, buffer, nullptr);
}

bool WINAPI is_packaged(This)
{
    return true;
}

HRESULT WINAPI create_monitor(This, const char* id, std::uint32_t, const void*, std::uint32_t, const void*, const void** out)
{
    if (!is_ours(id)) {
        return no_package;
    }
    return runtime::put(out, static_cast<const void*>(&g_monitor));
}

void WINAPI close_monitor(This, const void*) {}

struct Progress {
    std::uint64_t total_bytes;
    std::uint64_t installed_bytes;
    std::uint64_t launch_bytes;
    bool launchable;
    bool completed;
};

void WINAPI progress(This, const void*, Progress* out)
{
    const std::uint64_t bytes = package_bytes();
    runtime::put(out, Progress{bytes, bytes, bytes, true, true});
}

// La instalación está acabada: el progreso no cambia nunca.
HRESULT WINAPI register_progress(This, const void*, void*, const void*, std::uint64_t* out)
{
    return runtime::put(out, runtime::token());
}

bool WINAPI unregister_progress(This, const void*, std::uint64_t, bool)
{
    return true;
}

// 0: listo. Atajo: todo selector cuenta como instalado, también los que el paquete no
// tiene (la consola los contesta con un error de selector no válido).
HRESULT WINAPI find_availability(This, const char* id, std::uint32_t, const void*, std::uint32_t* out)
{
    if (!is_ours(id)) {
        return no_package;
    }
    return runtime::put(out, 0u);
}

HRESULT WINAPI change_order(This, const char* id, std::uint32_t, const void*)
{
    return is_ours(id) ? S_OK : no_package;
}

const char g_install = 0;
const char g_mount = 0;

// Todo está instalado: acaba en el acto y el resultado es un vigilante.
HRESULT WINAPI install_chunks_async(This, const char* id, std::uint32_t, const void*, std::uint32_t, bool, AsyncBlock* block)
{
    if (!is_ours(id)) {
        return async_finished(block, &g_install, no_package);
    }
    return async_finished_with(block, &g_install, async_bytes(static_cast<const void*>(&g_monitor)));
}

HRESULT WINAPI install_chunks_result(This, AsyncBlock* block, const void** out)
{
    return async_result(block, &g_install, out);
}

// Nada que descargar.
HRESULT WINAPI estimate_download(This, const char* id, std::uint32_t, const void*, std::uint64_t* bytes, bool* confirm)
{
    if (!is_ours(id)) {
        return no_package;
    }
    if (confirm != nullptr) {
        *confirm = false;
    }
    return runtime::put(bytes, std::uint64_t{0});
}

// Atajo: se acepta pero no se quita nada (la carpeta del juego es de solo lectura), así
// que las partes siguen listas.
HRESULT WINAPI uninstall_chunks(This, const char* id, std::uint32_t, const void*)
{
    return is_ours(id) ? S_OK : no_package;
}

// Los manejadores de montaje solo salen de montar otro paquete, y no hay ninguno.
HRESULT WINAPI mount_path(This, const void*, std::size_t, char*)
{
    return E_INVALIDARG;
}

void WINAPI close_mount(This, const void*) {}

// Así solo se quitan otros paquetes, y no hay ninguno instalado.
bool WINAPI uninstall_package(This, const char*)
{
    return false;
}

HRESULT WINAPI mount_async(This, const char*, AsyncBlock* block)
{
    return async_finished(block, &g_mount, no_package);
}

HRESULT WINAPI mount_result(This, AsyncBlock* block, const void** out)
{
    return async_result(block, &g_mount, out);
}

// No hay paquetes de contenido. Atajo: la clase juego (0) tampoco da esta instalación.
HRESULT WINAPI enumerate(This, std::uint32_t, std::uint32_t, void*, const void*)
{
    return S_OK;
}

// --- el almacenamiento local persistente -----------------------------------------------------

// La ruta que se da al juego: la raíz de su unidad. En la consola el almacenamiento es
// una unidad propia y los juegos cuentan con ello.
std::string storage_root()
{
    const RuntimeTitle title = runtime_title();
    if (title.storage_folder.empty()) {
        return {};
    }
    std::string root(1, static_cast<char>(title.storage_drive));
    root += ":";
    root += '\\';
    return root;
}

HRESULT WINAPI path_size(This, std::size_t* out)
{
    const std::string root = storage_root();
    if (root.empty()) {
        return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
    }
    return runtime::put(out, root.size() + 1);
}

// Un búfer corto falla con E_FAIL, el resultado documentado en la consola.
HRESULT WINAPI path(This, std::size_t size, char* buffer, std::size_t* used)
{
    const std::string root = storage_root();
    if (root.empty()) {
        return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
    }
    if (size <= root.size()) {
        return E_FAIL;
    }
    return runtime::put_string(root.c_str(), size, buffer, used);
}

struct SpaceInfo {
    std::uint64_t available_free; // lo que se puede escribir ya
    std::uint64_t total_free;     // lo que queda de la cuota
    std::uint64_t used;
    std::uint64_t total;          // la cuota
};

SpaceInfo space()
{
    const RuntimeTitle title = runtime_title();
    std::uint64_t used = 0;
    std::error_code code;
    if (!title.storage_folder.empty()) {
        for (fs::recursive_directory_iterator it(title.storage_folder, code), end; !code && it != end; it.increment(code)) {
            if (it->is_regular_file(code)) {
                used += it->file_size(code);
            }
        }
    }
    const std::uint64_t free = title.storage_bytes > used ? title.storage_bytes - used : 0;
    ULARGE_INTEGER disk{};
    std::uint64_t available = free;
    if (!title.storage_folder.empty() && GetDiskFreeSpaceExW(title.storage_folder.c_str(), &disk, nullptr, nullptr)) {
        available = std::min<std::uint64_t>(free, disk.QuadPart);
    }
    return SpaceInfo{available, free, used, title.storage_bytes};
}

HRESULT WINAPI space_info(This, SpaceInfo* out)
{
    return runtime::put(out, space());
}

const char g_prompt = 0;

// No hay nadie a quien preguntar: concedido si la cuota tiene sitio, si no, rechazado.
HRESULT WINAPI prompt_for_space(This, std::uint64_t bytes, AsyncBlock* block)
{
    return async_finished(block, &g_prompt, bytes <= space().total_free ? S_OK : E_ABORT);
}

HRESULT WINAPI prompt_result(This, AsyncBlock* block)
{
    return async_get_result(block, &g_prompt, 0, nullptr, nullptr);
}

// --- tablas ----------------------------------------------------------------------------------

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

std::vector<RuntimeInterface> runtime_title_interfaces()
{
    using runtime::slot;
    static const RuntimeObject title_object{build<5>([](std::vector<const void*>& t) {
        t[3] = slot(&title_id);        // 0x18
        t[4] = slot(&launch_new_game); // 0x20
    }), "juego"};
    static const RuntimeObject features_object{build<4>([](std::vector<const void*>& t) {
        t[3] = slot(&is_feature_available); // 0x18
    }), "áreas disponibles"};
    static const RuntimeObject invites_object{build<5>([](std::vector<const void*>& t) {
        t[3] = slot(&register_event);   // 0x18
        t[4] = slot(&unregister_event); // 0x20
    }), "invitaciones"};
    static const RuntimeObject events_object{build<4>([](std::vector<const void*>& t) {
        t[3] = slot(&write_event); // 0x18
    }), "sucesos"};
    static const RuntimeObject package_object{build<40>([](std::vector<const void*>& t) {
        t[3] = slot(&current_identifier);     // 0x18
        t[4] = slot(&is_packaged);            // 0x20
        t[5] = slot(&create_monitor);         // 0x28
        t[6] = slot(&close_monitor);          // 0x30
        t[7] = slot(&progress);               // 0x38
        t[9] = slot(&register_progress);      // 0x48
        t[10] = slot(&unregister_progress);   // 0x50
        t[12] = slot(&find_availability);     // 0x60
        t[14] = slot(&change_order);          // 0x70
        t[16] = slot(&install_chunks_async);  // 0x80
        t[17] = slot(&install_chunks_result); // 0x88
        t[18] = slot(&estimate_download);     // 0x90
        t[19] = slot(&uninstall_chunks);      // 0x98
        t[25] = slot(&mount_path);            // 0xc8
        t[26] = slot(&close_mount);           // 0xd0
        t[34] = slot(&uninstall_package);     // 0x110
        t[37] = slot(&mount_async);           // 0x128
        t[38] = slot(&mount_result);          // 0x130
        t[39] = slot(&enumerate);             // 0x138
    }), "paquete"};
    static const RuntimeObject storage_object{build<8>([](std::vector<const void*>& t) {
        t[3] = slot(&path_size);        // 0x18
        t[4] = slot(&path);             // 0x20
        t[5] = slot(&space_info);       // 0x28
        t[6] = slot(&prompt_for_space); // 0x30
        t[7] = slot(&prompt_result);    // 0x38
    }), "almacenamiento local"};

    static const RuntimeGuid title_provider{0x973a344e, 0x24bf, 0x4d0f, {0x84, 0x57, 0x56, 0xc5, 0x34, 0x89, 0x2b, 0x29}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid title_iid{0x2549f142, 0x6419, 0x4a06, {0x97, 0xb5, 0x93, 0x1a, 0xab, 0x7c, 0x2f, 0x34}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid features{0x8836fe87, 0xedb9, 0x4fe3, {0x8d, 0xad, 0x05, 0xf0, 0xd2, 0xcd, 0x5b, 0x40}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid invites{0x0651aae2, 0x4012, 0x4077, {0xbf, 0x84, 0x8b, 0x90, 0x97, 0x09, 0x0e, 0x2c}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid events{0xbbfbdcc7, 0xbfe7, 0x409b, {0xa5, 0xca, 0xed, 0xf0, 0x54, 0x96, 0x0b, 0x4d}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid package_provider{0xaf406016, 0xe850, 0x4aa8, {0xa8, 0x8d, 0x2f, 0x3d, 0xcb, 0x9d, 0xac, 0x7e}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid package_iid{0x0b9d556e, 0xab70, 0x43f4, {0xba, 0xa0, 0x99, 0x99, 0xac, 0x4c, 0xb0, 0x40}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid storage_provider{0xf4faf4d4, 0x2d04, 0x4fce, {0xb3, 0xe0, 0x47, 0x4a, 0x71, 0x3a, 0x3e, 0x84}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid storage_iid{0xd29411df, 0x0794, 0x4553, {0x8b, 0x27, 0x95, 0xfc, 0x02, 0xd0, 0xf7, 0x5d}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid storage_iid_new{0x41a4e10c, 0x5a7e, 0x41d9, {0x8c, 0x37, 0x37, 0xbd, 0xe6, 0x2a, 0x07, 0xd6}}; // lt-guard: allow identificador público de interfaz
    return {
        RuntimeInterface{title_provider, title_iid, &title_object},
        RuntimeInterface{features, features, &features_object},
        RuntimeInterface{invites, invites, &invites_object},
        RuntimeInterface{events, events, &events_object},
        RuntimeInterface{package_provider, package_iid, &package_object},
        RuntimeInterface{storage_provider, storage_iid, &storage_object},
        RuntimeInterface{storage_provider, storage_iid_new, &storage_object},
    };
}

} // namespace lt::console
