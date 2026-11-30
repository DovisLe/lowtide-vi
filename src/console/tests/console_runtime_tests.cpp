// Pruebas del motor de juego de la consola, sin el juego: la biblioteca se pide como lo
// hace el trozo enlazado en el juego, y cada área se usa por su objeto.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <windows.h>

#include "check.h"
#include "lt/console/runtime.h"

using namespace lt::console;
namespace fs = std::filesystem;

namespace {

struct Block {
    void* queue;
    void* context;
    void(WINAPI* callback)(Block*);
    std::uintptr_t internal[4];
};

using QueryFn = HRESULT(WINAPI*)(const RuntimeGuid*, const RuntimeGuid*, void**);

template <typename Method>
Method method(void* object, int index)
{
    return reinterpret_cast<Method>((*static_cast<void* const* const*>(object))[index]);
}

const RuntimeGuid queues{0x073b7dcb, 0x1fcf, 0x4030, {0x94, 0xbe, 0xe3, 0xc9, 0xeb, 0x62, 0x34, 0x28}}; // lt-guard: allow identificador público de interfaz
const RuntimeGuid users{0x01acd177, 0x91f9, 0x4763, {0xa3, 0x8e, 0xcc, 0xbb, 0x55, 0xce, 0x32, 0xe0}}; // lt-guard: allow identificador público de interfaz
const RuntimeGuid package_provider{0xaf406016, 0xe850, 0x4aa8, {0xa8, 0x8d, 0x2f, 0x3d, 0xcb, 0x9d, 0xac, 0x7e}}; // lt-guard: allow identificador público de interfaz
const RuntimeGuid package_iid{0x0b9d556e, 0xab70, 0x43f4, {0xba, 0xa0, 0x99, 0x99, 0xac, 0x4c, 0xb0, 0x40}}; // lt-guard: allow identificador público de interfaz
const RuntimeGuid storage_provider{0xf4faf4d4, 0x2d04, 0x4fce, {0xb3, 0xe0, 0x47, 0x4a, 0x71, 0x3a, 0x3e, 0x84}}; // lt-guard: allow identificador público de interfaz
const RuntimeGuid storage_iid{0x41a4e10c, 0x5a7e, 0x41d9, {0x8c, 0x37, 0x37, 0xbd, 0xe6, 0x2a, 0x07, 0xd6}}; // lt-guard: allow identificador público de interfaz
const RuntimeGuid saves_provider{0x704c3f58, 0xe629, 0x4cc2, {0xb1, 0x97, 0x30, 0x51, 0x1b, 0x99, 0x6f, 0xe2}}; // lt-guard: allow identificador público de interfaz
const RuntimeGuid store_provider{0x0dd112ac, 0x7c24, 0x448c, {0xb9, 0x2b, 0x39, 0x60, 0xfb, 0x5b, 0xd3, 0x0c}}; // lt-guard: allow identificador público de interfaz
const RuntimeGuid store_iid{0xb09d803c, 0x2414, 0x4a05, {0x82, 0xc6, 0x66, 0xdf, 0xdc, 0x9e, 0x9a, 0x44}}; // lt-guard: allow identificador público de interfaz

QueryFn g_query = nullptr;

void* object_of(const RuntimeGuid& provider, const RuntimeGuid& iid)
{
    void* out = nullptr;
    return g_query(&provider, &iid, &out) == S_OK ? out : nullptr;
}

std::atomic<int> g_ran{0};
std::atomic<int> g_canceled{0};
std::atomic<int> g_completed{0};

void WINAPI on_task(void*, bool canceled)
{
    (canceled ? g_canceled : g_ran).fetch_add(1);
}

void WINAPI on_complete(Block*)
{
    g_completed.fetch_add(1);
}

void test_library()
{
    std::puts("-- la biblioteca");
    const LibraryAnswerer answerer = runtime_answerer();
    void* handle = answerer.load(L"carpeta\\XGameRuntime.DLL");
    LT_CHECK(handle != nullptr);
    LT_CHECK(answerer.load(L"xgameruntime") == handle);
    LT_CHECK(answerer.load(L"kernel32.dll") == nullptr);
    for (const char* name : {"InitializeApiImpl", "InitializeApiImplEx", "InitializeApiImplEx2", "QueryApiImpl",
             "UninitializeApiImpl", "XErrorReport"}) {
        LT_CHECK(answerer.find(handle, name) != nullptr);
    }
    LT_CHECK(answerer.find(handle, "NoExiste") == nullptr);
    LT_CHECK(answerer.find(handle, "#1") == nullptr);
    using InitFn = HRESULT(WINAPI*)(std::uint64_t, std::uint64_t, std::uint64_t, const void*);
    LT_CHECK(reinterpret_cast<InitFn>(answerer.find(handle, "InitializeApiImplEx2"))(1, 2, 2, nullptr) == S_OK);
    g_query = reinterpret_cast<QueryFn>(answerer.find(handle, "QueryApiImpl"));

    // Un área que no existe falla sin tocar la salida, y queda apuntada.
    const RuntimeGuid unknown{1, 2, 3, {4, 4, 4, 4, 4, 4, 4, 4}};
    void* untouched = &g_ran;
    LT_CHECK(g_query(&unknown, &unknown, &untouched) < 0);
    LT_CHECK(untouched == &g_ran);
    LT_CHECK(object_of(queues, queues) != nullptr);
    bool noted = false;
    for (const RuntimeQuery& query : runtime_queries()) {
        noted = noted || (query.provider == unknown && query.area == nullptr);
    }
    LT_CHECK(noted);
}

void test_queues()
{
    std::puts("-- colas y llamadas");
    void* object = object_of(queues, queues);
    using CreateFn = HRESULT(WINAPI*)(void*, std::uint32_t, std::uint32_t, void**);
    using SubmitFn = HRESULT(WINAPI*)(void*, void*, std::uint32_t, void*, void(WINAPI*)(void*, bool));
    using DelayedFn = HRESULT(WINAPI*)(void*, void*, std::uint32_t, std::uint32_t, void*, void(WINAPI*)(void*, bool));
    using DispatchFn = bool(WINAPI*)(void*, void*, std::uint32_t, std::uint32_t);
    using CloseFn = void(WINAPI*)(void*, void*);
    using TerminateFn = HRESULT(WINAPI*)(void*, void*, std::uint8_t, void*, void(WINAPI*)(void*));
    using StatusFn = HRESULT(WINAPI*)(void*, Block*, std::uint8_t);

    void* queue = nullptr;
    LT_CHECK(method<CreateFn>(object, 12)(object, 0, 0, &queue) == S_OK && queue != nullptr); // a mano, a mano
    LT_CHECK(method<CreateFn>(object, 12)(object, 9, 0, &queue) == E_INVALIDARG);
    LT_CHECK(method<SubmitFn>(object, 18)(object, queue, 0, nullptr, &on_task) == S_OK);
    LT_CHECK_EQ(g_ran.load(), 0); // a mano: hasta que se despacha
    LT_CHECK(method<DispatchFn>(object, 16)(object, queue, 0, 0));
    LT_CHECK_EQ(g_ran.load(), 1);
    LT_CHECK(!method<DispatchFn>(object, 16)(object, queue, 0, 0));
    LT_CHECK(method<DelayedFn>(object, 19)(object, queue, 0, 20, nullptr, &on_task) == S_OK);
    LT_CHECK(method<DispatchFn>(object, 16)(object, queue, 0, 2000)); // llega tras su retraso
    LT_CHECK_EQ(g_ran.load(), 2);

    // Un usuario: la llamada acaba en el acto y su aviso de fin va al puerto de fin.
    void* user = object_of(users, users);
    LT_CHECK(user != nullptr);
    using AddFn = HRESULT(WINAPI*)(void*, std::uint32_t, Block*);
    using AddResultFn = HRESULT(WINAPI*)(void*, Block*, const void**);
    using GamertagFn = HRESULT(WINAPI*)(void*, const void*, std::uint32_t, std::size_t, char*, std::size_t*);
    Block block{};
    block.queue = queue;
    block.callback = &on_complete;
    LT_CHECK(method<AddFn>(user, 7)(user, 1, &block) == S_OK);
    LT_CHECK(method<StatusFn>(object, 3)(object, &block, 1) == S_OK);
    const void* handle = nullptr;
    LT_CHECK(method<AddResultFn>(user, 8)(user, &block, &handle) == S_OK && handle != nullptr);
    LT_CHECK_EQ(g_completed.load(), 0);
    LT_CHECK(method<DispatchFn>(object, 16)(object, queue, 1, 0));
    LT_CHECK_EQ(g_completed.load(), 1);
    char name[16] = {};
    std::size_t used = 0;
    LT_CHECK(method<GamertagFn>(user, 15)(user, handle, 0, sizeof(name), name, &used) == S_OK);
    LT_CHECK_EQ(std::string(name), std::string("Player"));
    LT_CHECK_EQ(used, std::size_t{7});

    // Terminar cancela lo que queda y no admite nada más.
    LT_CHECK(method<SubmitFn>(object, 18)(object, queue, 0, nullptr, &on_task) == S_OK);
    LT_CHECK(method<TerminateFn>(object, 22)(object, queue, 0, nullptr, nullptr) == S_OK);
    LT_CHECK_EQ(g_canceled.load(), 1);
    LT_CHECK(method<SubmitFn>(object, 18)(object, queue, 0, nullptr, &on_task) == E_ABORT);
    method<CloseFn>(object, 17)(object, queue);
}

void test_title(const fs::path& folder)
{
    std::puts("-- juego, paquete, almacenamiento, guardados y tienda");
    fs::create_directories(folder / "juego");
    {
        std::ofstream manifest(folder / "juego" / "MicrosoftGame.Config");
        manifest << "<Game><TitleId>1A2B3C4D</TitleId><StoreId>PRUEBA</StoreId>"
                    "<PersistentLocalStorage><SizeMB>64</SizeMB></PersistentLocalStorage></Game>";
    }
    RuntimeOptions options;
    options.title_folder = folder / "juego";
    options.storage_folder = folder / "almacenamiento";
    options.saves_folder = folder / "guardados";
    fs::create_directories(options.storage_folder);
    runtime_reset(options);

    void* package = object_of(package_provider, package_iid);
    LT_CHECK(package != nullptr);
    using IdFn = HRESULT(WINAPI*)(void*, std::size_t, char*);
    char id[33] = {};
    LT_CHECK(method<IdFn>(package, 3)(package, sizeof(id), id) == S_OK);
    LT_CHECK_EQ(std::string(id), std::string("1A2B3C4D"));

    void* storage = object_of(storage_provider, storage_iid);
    using PathFn = HRESULT(WINAPI*)(void*, std::size_t, char*, std::size_t*);
    char path[16] = {};
    LT_CHECK(method<PathFn>(storage, 4)(storage, sizeof(path), path, nullptr) == S_OK);
    std::string expected(1, 'T');
    expected += ':';
    expected += '\\';
    LT_CHECK_EQ(std::string(path), expected);
    struct Space {
        std::uint64_t available_free, total_free, used, total;
    } space{};
    using SpaceFn = HRESULT(WINAPI*)(void*, Space*);
    LT_CHECK(method<SpaceFn>(storage, 5)(storage, &space) == S_OK);
    LT_CHECK_EQ(space.total, std::uint64_t{64} << 20);

    // Guardados: un contenedor con un dato, leído de vuelta y borrado.
    void* saves = object_of(saves_provider, saves_provider);
    LT_CHECK(saves != nullptr);
    using InitFn = HRESULT(WINAPI*)(void*, const void*, const char*, bool, Block*);
    using InitResultFn = HRESULT(WINAPI*)(void*, Block*, void**);
    using ContainerFn = HRESULT(WINAPI*)(void*, void*, const char*, void**);
    using UpdateFn = HRESULT(WINAPI*)(void*, void*, const char*, void**);
    using WriteFn = HRESULT(WINAPI*)(void*, void*, const char*, const void*, std::size_t);
    using SubmitFn = HRESULT(WINAPI*)(void*, void*, Block*);
    using PlainResultFn = HRESULT(WINAPI*)(void*, Block*);
    using ReadFn = HRESULT(WINAPI*)(void*, void*, const char* const*, std::uint32_t*, std::size_t, std::uint8_t*);
    using DeleteFn = HRESULT(WINAPI*)(void*, void*, const char*, Block*);
    Block block{};
    void* provider = nullptr;
    LT_CHECK(method<InitFn>(saves, 4)(saves, nullptr, "", false, &block) == S_OK);
    LT_CHECK(method<InitResultFn>(saves, 5)(saves, &block, &provider) == S_OK && provider != nullptr);
    void* container = nullptr;
    LT_CHECK(method<ContainerFn>(saves, 16)(saves, provider, "..", &container) != S_OK);
    LT_CHECK(method<ContainerFn>(saves, 16)(saves, provider, "partida/Uno", &container) == S_OK);
    void* update = nullptr;
    LT_CHECK(method<UpdateFn>(saves, 23)(saves, container, "Partida uno", &update) == S_OK);
    const char data[] = "datos de la partida";
    LT_CHECK(method<WriteFn>(saves, 25)(saves, update, "Dato", data, sizeof(data)) == S_OK);
    block = Block{};
    LT_CHECK(method<SubmitFn>(saves, 28)(saves, update, &block) == S_OK);
    LT_CHECK(method<PlainResultFn>(saves, 29)(saves, &block) == S_OK);
    std::uint8_t buffer[256] = {};
    std::uint32_t count = 0;
    LT_CHECK(method<ReadFn>(saves, 20)(saves, container, nullptr, &count, sizeof(buffer), buffer) == S_OK);
    LT_CHECK_EQ(count, 1u);
    std::uintptr_t name_at = 0;
    std::uintptr_t data_at = 0;
    std::uint32_t size = 0;
    std::memcpy(&name_at, buffer, 8);
    std::memcpy(&size, buffer + 8, 4);
    std::memcpy(&data_at, buffer + 16, 8);
    LT_CHECK_EQ(std::string(reinterpret_cast<const char*>(name_at)), std::string("Dato"));
    LT_CHECK_EQ(size, static_cast<std::uint32_t>(sizeof(data)));
    LT_CHECK(std::memcmp(reinterpret_cast<const void*>(data_at), data, sizeof(data)) == 0);
    block = Block{};
    LT_CHECK(method<DeleteFn>(saves, 11)(saves, provider, "partida/Uno", &block) == S_OK);
    LT_CHECK(method<PlainResultFn>(saves, 12)(saves, &block) == S_OK);
    LT_CHECK(method<ReadFn>(saves, 20)(saves, container, nullptr, &count, sizeof(buffer), buffer) != S_OK);
    method<void(WINAPI*)(void*, void*)>(saves, 24)(saves, update);
    method<void(WINAPI*)(void*, void*)>(saves, 17)(saves, container);
    method<void(WINAPI*)(void*, void*)>(saves, 6)(saves, provider);

    // Tienda: la licencia del juego está activa; lo demás, sin conexión.
    void* store = object_of(store_provider, store_iid);
    LT_CHECK(store != nullptr);
    struct License {
        char sku[18];
        bool active, trial_owned, disc, trial;
        std::uint32_t seconds;
        char unique[64];
        std::int64_t expiration;
    } license{};
    using LicenseFn = HRESULT(WINAPI*)(void*, const void*, Block*);
    using LicenseResultFn = HRESULT(WINAPI*)(void*, Block*, License*);
    block = Block{};
    LT_CHECK(method<LicenseFn>(store, 28)(store, nullptr, &block) == S_OK);
    LT_CHECK(method<LicenseResultFn>(store, 29)(store, &block, &license) == S_OK);
    LT_CHECK(license.active && !license.trial);
    LT_CHECK_EQ(std::string(license.sku), std::string("PRUEBA/0010"));
    using UpdatesFn = HRESULT(WINAPI*)(void*, const void*, Block*);
    block = Block{};
    LT_CHECK(method<UpdatesFn>(store, 55)(store, nullptr, &block) == S_OK);
    LT_CHECK(method<PlainResultFn>(store, 54)(store, &block) < 0);
}

} // namespace

int main(int argc, char** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    const fs::path folder = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path() / "lt-runtime-tests";
    std::error_code code;
    fs::remove_all(folder, code);
    test_library();
    test_queues();
    test_title(folder);
    fs::remove_all(folder, code);
    return lt_test::finish("lt_console_runtime");
}
