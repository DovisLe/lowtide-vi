// Guardados (XGameSave): los del usuario, en este equipo dentro de lo que escribe el
// juego, junto al almacenamiento local. Un proveedor es una carpeta por usuario y
// configuración de servicio; un contenedor, una carpeta dentro.
//
// Una actualización es todo o nada, como está documentado: cada una escribe una versión
// nueva entera del contenedor (`v<N>.new`, con los datos sin cambiar enlazados desde la
// versión anterior), la lleva al disco, y un solo cambio de nombre de carpeta la da por
// buena (`v<N>`); la versión más alta es el contenedor. Un corte deja la versión vieja o
// la nueva, nunca una mezcla; lo que sobre se quita al verlo. Borrar un contenedor lo
// aparta primero con otro nombre.
//
// Los nombres son exactos: el `manifest` de cada versión guarda el nombre del
// contenedor, el visible y los de sus datos (el dato `i` es el fichero `i`), así que ni
// mayúsculas ni caracteres prohibidos llegan nunca a un nombre de fichero. La carpeta de
// un contenedor es su nombre hecho seguro (y acortado) y un resumen del nombre exacto.
// Sin conexión no hay copia en la nube: nada necesita sincronizarse.
// Comportamiento de cool_fox, `crates/victory-hle/src/modules/xgamesave.rs`.
// Atajo: no se convierte la disposición antigua de cool_fox (aquí no hay guardados viejos).
#include "runtime_areas.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>

