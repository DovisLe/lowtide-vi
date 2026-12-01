// Pruebas de la descompresión y de la lectura rápida de disco.
//
// Uso: lt_console_storage_tests <carpeta de trabajo>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <windows.h>

#include "check.h"
#include "inflate_vectors.h"
#include "lt/console/files.h"
#include "lt/console/inflate.h"
#include "lt/console/memory.h"
#include "lt/console/storage.h"
#include "lt/titledb/files.h"

namespace fs = std::filesystem;
using namespace lt::console;

namespace {

// El texto del que salió `dynamic_stream`.
std::vector<std::uint8_t> sample_text()
{
    std::string text;
    for (int index = 0; index < 400; ++index) {
        char line[128];
        std::snprintf(line, sizeof(line), "linea %d: el agua baja con la marea y vuelve a subir, %d veces.\n", index,
            index * 7 % 13);
        text += line;
    }
    return std::vector<std::uint8_t>(text.begin(), text.end());
}

std::uint32_t adler32(const std::vector<std::uint8_t>& data)
{
    std::uint32_t a = 1;
    std::uint32_t b = 0;
    for (const std::uint8_t byte : data) {
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }
    return (b << 16) | a;
}

// Un flujo zlib sin comprimir: bloques "tal cual" de hasta 65535 bytes.
std::vector<std::uint8_t> stored_stream(const std::vector<std::uint8_t>& data)
{
    std::vector<std::uint8_t> out = {0x78, 0x01};
    std::size_t at = 0;
    do {
        const std::size_t piece = data.size() - at < 65535 ? data.size() - at : 65535;
        out.push_back(at + piece == data.size() ? 1 : 0);
        out.push_back(static_cast<std::uint8_t>(piece));
        out.push_back(static_cast<std::uint8_t>(piece >> 8));
        out.push_back(static_cast<std::uint8_t>(~piece));
        out.push_back(static_cast<std::uint8_t>(~piece >> 8));
        out.insert(out.end(), data.begin() + static_cast<std::ptrdiff_t>(at), data.begin() + static_cast<std::ptrdiff_t>(at + piece));
        at += piece;
    } while (at < data.size());
    const std::uint32_t check = adler32(data);
    for (int shift = 24; shift >= 0; shift -= 8) {
        out.push_back(static_cast<std::uint8_t>(check >> shift));
    }
    return out;
}

void test_inflate()
{
    std::puts("-- descompresión");
    // Códigos fijos.
    const std::string short_text = "hola hola hola hola, marea baja";
    std::vector<std::uint8_t> out(short_text.size());
    LT_CHECK_EQ(inflate_zlib(fixed_stream, out), static_cast<std::ptrdiff_t>(short_text.size()));
    LT_CHECK(std::memcmp(out.data(), short_text.data(), short_text.size()) == 0);

    // Códigos propios del flujo, con copias largas.
    const std::vector<std::uint8_t> text = sample_text();
    out.assign(text.size(), 0);
    LT_CHECK_EQ(inflate_zlib(dynamic_stream, out), static_cast<std::ptrdiff_t>(text.size()));
    LT_CHECK(out == text);
    // Con sitio de sobra vale igual; sin sitio, no.
    out.assign(text.size() + 100, 0);
    LT_CHECK_EQ(inflate_zlib(dynamic_stream, out), static_cast<std::ptrdiff_t>(text.size()));
    out.assign(text.size() - 1, 0);
    LT_CHECK_EQ(inflate_zlib(dynamic_stream, out), std::ptrdiff_t{-1});

    // Bloques sin comprimir, varios seguidos.
    std::vector<std::uint8_t> noise(200000);
    std::uint32_t seed = 12345;
    for (std::uint8_t& byte : noise) {
        seed = seed * 1664525u + 1013904223u;
        byte = static_cast<std::uint8_t>(seed >> 24);
    }
    const std::vector<std::uint8_t> stored = stored_stream(noise);
    out.assign(noise.size(), 0);
    LT_CHECK_EQ(inflate_zlib(stored, out), static_cast<std::ptrdiff_t>(noise.size()));
    LT_CHECK(out == noise);

    // Flujos estropeados: nunca se da por bueno ni se lee fuera.
    out.assign(text.size(), 0);
    std::vector<std::uint8_t> broken(std::begin(dynamic_stream), std::end(dynamic_stream));
    broken.back() ^= 1; // la suma de comprobación
    LT_CHECK_EQ(inflate_zlib(broken, out), std::ptrdiff_t{-1});
    broken.assign(std::begin(dynamic_stream), std::end(dynamic_stream));
    broken[0] = 0x79; // no es deflate
    LT_CHECK_EQ(inflate_zlib(broken, out), std::ptrdiff_t{-1});
    for (std::size_t cut = 0; cut < sizeof(dynamic_stream) - 4; cut += 37) {
        const std::span<const std::uint8_t> partial(dynamic_stream, cut);
        LT_CHECK_EQ(inflate_zlib(partial, out), std::ptrdiff_t{-1});
    }
    for (std::size_t at = 2; at < sizeof(dynamic_stream) - 4; at += 53) {
        broken.assign(std::begin(dynamic_stream), std::end(dynamic_stream));
        broken[at] ^= 0x55;
        // Puede dar error o un texto distinto; lo que importa es que termina y no se
        // sale del búfer.
        const std::ptrdiff_t result = inflate_zlib(broken, out);
        LT_CHECK(result <= static_cast<std::ptrdiff_t>(out.size()));
    }
}

// --- lectura de disco, llamando a los objetos como los llama el juego -----------

struct Request {
    std::uint64_t options;
    void* destination;
    std::uint64_t page_offset;
    std::uint32_t destination_size;
    const void* source;
    std::uint64_t offset;
    std::uint32_t source_size;
    std::uint32_t intermediate_size;
    std::uint64_t tag;
    const char* name;
};

struct QueueDescription {
    std::uint64_t source_type;
    std::uint16_t capacity;
    std::int8_t priority;
    const char* name;
    std::uint64_t unknown;
};

template <typename Function>
Function method(void* object, int index)
{
    return reinterpret_cast<Function>((*static_cast<void***>(object))[index]);
}

bool wait_complete(void* array, std::uint32_t index)
{
    const auto is_complete = method<bool(WINAPI*)(void*, std::uint32_t)>(array, 3);
    for (int tries = 0; tries < 5000; ++tries) {
        if (is_complete(array, index)) {
            return true;
        }
        Sleep(1);
    }
    return false;
}

void test_storage(const fs::path& work)
{
    std::puts("-- lectura de disco");
    const std::vector<std::uint8_t> text = sample_text();
    std::vector<std::uint8_t> file_bytes(1000);
    for (std::size_t index = 0; index < file_bytes.size(); ++index) {
        file_bytes[index] = static_cast<std::uint8_t>(index * 31 + 7);
    }
    file_bytes.insert(file_bytes.end(), std::begin(dynamic_stream), std::end(dynamic_stream));
    std::string error;
    LT_CHECK(lt::titledb::write_file(work / "datos" / "paquete.bin", file_bytes, error));

    StorageOptions options;
    options.root = work;
    options.workers = 3;
    storage_reset(options);
    memory_reset();
    LT_CHECK(storage_resolve(L"datos\\paquete.bin") == work / "datos" / "paquete.bin");
    LT_CHECK(storage_resolve(L"\\datos\\paquete.bin") == work / "datos" / "paquete.bin");

    using GetFactoryFn = HRESULT(WINAPI*)(const GUID*, void**);
    const auto get_factory = reinterpret_cast<GetFactoryFn>(storage_exports().front().function);
    const GUID wanted = {0x62959d11, 0xd45f, 0x4884, {0xa0, 0xa3, 0xf7, 0x86, 0x2e, 0xa2, 0x43, 0xae}};
    const GUID other = {1, 2, 3, {4, 5, 6, 7, 8, 9, 10, 11}};
    void* factory = nullptr;
    LT_CHECK(get_factory(&other, &factory) == E_NOINTERFACE);
    LT_CHECK(get_factory(&wanted, &factory) == S_OK && factory != nullptr);
    if (factory == nullptr) {
        return;
    }

    using OpenFn = HRESULT(WINAPI*)(void*, const wchar_t*, const GUID*, void**);
    using ArrayFn = HRESULT(WINAPI*)(void*, std::uint32_t, const char*, const GUID*, void**);
    using QueueFn = HRESULT(WINAPI*)(void*, const QueueDescription*, const GUID*, void**);
    using SizeFn = HRESULT(WINAPI*)(void*, std::uint32_t);
    using MissingFn = HRESULT(WINAPI*)(void*);
    LT_CHECK(method<SizeFn>(factory, 8)(factory, 32u << 20) == S_OK);
    LT_CHECK(method<MissingFn>(factory, 3)(factory) == E_NOTIMPL); // una función que aún no existe

    void* file = nullptr;
    void* absent = nullptr;
    LT_CHECK(method<OpenFn>(factory, 4)(factory, L"datos\\paquete.bin", nullptr, &file) == S_OK && file != nullptr);
    LT_CHECK(method<OpenFn>(factory, 4)(factory, L"datos\\no-esta.bin", nullptr, &absent) ==
        HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    void* array = nullptr;
    LT_CHECK(method<ArrayFn>(factory, 5)(factory, 4, "estado", nullptr, &array) == S_OK && array != nullptr);
    const QueueDescription description{0, 64, 0, "cola de prueba", 1};
    void* queue = nullptr;
    LT_CHECK(method<QueueFn>(factory, 10)(factory, &description, nullptr, &queue) == S_OK && queue != nullptr);
    if (file == nullptr || array == nullptr || queue == nullptr) {
        return;
    }
    const auto enqueue = method<void(WINAPI*)(void*, const Request*)>(queue, 3);
    const auto enqueue_status = method<void(WINAPI*)(void*, void*, std::uint32_t)>(queue, 4);
    const auto submit = method<void(WINAPI*)(void*)>(queue, 6);
    const auto close = method<void(WINAPI*)(void*)>(queue, 8);
    const auto is_complete = method<bool(WINAPI*)(void*, std::uint32_t)>(array, 3);
    const auto result_of = method<HRESULT(WINAPI*)(void*, std::uint32_t)>(array, 4);

    // Tres lecturas buenas, su entrada de estado, una mala y la suya.
    std::vector<std::uint8_t> plain(1000);
    std::vector<std::uint8_t> inflated(text.size());
    std::vector<std::uint8_t> copied(300);
    Request request{};
    request.destination = plain.data();
    request.destination_size = 1000;
    request.source = file;
    request.source_size = 1000;
    request.name = "tal cual";
    enqueue(queue, &request);

    request = Request{};
    request.options = 1; // zlib
    request.destination = inflated.data();
    request.destination_size = static_cast<std::uint32_t>(inflated.size());
    request.source = file;
    request.offset = 1000;
    request.source_size = sizeof(dynamic_stream);
    request.name = "comprimida";
    enqueue(queue, &request);

    request = Request{};
    request.options = 1ull << 22; // el origen es memoria
    request.destination = copied.data();
    request.destination_size = 300;
    request.source = file_bytes.data() + 200;
    request.source_size = 300;
    enqueue(queue, &request);
    enqueue_status(queue, array, 0);

    request = Request{};
    request.destination = plain.data();
    request.destination_size = 1000;
    request.source = file;
    request.offset = 1 << 20; // más allá del final
    request.source_size = 16;
    request.name = "fuera del fichero";
    std::vector<std::uint8_t> untouched(16);
    request.destination = untouched.data();
    enqueue(queue, &request);
    enqueue_status(queue, array, 1);

    // Nada empieza hasta enviar la cola.
    Sleep(30);
    LT_CHECK(!is_complete(array, 0));
    LT_CHECK(result_of(array, 0) == E_PENDING);
    LT_CHECK(plain[1] == 0 && inflated[0] == 0);
    submit(queue);
    LT_CHECK(wait_complete(array, 0));
    LT_CHECK(wait_complete(array, 1));
    LT_CHECK(result_of(array, 0) == S_OK);
    LT_CHECK(result_of(array, 1) == static_cast<HRESULT>(0x80070026u)); // fin de fichero
    LT_CHECK(std::memcmp(plain.data(), file_bytes.data(), 1000) == 0);
    LT_CHECK(inflated == text);
    LT_CHECK(std::memcmp(copied.data(), file_bytes.data() + 200, 300) == 0);
    LT_CHECK(result_of(array, 9) == E_INVALIDARG);

    // Destino en páginas físicas, que el juego aún no ha mostrado en ninguna dirección.
    const auto exports = memory_exports();
    const auto own = [&](const char* symbol) {
        for (const auto& entry : exports) {
            if (entry.symbol == symbol) {
                return entry.function;
            }
        }
        return static_cast<void*>(nullptr);
    };
    const auto allocate_pages = reinterpret_cast<BOOL(WINAPI*)(std::uint64_t, std::size_t*, std::size_t*)>(own("XMemAllocatePhysicalPages"));
    const auto reserve = reinterpret_cast<void*(WINAPI*)(void*, std::size_t, std::uint32_t, std::uint64_t, std::uint32_t)>(own("XMemVirtualAlloc"));
    const auto map = reinterpret_cast<void*(WINAPI*)(void*, std::size_t, const std::size_t*)>(own("XMemMapPhysicalPages"));
    std::size_t count = 3;
    std::size_t pages[3] = {};
    LT_CHECK(allocate_pages(0, &count, pages));
    // La lista que recibe la petición va al revés que las páginas: no son seguidas.
    const std::size_t list[2] = {pages[2], pages[0]};
    request = Request{};
    request.options = 1 | (1ull << 21); // zlib, a páginas
    request.destination = const_cast<std::size_t*>(list);
    request.page_offset = 60000;
    request.destination_size = static_cast<std::uint32_t>(text.size());
    request.source = file;
    request.offset = 1000;
    request.source_size = sizeof(dynamic_stream);
    enqueue(queue, &request);
    enqueue_status(queue, array, 2);
    submit(queue);
    LT_CHECK(wait_complete(array, 2));
    LT_CHECK(result_of(array, 2) == S_OK);
    const std::size_t page = std::size_t{64} << 10;
    auto* window = static_cast<std::uint8_t*>(reserve(nullptr, 2 * page, MEM_RESERVE | (1u << 29) | (1u << 22), 0, PAGE_READWRITE));
    LT_CHECK(window != nullptr && map(window, 2, list) == window);
    if (window != nullptr) {
        LT_CHECK(std::memcmp(window + 60000, text.data(), text.size()) == 0);
    }

    // Una página que el juego no tiene: la petición falla, tras esperar por si la lista
    // aún no estaba rellena.
    const std::size_t bad_list[1] = {pages[2] + 160};
    request.destination = const_cast<std::size_t*>(bad_list);
    request.page_offset = 0;
    request.destination_size = 100;
    request.options = 1ull << 21 | 1ull << 22;
    request.source = file_bytes.data();
    request.source_size = 100;
    enqueue(queue, &request);
    enqueue_status(queue, array, 3);
    submit(queue);
    LT_CHECK(wait_complete(array, 3));
    LT_CHECK(result_of(array, 3) == E_INVALIDARG);

    close(queue);
    method<ULONG(WINAPI*)(void*)>(queue, 2)(queue);
    method<ULONG(WINAPI*)(void*)>(array, 2)(array);
    method<ULONG(WINAPI*)(void*)>(file, 2)(file);

    const StorageTotals totals = storage_totals();
    LT_CHECK_EQ(totals.files_opened, std::uint64_t{1});
    LT_CHECK_EQ(totals.files_missing, std::uint64_t{1});
    LT_CHECK_EQ(totals.requests, std::uint64_t{6});
    LT_CHECK_EQ(totals.requests_failed, std::uint64_t{2});
    LT_CHECK_EQ(totals.queues, std::uint64_t{1});
    bool opened = false;
    bool missing_noted = false;
    for (const std::string& line : storage_notes()) {
        opened = opened || lt_test::contains(line, "paquete.bin");
        missing_noted = missing_noted || lt_test::contains(line, "casilla 3");
    }
    LT_CHECK(opened && missing_noted);

    // Sin tablas de BCPack (o con un fichero que no vale) se dice por qué, en el informe.
    std::string why;
    LT_CHECK(!storage_use_bcpack_tables(work / "no-existe.bin"));
    LT_CHECK(!storage_bcpack_ready(why) && lt_test::contains(why, "no-existe.bin"));
    {
        std::ofstream wrong(work / "tablas-cortas.bin", std::ios::binary);
        wrong << "corto";
    }
    LT_CHECK(!storage_use_bcpack_tables(work / "tablas-cortas.bin"));
    LT_CHECK(!storage_bcpack_ready(why) && lt_test::contains(why, "tamaño"));
    bool reported = false;
    for (const std::string& line : storage_notes()) {
        reported = reported || lt_test::contains(line, "BCPack): sin tablas");
    }
    LT_CHECK(reported);
    storage_reset(StorageOptions{});
    memory_reset();
}

// La unidad con la que el juego nombra su carpeta. La letra se junta con la ruta aquí y
// no en cada cadena: escrita entera parecería una ruta de este equipo.
constexpr wchar_t title_drive = L'G';

std::wstring on_drive(const wchar_t* tail)
{
    return std::wstring(1, title_drive) + L":\\" + tail;
}

std::string read_all(HANDLE handle)
{
    char buffer[256];
    DWORD got = 0;
    ReadFile(handle, buffer, sizeof(buffer), &got, nullptr);
    return std::string(buffer, got);
}

void test_files(const fs::path& work)
{
    std::puts("-- ficheros");
    const fs::path title = work / "juego";
    const fs::path written = work / "escrito";
    std::error_code code;
    fs::create_directories(title / "datos", code);
    std::string error;
    const std::string original = "contenido original";
    LT_CHECK(lt::titledb::write_file(title / "datos" / "tabla.txt",
        std::vector<std::uint8_t>(original.begin(), original.end()), error));

    FilesOptions options;
    options.title_root = title;
    options.write_root = written;
    files_reset(options);
    LT_CHECK(files_configured());

    // La unidad del juego, con cualquiera de sus formas, es su carpeta; lo relativo, también.
    bool inside = false;
    LT_CHECK(files_resolve(on_drive(L"datos\\tabla.txt"), false, &inside) == title / "datos" / "tabla.txt" && inside);
    LT_CHECK(files_resolve((std::wstring(L"g") + L":/datos/tabla.txt"), false) == title / "datos" / "tabla.txt");
    LT_CHECK(files_resolve((std::wstring(L"\\\\?\\") + on_drive(L"datos\\tabla.txt")), false) == title / "datos" / "tabla.txt");
    LT_CHECK(files_resolve(L"datos\\tabla.txt", false) == title / "datos" / "tabla.txt");
    LT_CHECK(files_resolve(std::wstring(1, title_drive) + L":", false) == title);
    // Escribir dentro de la carpeta del juego va a la carpeta aparte.
    LT_CHECK(files_resolve(on_drive(L"datos\\nuevo.bin"), true) == written / "datos" / "nuevo.bin");
    // Subir con ".." no saca de la carpeta por la puerta de atrás: lo de fuera es de fuera.
    LT_CHECK(files_resolve(on_drive(L"..\\otro.txt"), true, &inside) == work / "otro.txt" && !inside);

    const auto exports = files_exports();
    const auto own = [&](const char* symbol) {
        for (const auto& entry : exports) {
            if (entry.symbol == symbol) {
                return entry.function;
            }
        }
        return static_cast<void*>(nullptr);
    };
    using CreateFn = HANDLE(WINAPI*)(const wchar_t*, DWORD, DWORD, SECURITY_ATTRIBUTES*, DWORD, DWORD, HANDLE);
    using AttributesFn = DWORD(WINAPI*)(const wchar_t*);
    using DeleteFn = BOOL(WINAPI*)(const wchar_t*);
    const auto create = reinterpret_cast<CreateFn>(own("CreateFileW"));
    const auto attributes = reinterpret_cast<AttributesFn>(own("GetFileAttributesW"));
    const auto remove = reinterpret_cast<DeleteFn>(own("DeleteFileW"));
    LT_CHECK(create != nullptr && attributes != nullptr && remove != nullptr);

    // Leer: sale de la carpeta del juego.
    HANDLE handle = create(on_drive(L"datos\\tabla.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    LT_CHECK(handle != INVALID_HANDLE_VALUE);
    LT_CHECK_EQ(read_all(handle), original);
    CloseHandle(handle);
    LT_CHECK(attributes(on_drive(L"datos\\tabla.txt").c_str()) != INVALID_FILE_ATTRIBUTES);
    LT_CHECK(attributes(on_drive(L"datos\\no-esta.txt").c_str()) == INVALID_FILE_ATTRIBUTES);

    // Crear un fichero nuevo: aparece aparte, y el juego lo ve en su unidad.
    handle = create(on_drive(L"datos\\nuevo.bin").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    LT_CHECK(handle != INVALID_HANDLE_VALUE);
    DWORD done = 0;
    WriteFile(handle, "abc", 3, &done, nullptr);
    CloseHandle(handle);
    LT_CHECK(fs::exists(written / "datos" / "nuevo.bin"));
    LT_CHECK(!fs::exists(title / "datos" / "nuevo.bin"));
    LT_CHECK(attributes(on_drive(L"datos\\nuevo.bin").c_str()) != INVALID_FILE_ATTRIBUTES);

    // Modificar un fichero del juego: se modifica una copia; el original no cambia.
    handle = create(on_drive(L"datos\\tabla.txt").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    LT_CHECK(handle != INVALID_HANDLE_VALUE);
    WriteFile(handle, "CAMBIADO", 8, &done, nullptr);
    CloseHandle(handle);
    handle = create(on_drive(L"datos\\tabla.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    LT_CHECK_EQ(read_all(handle), std::string("CAMBIADOo original"));
    CloseHandle(handle);
    std::vector<std::uint8_t> on_disk;
    LT_CHECK(lt::titledb::read_file(title / "datos" / "tabla.txt", on_disk, error));
    LT_CHECK(std::string(on_disk.begin(), on_disk.end()) == original);

    // "Abrir, y crear si no existe" sobre algo que no existe también va aparte.
    handle = create(on_drive(L"datos\\quiza.bin").c_str(), GENERIC_READ, 0, nullptr, OPEN_ALWAYS, 0, nullptr);
    LT_CHECK(handle != INVALID_HANDLE_VALUE);
    CloseHandle(handle);
    LT_CHECK(!fs::exists(title / "datos" / "quiza.bin") && fs::exists(written / "datos" / "quiza.bin"));

    // Borrar un fichero original no lo borra.
    remove(on_drive(L"datos\\tabla.txt").c_str());
    LT_CHECK(fs::exists(title / "datos" / "tabla.txt"));
    LT_CHECK(!files_notes().empty());
    files_reset(FilesOptions{});
    LT_CHECK(!files_configured());
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 2) {
        std::puts("uso: lt_console_storage_tests <carpeta de trabajo>");
        return 2;
    }
    const fs::path work = fs::absolute(argv[1]);
    std::error_code code;
    fs::remove_all(work, code);
    fs::create_directories(work / "datos", code);
    test_inflate();
    test_storage(work);
    test_files(work);
    return lt_test::finish("lt_console_storage");
}
