#include "lt/console/files.h"

#include <algorithm>
#include <mutex>
#include <string_view>

#include <windows.h>

#include "lt/titledb/files.h"

namespace fs = std::filesystem;

namespace lt::console {

namespace {

struct State {
    std::mutex mutex;
    std::wstring title_root; // absoluta, sin barra final, en minúsculas para comparar
    fs::path title_path;
    fs::path write_path;
    wchar_t title_drive = L'G';
    fs::path storage_path;
    wchar_t storage_drive = L'T';
    std::vector<std::string> notes;
};

State& state()
{
    static State instance;
    return instance;
}

std::wstring lower(std::wstring text)
{
    for (wchar_t& c : text) {
        c = c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c;
    }
    return text;
}

void note(const char* what, const fs::path& shown)
{
    std::string line = std::string(what) + ": " + titledb::path_text(shown);
    State& files = state();
    const std::lock_guard<std::mutex> lock(files.mutex);
    if (files.notes.size() < 400 && std::find(files.notes.begin(), files.notes.end(), line) == files.notes.end()) {
        files.notes.push_back(std::move(line));
    }
}

std::wstring widen(const char* text)
{
    if (text == nullptr) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_ACP, 0, text, -1, nullptr, 0);
    std::wstring out(needed > 0 ? static_cast<std::size_t>(needed - 1) : 0, L'\0');
    if (needed > 1) {
        MultiByteToWideChar(CP_ACP, 0, text, -1, out.data(), needed);
    }
    return out;
}

// La ruta del juego como ruta absoluta de este equipo, y la parte que queda dentro de
// la carpeta del juego (vacía si cae fuera).
fs::path absolute_of(const std::wstring& title_path, fs::path& relative, bool& inside)
{
    State& files = state();
    // La unidad del juego: su letra seguida de dos puntos, con barra de cualquier clase
    // o sin ninguna, y también detrás del prefijo de ruta larga.
    std::wstring_view text = title_path;
    if (text.starts_with(L"\\\\?\\")) {
        text.remove_prefix(4);
    }
    const auto same_letter = [&](wchar_t c) { return (c | 0x20) == (files.title_drive | 0x20); };
    const auto storage_letter = [&](wchar_t c) { return (c | 0x20) == (files.storage_drive | 0x20); };
    fs::path given;
    if (text.size() >= 2 && text[1] == L':' && storage_letter(text[0]) && !files.storage_path.empty()) {
        std::wstring_view tail = text.substr(2);
        while (!tail.empty() && (tail.front() == L'\\' || tail.front() == L'/')) {
            tail.remove_prefix(1);
        }
        given = tail.empty() ? files.storage_path : files.storage_path / tail;
    } else if (text.size() >= 2 && text[1] == L':' && same_letter(text[0]) && !files.title_path.empty()) {
        std::wstring_view tail = text.substr(2);
        while (!tail.empty() && (tail.front() == L'\\' || tail.front() == L'/')) {
            tail.remove_prefix(1);
        }
        given = tail.empty() ? files.title_path : files.title_path / tail;
    } else {
        given = fs::path(title_path);
    }
    if (!given.is_absolute()) {
        std::wstring tail = title_path;
        while (!tail.empty() && (tail.front() == L'\\' || tail.front() == L'/')) {
            tail.erase(tail.begin());
        }
        given = files.title_path / tail;
    }
    given = given.lexically_normal();
    const std::wstring folded = lower(given.wstring());
    inside = !files.title_root.empty() && folded.compare(0, files.title_root.size(), files.title_root) == 0 &&
        (folded.size() == files.title_root.size() || folded[files.title_root.size()] == L'\\');
    relative = inside ? fs::path(given.wstring().substr(std::min(given.wstring().size(), files.title_root.size() + 1))) : fs::path();
    return given;
}

bool path_exists(const fs::path& path)
{
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// Abrir para escribir un fichero del juego que solo existe en su carpeta: se copia a
// la capa de escritura y se abre la copia. Los ficheros grandes no se copian.
bool copy_up(const fs::path& original, const fs::path& overlay)
{
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(original.c_str(), GetFileExInfoStandard, &data)) {
        return true; // no existe: no hay nada que copiar
    }
    const std::uint64_t size = (std::uint64_t{data.nFileSizeHigh} << 32) | data.nFileSizeLow;
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return true;
    }
    if (size > (std::uint64_t{64} << 20)) {
        note("escritura denegada en un fichero grande del juego", original.filename());
        return false;
    }
    return CopyFileW(original.c_str(), overlay.c_str(), TRUE) != 0 || GetLastError() == ERROR_FILE_EXISTS;
}