namespace lt::console {

namespace {

namespace fs = std::filesystem;
using This = const RuntimeObject*;

// Los errores de la interfaz pública.
constexpr HRESULT save_error_base = static_cast<HRESULT>(0x80830000u);
constexpr HRESULT invalid_container_name = save_error_base + 1;
constexpr HRESULT no_access = save_error_base + 2;
constexpr HRESULT out_of_local_storage = save_error_base + 3;
constexpr HRESULT update_too_big = save_error_base + 5;
constexpr HRESULT quota_exceeded = save_error_base + 6;
constexpr HRESULT buffer_too_small = save_error_base + 7;
constexpr HRESULT blob_not_found = save_error_base + 8;

constexpr std::uint64_t quota = std::uint64_t{256} << 20; // por usuario y juego
constexpr std::size_t max_update = std::size_t{16} << 20;  // lo que puede escribir una actualización
constexpr const char* manifest_name = "manifest";
constexpr std::size_t readable = 100;
constexpr std::uint64_t xuid = (std::uint64_t{9} << 48) | 1; // el del único usuario

// Toda operación de guardados, para que ninguna vea la versión a medias de otra.
std::recursive_mutex g_saves;

// Letras, cifras, `-` y `_` se quedan; cualquier otro byte pasa a `%XX`. Sin puntos.
std::string file_name(const std::string& name)
{
    std::string out;
    for (const unsigned char byte : name) {
        if ((byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') || (byte >= '0' && byte <= '9') || byte == '-' ||
            byte == '_') {
            out.push_back(static_cast<char>(byte));
        } else {
            char text[4];
            std::snprintf(text, sizeof(text), "%%%02X", byte);
            out += text;
        }
    }
    return out;
}

// La carpeta del contenedor: su nombre seguro, acortado, `~` y un resumen del nombre
// exacto (FNV-1a de 64 bits).
fs::path container_dir(const fs::path& root, const std::string& name)
{
    std::uint64_t hash = 14695981039346656037ull;
    for (const unsigned char byte : name) {
        hash = (hash ^ byte) * 1099511628211ull;
    }
    std::string shown = file_name(name);
    shown.resize(std::min(shown.size(), readable));
    char text[24];
    std::snprintf(text, sizeof(text), "~%016llx", static_cast<unsigned long long>(hash));
    return root / (shown + text);
}

// Como está documentado: la parte de ruta (hasta la última `/`) letras, cifras, `_` y
// `/`; la de fichero letras, cifras, `_`, `.` y `-`, no vacía, sin acabar en `.` y sin
// `..`; 256 caracteres como mucho.
bool valid_container(const std::string& name)
{
    const std::size_t slash = name.rfind('/');
    const std::string path = slash == std::string::npos ? std::string() : name.substr(0, slash);
    const std::string file = slash == std::string::npos ? name : name.substr(slash + 1);
    const auto alnum = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
    return name.size() <= 256 &&
        std::all_of(path.begin(), path.end(), [&](char c) { return alnum(c) || c == '_' || c == '/'; }) && !file.empty() &&
        file.back() != '.' && file.find("..") == std::string::npos &&
        std::all_of(file.begin(), file.end(), [&](char c) { return alnum(c) || c == '_' || c == '.' || c == '-'; });
}

std::optional<std::vector<std::uint8_t>> read_file(const fs::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return std::nullopt;
    }
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

// Escribe y lleva al disco.
bool write_file(const fs::path& path, const std::uint8_t* data, std::size_t size)
{
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    std::size_t done = 0;
    bool ok = true;
    while (ok && done < size) {
        DWORD wrote = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - done, 1u << 30));
        ok = WriteFile(file, data + done, chunk, &wrote, nullptr) != 0;
        done += wrote;
    }
    ok = ok && FlushFileBuffers(file) != 0;
    CloseHandle(file);
    return ok;
}

// El manifiesto: cadenas con su longitud delante (u32): contenedor, visible, datos.
std::vector<std::uint8_t> manifest(const std::string& name, const std::string& display, const std::vector<std::string>& blobs)
{
    std::vector<std::uint8_t> out;
    const auto add = [&out](const std::string& text) {
        const auto length = static_cast<std::uint32_t>(text.size());
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(&length);
        out.insert(out.end(), bytes, bytes + 4);
        out.insert(out.end(), text.begin(), text.end());
    };
    add(name);
    add(display);
    for (const std::string& blob : blobs) {
        add(blob);
    }
    return out;
}

std::optional<std::vector<std::string>> parse_manifest(const std::vector<std::uint8_t>& bytes)
{
    std::vector<std::string> out;
    std::size_t at = 0;
    while (at < bytes.size()) {
        if (at + 4 > bytes.size()) {
            return std::nullopt;
        }
        std::uint32_t length = 0;
        std::memcpy(&length, bytes.data() + at, 4);
        at += 4;
        if (at + length > bytes.size()) {
            return std::nullopt;
        }
        out.emplace_back(reinterpret_cast<const char*>(bytes.data() + at), length);
        at += length;
    }
    if (out.size() < 2) {
        return std::nullopt;
    }
    return out;
}

// El número de una carpeta de versión tal como la nombra `commit` (`v1`, `v2`...).
std::optional<std::uint64_t> version_number(const std::string& file)
{
    if (file.size() < 2 || file[0] != 'v' || file[1] == '0') {
        return std::nullopt;
    }
    std::uint64_t number = 0;
    for (std::size_t i = 1; i < file.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(file[i]))) {
            return std::nullopt;
        }
        number = number * 10 + static_cast<std::uint64_t>(file[i] - '0');
    }
    return number;
}

struct Version {
    fs::path dir;
    std::uint64_t highest = 0; // el número más alto que hay en la carpeta
    std::string name;
    std::string display;
    std::vector<std::string> blobs;

    fs::path blob(std::size_t index) const { return dir / std::to_string(index); }

    std::vector<std::pair<std::string, std::uint64_t>> sizes() const
    {
        std::vector<std::pair<std::string, std::uint64_t>> out;
        for (std::size_t i = 0; i < blobs.size(); ++i) {
            std::error_code code;
            const std::uintmax_t size = fs::file_size(blob(i), code);
            out.emplace_back(blobs[i], code ? 0 : static_cast<std::uint64_t>(size));
        }
        return out;
    }

    std::uint64_t total() const
    {
        std::uint64_t sum = 0;
        for (const auto& [blob_name, size] : sizes()) {
            sum += size;
        }
        return sum;
    }
};