bool wants_write(DWORD access, DWORD disposition)
{
    const DWORD writing = GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES | DELETE;
    return (access & writing) != 0 || disposition == CREATE_NEW || disposition == CREATE_ALWAYS ||
        disposition == TRUNCATE_EXISTING;
}

HANDLE WINAPI own_CreateFileW(const wchar_t* path, DWORD access, DWORD share, SECURITY_ATTRIBUTES* security,
    DWORD disposition, DWORD flags, HANDLE model)
{
    if (path == nullptr) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }
    bool inside = false;
    bool writing = wants_write(access, disposition);
    // "Abrir, y crear si no existe": si no existe, es una escritura.
    if (!writing && disposition == OPEN_ALWAYS && !path_exists(files_resolve(path, false))) {
        writing = true;
    }
    const fs::path host = files_resolve(path, writing, &inside);
    if (inside && writing) {
        fs::path relative;
        bool ignored = false;
        const fs::path original = absolute_of(path, relative, ignored);
        if (disposition != CREATE_ALWAYS && disposition != CREATE_NEW && !copy_up(original, host)) {
            SetLastError(ERROR_ACCESS_DENIED);
            return INVALID_HANDLE_VALUE;
        }
    }
    const HANDLE handle = CreateFileW(host.c_str(), access, share, security, disposition, flags, model);
    const DWORD error = GetLastError();
    note(handle == INVALID_HANDLE_VALUE ? (writing ? "no se pudo abrir para escribir" : "no se encontró")
                                        : (writing ? "abierto para escribir" : "abierto"),
        fs::path(path));
    SetLastError(error);
    return handle;
}

HANDLE WINAPI own_CreateFileA(const char* path, DWORD access, DWORD share, SECURITY_ATTRIBUTES* security, DWORD disposition,
    DWORD flags, HANDLE model)
{
    return own_CreateFileW(path != nullptr ? widen(path).c_str() : nullptr, access, share, security, disposition, flags, model);
}

HANDLE WINAPI own_CreateFile2(const wchar_t* path, DWORD access, DWORD share, DWORD disposition,
    CREATEFILE2_EXTENDED_PARAMETERS* parameters)
{
    const DWORD flags = parameters != nullptr ? parameters->dwFileAttributes | parameters->dwFileFlags : 0;
    return own_CreateFileW(path, access, share, parameters != nullptr ? parameters->lpSecurityAttributes : nullptr,
        disposition, flags, parameters != nullptr ? parameters->hTemplateFile : nullptr);
}

DWORD WINAPI own_GetFileAttributesW(const wchar_t* path)
{
    if (path == nullptr) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_FILE_ATTRIBUTES;
    }
    const DWORD attributes = GetFileAttributesW(files_resolve(path, false).c_str());
    const DWORD error = GetLastError();
    note(attributes == INVALID_FILE_ATTRIBUTES ? "se preguntó por algo que no existe" : "se preguntó por", fs::path(path));
    SetLastError(error);
    return attributes;
}

DWORD WINAPI own_GetFileAttributesA(const char* path)
{
    return own_GetFileAttributesW(path != nullptr ? widen(path).c_str() : nullptr);
}

BOOL WINAPI own_GetFileAttributesExW(const wchar_t* path, GET_FILEEX_INFO_LEVELS level, void* out)
{
    if (path == nullptr) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    const BOOL found = GetFileAttributesExW(files_resolve(path, false).c_str(), level, out);
    const DWORD error = GetLastError();
    note(found ? "se preguntó por" : "se preguntó por algo que no existe", fs::path(path));
    SetLastError(error);
    return found;
}

// Los listados leen de la carpeta del juego; lo que haya solo en la capa de escritura
// todavía no aparece en ellos.
HANDLE WINAPI own_FindFirstFileExW(const wchar_t* path, FINDEX_INFO_LEVELS level, void* data, FINDEX_SEARCH_OPS search,
    void* filter, DWORD flags)
{
    if (path == nullptr) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }
    fs::path relative;
    bool inside = false;
    const fs::path host = absolute_of(path, relative, inside);
    note("listado", fs::path(path));
    return FindFirstFileExW(host.c_str(), level, data, search, filter, flags);
}

HANDLE WINAPI own_FindFirstFileW(const wchar_t* path, WIN32_FIND_DATAW* data)
{
    return own_FindFirstFileExW(path, FindExInfoStandard, data, FindExSearchNameMatch, nullptr, 0);
}