// La versión más nueva legible del contenedor, si hay. Quita lo que dejó un corte:
// versiones a medias y versiones más viejas que esa. Falso en `ok` si hay versiones y
// ninguna se lee (se dejan todas).
std::optional<Version> current(const fs::path& dir, bool& ok)
{
    ok = true;
    std::vector<std::uint64_t> committed;
    std::uint64_t highest = 0;
    std::error_code code;
    for (fs::directory_iterator it(dir, code), end; !code && it != end; it.increment(code)) {
        const std::string file = it->path().filename().string();
        if (file.size() > 4 && file.compare(file.size() - 4, 4, ".new") == 0) {
            fs::remove_all(it->path(), code);
            code.clear();
        } else if (const std::optional<std::uint64_t> number = version_number(file)) {
            highest = std::max(highest, *number);
            if (it->is_directory(code)) {
                committed.push_back(*number);
            }
        }
    }
    std::sort(committed.rbegin(), committed.rend());
    for (std::size_t at = 0; at < committed.size(); ++at) {
        const fs::path version = dir / ("v" + std::to_string(committed[at]));
        const std::optional<std::vector<std::uint8_t>> bytes = read_file(version / manifest_name);
        const std::optional<std::vector<std::string>> names = bytes ? parse_manifest(*bytes) : std::nullopt;
        if (!names) {
            continue;
        }
        for (std::size_t old = at + 1; old < committed.size(); ++old) {
            fs::remove_all(dir / ("v" + std::to_string(committed[old])), code);
        }
        Version found;
        found.dir = version;
        found.highest = highest;
        found.name = (*names)[0];
        found.display = (*names)[1];
        found.blobs.assign(names->begin() + 2, names->end());
        return found;
    }
    ok = committed.empty();
    return std::nullopt;
}

// La versión del contenedor `name`; ninguna si no existe o es otro nombre con el mismo
// resumen.
std::optional<Version> current_named(const fs::path& dir, const std::string& name, bool& ok)
{
    std::optional<Version> found = current(dir, ok);
    if (found && found->name != name) {
        return std::nullopt;
    }
    return found;
}

// Un dato de una versión nueva: datos nuevos, o el fichero de la versión anterior.
struct Source {
    std::string name;
    const std::vector<std::uint8_t>* data = nullptr;
    fs::path kept;
};

// Escribe la versión `number` del contenedor y la da por buena.
bool commit(const fs::path& dir, std::uint64_t number, const std::string& name, const std::string& display,
    const std::vector<Source>& blobs)
{
    std::error_code code;
    const fs::path staged = dir / ("v" + std::to_string(number) + ".new");
    fs::remove_all(staged, code);
    if (!fs::create_directories(staged, code) && code) {
        return false;
    }
    std::vector<std::string> names;
    for (std::size_t i = 0; i < blobs.size(); ++i) {
        const fs::path path = staged / std::to_string(i);
        if (blobs[i].data != nullptr) {
            if (!write_file(path, blobs[i].data->data(), blobs[i].data->size())) {
                return false;
            }
        } else {
            // Los ficheros nunca cambian en su sitio: compartir uno es seguro.
            fs::create_hard_link(blobs[i].kept, path, code);
            if (code) {
                code.clear();
                const std::optional<std::vector<std::uint8_t>> copy = read_file(blobs[i].kept);
                if (!copy || !write_file(path, copy->data(), copy->size())) {
                    return false;
                }
            }
        }
        names.push_back(blobs[i].name);
    }
    const std::vector<std::uint8_t> bytes = manifest(name, display, names);
    if (!write_file(staged / manifest_name, bytes.data(), bytes.size())) {
        return false;
    }
    fs::rename(staged, dir / ("v" + std::to_string(number)), code);
    return !code;
}

// Los contenedores de un proveedor, por nombre exacto.
std::vector<std::pair<std::string, fs::path>> containers(const fs::path& root)
{
    std::vector<std::pair<std::string, fs::path>> out;
    std::error_code code;
    for (fs::directory_iterator it(root, code), end; !code && it != end; it.increment(code)) {
        if (!it->is_directory(code)) {
            continue;
        }
        const std::string file = it->path().filename().string();
        if (file.size() > 5 && file.compare(file.size() - 5, 5, ".gone") == 0) {
            std::error_code ignored;
            fs::remove_all(it->path(), ignored);
        } else if (file.find('~') != std::string::npos) {
            bool ok = true;
            if (std::optional<Version> version = current(it->path(), ok)) {
                out.emplace_back(version->name, it->path());
            }
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::uint64_t used_bytes(const fs::path& root)
{
    std::uint64_t used = 0;
    for (const auto& [name, dir] : containers(root)) {
        bool ok = true;
        if (std::optional<Version> version = current_named(dir, name, ok)) {
            used += version->total();
        }
    }
    return used;
}

std::uint64_t disk_free(const fs::path& path)
{
    ULARGE_INTEGER free{};
    return GetDiskFreeSpaceExW(path.c_str(), &free, nullptr, nullptr) ? free.QuadPart : UINT64_MAX;
}

// La cuota que queda, o menos si el disco de este equipo está más lleno.
std::uint64_t remaining(const fs::path& root)
{
    const std::uint64_t used = used_bytes(root);
    return std::min(quota > used ? quota - used : 0, disk_free(root));
}

struct Provider {
    fs::path root;
};

struct Container {
    std::string name;
    fs::path dir;
};

struct Change {
    std::string name;
    bool remove = false;
    std::vector<std::uint8_t> data;
};

struct Update {
    std::string name;
    fs::path dir;
    std::optional<std::string> display;
    std::vector<Change> changes; // escrituras y borrados, por orden
};

// Aplica la actualización como una versión nueva del contenedor.
HRESULT submit(const Update& update)
{
    const std::lock_guard<std::recursive_mutex> lock(g_saves);
    bool ok = true;
    std::optional<Version> existing = current(update.dir, ok);
    if (!ok) {
        return no_access;
    }
    if (existing && existing->name != update.name) {
        return no_access; // otro contenedor con el mismo resumen: nunca se mezclan
    }
    std::vector<Source> blobs;
    if (existing) {
        for (std::size_t i = 0; i < existing->blobs.size(); ++i) {
            blobs.push_back(Source{existing->blobs[i], nullptr, existing->blob(i)});
        }
    }
    for (const Change& change : update.changes) {
        std::erase_if(blobs, [&change](const Source& one) { return one.name == change.name; });
        if (!change.remove) {
            blobs.push_back(Source{change.name, &change.data, {}});
        }
    }
    std::sort(blobs.begin(), blobs.end(), [](const Source& a, const Source& b) { return a.name < b.name; });
    std::size_t written = 0;
    for (const Source& one : blobs) {
        written += one.data != nullptr ? one.data->size() : 0;
    }
    if (written > max_update) {
        return update_too_big;
    }
    std::uint64_t replaced = 0;
    if (existing) {
        for (const auto& [blob_name, size] : existing->sizes()) {
            if (std::any_of(update.changes.begin(), update.changes.end(),
                    [&blob_name](const Change& change) { return change.name == blob_name; })) {
                replaced += size;
            }
        }
    }
    const fs::path root = update.dir.parent_path();
    const std::uint64_t used = used_bytes(root);
    const std::uint64_t room = (quota > used ? quota - used : 0) + replaced;
    if (written > room) {
        return quota_exceeded;
    }
    if (written > disk_free(root)) {
        return out_of_local_storage;
    }
    const std::string display = update.display ? *update.display : existing ? existing->display : std::string();
    const std::uint64_t number = existing ? existing->highest + 1 : 1;
    std::error_code code;
    fs::create_directories(update.dir, code);
    if (!commit(update.dir, number, update.name, display, blobs)) {
        return no_access;
    }
    if (existing) {
        fs::remove_all(existing->dir, code); // la vieja ya sobra
    }
    return S_OK;
}

// Borra un contenedor: se aparta con otro nombre (un paso) y se quita.
HRESULT delete_container(const fs::path& root, const std::string& name)
{
    const std::lock_guard<std::recursive_mutex> lock(g_saves);
    const fs::path dir = container_dir(root, name);
    bool ok = true;
    if (!current_named(dir, name, ok)) {
        return ok ? S_OK : no_access;
    }
    fs::path gone = dir;
    gone += ".gone";
    std::error_code code;
    fs::remove_all(gone, code);
    fs::rename(dir, gone, code);
    if (code) {
        return no_access;
    }
    fs::remove_all(gone, code);
    return S_OK;
}

// Lee los datos nombrados (todos si no se nombra ninguno) de un contenedor.
HRESULT read_blobs_of(const Container& container, const std::optional<std::vector<std::string>>& wanted,
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>>& out)
{
    const std::lock_guard<std::recursive_mutex> lock(g_saves);
    bool ok = true;
    const std::optional<Version> version = current_named(container.dir, container.name, ok);
    if (!ok) {
        return no_access;
    }
    if (!version) {
        return blob_not_found;
    }
    const std::vector<std::string> names = wanted ? *wanted : version->blobs;
    for (const std::string& name : names) {
        const auto it = std::find(version->blobs.begin(), version->blobs.end(), name);
        if (it == version->blobs.end()) {
            return blob_not_found;
        }
        std::optional<std::vector<std::uint8_t>> data = read_file(version->blob(static_cast<std::size_t>(it - version->blobs.begin())));
        if (!data) {
            return no_access;
        }
        out.emplace_back(name, std::move(*data));
    }
    return S_OK;
}

// Un dato con la forma de la interfaz pública: nombre, tamaño, datos.
constexpr std::size_t blob_entry = 24;

// Los datos como los lee el juego: la tabla de entradas, luego cada nombre (con su cero)
// y sus datos, con punteros `base` más su desplazamiento.
std::vector<std::uint8_t> layout(const std::vector<std::pair<std::string, std::vector<std::uint8_t>>>& blobs, std::uintptr_t base)
{
    std::vector<std::uint8_t> out(blobs.size() * blob_entry, 0);
    for (std::size_t i = 0; i < blobs.size(); ++i) {
        const std::uintptr_t name_at = base + out.size();
        out.insert(out.end(), blobs[i].first.begin(), blobs[i].first.end());
        out.push_back(0);
        const std::uintptr_t data_at = base + out.size();
        out.insert(out.end(), blobs[i].second.begin(), blobs[i].second.end());
        const auto size = static_cast<std::uint32_t>(blobs[i].second.size());
        std::memcpy(out.data() + i * blob_entry, &name_at, 8);
        std::memcpy(out.data() + i * blob_entry + 8, &size, 4);
        std::memcpy(out.data() + i * blob_entry + 16, &data_at, 8);
    }
    return out;
}

std::optional<std::vector<std::string>> names_of(const char* const* names, std::uint32_t count)
{
    if (names == nullptr) {
        return std::nullopt;
    }
    std::vector<std::string> out;
    for (std::uint32_t i = 0; i < count; ++i) {
        out.emplace_back(names[i] != nullptr ? names[i] : "");
    }
    return out;
}

struct ContainerInfo {
    const char* name;
    const char* display_name;
    std::uint32_t blob_count;
    std::uint64_t total_size;
    std::int64_t last_modified;
    bool needs_sync;
};

struct BlobInfo {
    const char* name;
    std::uint32_t size;
};

using ContainerCallback = bool(WINAPI*)(const ContainerInfo*, void*);
using BlobCallback = bool(WINAPI*)(const BlobInfo*, void*);

// Llama al aviso con los datos de cada contenedor que pase `keep` hasta que devuelva
// falso; nunca con el cerrojo puesto (puede llamarnos).
template <typename Keep>
void report(const fs::path& root, Keep keep, void* context, ContainerCallback callback)
{
    struct Row {
        std::string name;
        std::string display;
        std::uint32_t blobs;
        std::uint64_t size;
        std::int64_t modified;
    };
    std::vector<Row> rows;
    {
        const std::lock_guard<std::recursive_mutex> lock(g_saves);
        for (const auto& [name, dir] : containers(root)) {
            if (!keep(name)) {
                continue;
            }
            bool ok = true;
            const std::optional<Version> version = current_named(dir, name, ok);
            if (!version) {
                continue;
            }
            std::int64_t modified = 0;
            WIN32_FILE_ATTRIBUTE_DATA data{};
            if (GetFileAttributesExW((version->dir / manifest_name).c_str(), GetFileExInfoStandard, &data)) {
                const std::uint64_t ticks = (std::uint64_t{data.ftLastWriteTime.dwHighDateTime} << 32) |
                    data.ftLastWriteTime.dwLowDateTime;
                modified = static_cast<std::int64_t>(ticks / 10000000ull) - 11644473600ll; // segundos desde 1970
            }
            rows.push_back(Row{version->name, version->display, static_cast<std::uint32_t>(version->blobs.size()),
                version->total(), modified});
        }
    }
    for (const Row& row : rows) {
        const ContainerInfo info{row.name.c_str(), row.display.c_str(), row.blobs, row.size, row.modified, false};
        if (!callback(&info, context)) {
            break;
        }
    }
}

const char g_init = 0;
const char g_quota = 0;
const char g_delete = 0;
const char g_read = 0;
const char g_submit = 0;

HRESULT WINAPI initialize_async(This, const void*, const char* config, bool, AsyncBlock* block)
{
    const RuntimeTitle title = runtime_title();
    if (title.saves_folder.empty()) {
        return async_finished(block, &g_init, no_access);
    }
    // Una configuración vacía no nombra ninguna, como ninguna.
    const std::string configuration = config != nullptr && config[0] != 0 ? config : "default";
    char user_folder[24];
    std::snprintf(user_folder, sizeof(user_folder), "%016llX", static_cast<unsigned long long>(xuid));
    const fs::path root = fs::path(title.saves_folder) / user_folder / file_name(configuration);
    std::error_code code;
    fs::create_directories(root, code);
    if (code) {
        return async_finished(block, &g_init, no_access);
    }
    auto* provider = new Provider{root};
    return async_finished_with(block, &g_init, async_bytes(provider));
}

HRESULT WINAPI initialize_result(This, AsyncBlock* block, Provider** out)
{
    return async_result(block, &g_init, out);
}

void WINAPI close_provider(This, Provider* provider)
{
    delete provider;
}

HRESULT WINAPI quota_async(This, const Provider* provider, AsyncBlock* block)
{
    if (provider == nullptr) {
        return async_finished(block, &g_quota, E_INVALIDARG);
    }
    std::int64_t left = 0;
    {
        const std::lock_guard<std::recursive_mutex> lock(g_saves);
        left = static_cast<std::int64_t>(remaining(provider->root));
    }
    return async_finished_with(block, &g_quota, async_bytes(left));
}

HRESULT WINAPI quota_result(This, AsyncBlock* block, std::int64_t* out)
{
    return async_result(block, &g_quota, out);
}

HRESULT WINAPI delete_async(This, const Provider* provider, const char* name, AsyncBlock* block)
{
    HRESULT code = E_INVALIDARG;
    if (provider != nullptr && name != nullptr) {
        code = valid_container(name) ? delete_container(provider->root, name) : invalid_container_name;
    }
    return async_finished(block, &g_delete, code);
}

HRESULT WINAPI delete_result(This, AsyncBlock* block)
{
    return async_get_result(block, &g_delete, 0, nullptr, nullptr);
}

// Da los datos del contenedor si existe; si no, no es error: el aviso no corre.
HRESULT WINAPI container_info(This, const Provider* provider, const char* name, void* context, ContainerCallback callback)
{
    if (provider == nullptr || name == nullptr || callback == nullptr) {
        return E_INVALIDARG;
    }
    if (!valid_container(name)) {
        return invalid_container_name;
    }
    const std::string wanted = name;
    report(provider->root, [&wanted](const std::string& one) { return one == wanted; }, context, callback);
    return S_OK;
}

HRESULT WINAPI enumerate_containers(This, const Provider* provider, void* context, ContainerCallback callback)
{
    if (provider == nullptr || callback == nullptr) {
        return E_INVALIDARG;
    }
    report(provider->root, [](const std::string&) { return true; }, context, callback);
    return S_OK;
}

// El contenedor existe en cuanto se envía una actualización suya.
HRESULT WINAPI create_container(This, const Provider* provider, const char* name, Container** out)
{
    if (provider == nullptr || name == nullptr) {
        return E_INVALIDARG;
    }
    if (!valid_container(name)) {
        return invalid_container_name;
    }
    return runtime::put(out, new Container{name, container_dir(provider->root, name)});
}

void WINAPI close_container(This, Container* container)
{
    delete container;
}

HRESULT WINAPI enumerate_blobs(This, const Container* container, const char* prefix, void* context, BlobCallback callback)
{
    if (container == nullptr || callback == nullptr) {
        return E_INVALIDARG;
    }
    const std::string start = prefix != nullptr ? prefix : "";
    std::vector<std::pair<std::string, std::uint64_t>> blobs;
    {
        const std::lock_guard<std::recursive_mutex> lock(g_saves);
        bool ok = true;
        if (const std::optional<Version> version = current_named(container->dir, container->name, ok)) {
            blobs = version->sizes();
        }
    }
    for (const auto& [name, size] : blobs) {
        if (name.compare(0, start.size(), start) != 0) {
            continue;
        }
        const BlobInfo info{name.c_str(), static_cast<std::uint32_t>(size)};
        if (!callback(&info, context)) {
            break;
        }
    }
    return S_OK;
}

HRESULT WINAPI read_blobs(This, const Container* container, const char* const* blob_names, std::uint32_t* count,
    std::size_t size, std::uint8_t* out)
{
    if (container == nullptr) {
        return E_INVALIDARG;
    }
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> blobs;
    const HRESULT code = read_blobs_of(*container, names_of(blob_names, count != nullptr ? *count : 0), blobs);
    if (code < 0) {
        return code;
    }
    const std::vector<std::uint8_t> bytes = layout(blobs, reinterpret_cast<std::uintptr_t>(out));
    if (out == nullptr || size < bytes.size()) {
        return buffer_too_small;
    }
    std::memcpy(out, bytes.data(), bytes.size());
    return runtime::put(count, static_cast<std::uint32_t>(blobs.size()));
}

// Se lee en el acto; el resultado lleva la tabla con punteros relativos al búfer del
// juego, que se corrigen cuando lo recoge.
HRESULT WINAPI read_async(This, const Container* container, const char* const* blob_names, std::uint32_t count,
    AsyncBlock* block)
{
    if (container == nullptr) {
        return async_finished(block, &g_read, E_INVALIDARG);
    }
    std::vector<std::pair<std::string, std::vector<std::uint8_t>>> blobs;
    const HRESULT code = read_blobs_of(*container, names_of(blob_names, count), blobs);
    if (code < 0) {
        return async_finished(block, &g_read, code);
    }
    return async_finished_with(block, &g_read, layout(blobs, 0));
}

HRESULT WINAPI read_result(This, AsyncBlock* block, std::size_t size, std::uint8_t* out, std::uint32_t* count)
{
    std::size_t used = 0;
    const HRESULT code = async_get_result(block, &g_read, size, out, &used);
    // El error documentado de búfer pequeño; el resultado se queda para otro intento.
    if (code == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)) {
        return buffer_too_small;
    }
    if (code < 0) {
        return code;
    }
    // El primer nombre va detrás de la tabla: su desplazamiento da la cuenta.
    std::size_t blobs = 0;
    if (used != 0) {
        std::uintptr_t first = 0;
        std::memcpy(&first, out, 8);
        blobs = first / blob_entry;
    }
    for (std::size_t i = 0; i < blobs; ++i) {
        for (const std::size_t field : {std::size_t{0}, std::size_t{16}}) {
            std::uintptr_t value = 0;
            std::memcpy(&value, out + i * blob_entry + field, 8);
            value += reinterpret_cast<std::uintptr_t>(out);
            std::memcpy(out + i * blob_entry + field, &value, 8);
        }
    }
    return runtime::put(count, static_cast<std::uint32_t>(blobs));
}

HRESULT WINAPI create_update(This, const Container* container, const char* display, Update** out)
{
    if (container == nullptr) {
        return E_INVALIDARG;
    }
    auto* update = new Update;
    update->name = container->name;
    update->dir = container->dir;
    if (display != nullptr) {
        update->display = display;
    }
    return runtime::put(out, update);
}

void WINAPI close_update(This, Update* update)
{
    delete update;
}

HRESULT WINAPI write_blob(This, Update* update, const char* name, const std::uint8_t* data, std::size_t size)
{
    if (update == nullptr || name == nullptr || name[0] == 0 || (data == nullptr && size > 0)) {
        return E_INVALIDARG;
    }
    if (size > max_update) {
        return update_too_big;
    }
    Change change;
    change.name = name;
    if (size > 0) {
        change.data.assign(data, data + size);
    }
    update->changes.push_back(std::move(change));
    return S_OK;
}

HRESULT WINAPI delete_blob(This, Update* update, const char* name)
{
    if (update == nullptr || name == nullptr || name[0] == 0) {
        return E_INVALIDARG;
    }
    Change change;
    change.name = name;
    change.remove = true;
    update->changes.push_back(std::move(change));
    return S_OK;
}

HRESULT WINAPI submit_async(This, const Update* update, AsyncBlock* block)
{
    return async_finished(block, &g_submit, update == nullptr ? E_INVALIDARG : submit(*update));
}

HRESULT WINAPI submit_result(This, AsyncBlock* block)
{
    return async_get_result(block, &g_submit, 0, nullptr, nullptr);
}

const void* const* saves_table()
{
    using runtime::slot;
    static const std::vector<const void*> table = [] {
        std::vector<const void*> t = runtime::missing_table<30>();
        t[4] = slot(&initialize_async);      // 0x20
        t[5] = slot(&initialize_result);     // 0x28
        t[6] = slot(&close_provider);        // 0x30
        t[8] = slot(&quota_async);           // 0x40
        t[9] = slot(&quota_result);          // 0x48
        t[11] = slot(&delete_async);         // 0x58
        t[12] = slot(&delete_result);        // 0x60
        t[13] = slot(&container_info);       // 0x68
        t[14] = slot(&enumerate_containers); // 0x70
        t[16] = slot(&create_container);     // 0x80
        t[17] = slot(&close_container);      // 0x88
        t[19] = slot(&enumerate_blobs);      // 0x98
        t[20] = slot(&read_blobs);           // 0xa0
        t[21] = slot(&read_async);           // 0xa8
        t[22] = slot(&read_result);          // 0xb0
        t[23] = slot(&create_update);        // 0xb8
        t[24] = slot(&close_update);         // 0xc0
        t[25] = slot(&write_blob);           // 0xc8
        t[26] = slot(&delete_blob);          // 0xd0
        t[28] = slot(&submit_async);         // 0xe0
        t[29] = slot(&submit_result);        // 0xe8
        return t;
    }();
    return table.data();
}

} // namespace

std::vector<RuntimeInterface> runtime_saves_interfaces()
{
    static const RuntimeGuid provider{0x704c3f58, 0xe629, 0x4cc2, {0xb1, 0x97, 0x30, 0x51, 0x1b, 0x99, 0x6f, 0xe2}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeGuid iid{0x1bfff3af, 0xf14a, 0x40a3, {0x8e, 0x35, 0x9a, 0xda, 0x90, 0x65, 0x93, 0xf9}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeObject object{saves_table(), "guardados"};
    return {
        RuntimeInterface{provider, provider, &object},
        RuntimeInterface{provider, iid, &object},
    };
}

} // namespace lt::console