// Operaciones que cambian algo: dentro de la carpeta del juego solo valen sobre lo que
// está en la capa de escritura.
template <typename Operation>
BOOL change(const char* what, const wchar_t* path, Operation operation)
{
    if (path == nullptr) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    bool inside = false;
    const fs::path host = files_resolve(path, true, &inside);
    const BOOL done = operation(host);
    const DWORD error = GetLastError();
    note(what, fs::path(path));
    SetLastError(error);
    return done;
}

BOOL WINAPI own_DeleteFileW(const wchar_t* path)
{
    return change("borrado", path, [](const fs::path& host) { return DeleteFileW(host.c_str()); });
}

BOOL WINAPI own_DeleteFileA(const char* path)
{
    return own_DeleteFileW(path != nullptr ? widen(path).c_str() : nullptr);
}

BOOL WINAPI own_RemoveDirectoryW(const wchar_t* path)
{
    return change("carpeta borrada", path, [](const fs::path& host) { return RemoveDirectoryW(host.c_str()); });
}

BOOL WINAPI own_CreateDirectoryW(const wchar_t* path, SECURITY_ATTRIBUTES* security)
{
    return change("carpeta creada", path, [&](const fs::path& host) { return CreateDirectoryW(host.c_str(), security); });
}

BOOL WINAPI own_SetFileAttributesW(const wchar_t* path, DWORD attributes)
{
    return change("atributos cambiados", path,
        [&](const fs::path& host) { return SetFileAttributesW(host.c_str(), attributes); });
}

BOOL WINAPI own_MoveFileExW(const wchar_t* from, const wchar_t* to, DWORD flags)
{
    if (from == nullptr) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    const fs::path target = to != nullptr ? files_resolve(to, true) : fs::path();
    return change("renombrado", from, [&](const fs::path& host) {
        return MoveFileExW(host.c_str(), to != nullptr ? target.c_str() : nullptr, flags);
    });
}

} // namespace

void files_reset(const FilesOptions& options)
{
    State& files = state();
    const std::lock_guard<std::mutex> lock(files.mutex);
    std::error_code code;
    files.title_path = options.title_root.empty() ? fs::path() : fs::absolute(options.title_root, code).lexically_normal();
    files.write_path = options.write_root.empty() ? fs::path() : fs::absolute(options.write_root, code).lexically_normal();
    std::wstring root = files.title_path.wstring();
    while (!root.empty() && (root.back() == L'\\' || root.back() == L'/')) {
        root.pop_back();
    }
    files.title_root = lower(root);
    files.title_drive = options.title_drive;
    files.storage_path = options.storage_root.empty() ? fs::path() : fs::absolute(options.storage_root, code).lexically_normal();
    files.storage_drive = options.storage_drive;
    if (!files.storage_path.empty()) {
        fs::create_directories(files.storage_path, code);
    }
    files.notes.clear();
}

fs::path files_resolve(const std::wstring& title_path, bool for_write, bool* inside_out)
{
    fs::path relative;
    bool inside = false;
    const fs::path original = absolute_of(title_path, relative, inside);
    if (inside_out != nullptr) {
        *inside_out = inside;
    }
    const fs::path& write_root = state().write_path;
    if (!inside || write_root.empty()) {
        return original;
    }
    const fs::path overlay = write_root / relative;
    if (for_write) {
        std::error_code code;
        fs::create_directories(overlay.parent_path(), code);
        return overlay;
    }
    return path_exists(overlay) ? overlay : original;
}

std::vector<loader::OwnExport> files_exports()
{
    const auto own = [](const char* symbol, auto function) {
        return loader::OwnExport{"*", symbol, reinterpret_cast<void*>(function)};
    };
    return {
        own("CreateFileW", &own_CreateFileW),
        own("CreateFileA", &own_CreateFileA),
        own("CreateFile2", &own_CreateFile2),
        own("GetFileAttributesW", &own_GetFileAttributesW),
        own("GetFileAttributesA", &own_GetFileAttributesA),
        own("GetFileAttributesExW", &own_GetFileAttributesExW),
        own("FindFirstFileW", &own_FindFirstFileW),
        own("FindFirstFileExW", &own_FindFirstFileExW),
        own("DeleteFileW", &own_DeleteFileW),
        own("DeleteFileA", &own_DeleteFileA),
        own("RemoveDirectoryW", &own_RemoveDirectoryW),
        own("CreateDirectoryW", &own_CreateDirectoryW),
        own("SetFileAttributesW", &own_SetFileAttributesW),
        own("MoveFileExW", &own_MoveFileExW),
    };
}

bool files_configured()
{
    return !state().title_root.empty();
}

std::vector<std::string> files_notes()
{
    State& files = state();
    const std::lock_guard<std::mutex> lock(files.mutex);
    return files.notes;
}

} // namespace lt::console
