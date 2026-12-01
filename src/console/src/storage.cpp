#include "lt/console/storage.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <thread>

#include <windows.h>

#include "lt/console/bcpack.h"
#include "lt/console/files.h"
#include "lt/console/inflate.h"
#include "lt/console/memory.h"

namespace lt::console {

namespace {

constexpr HRESULT end_of_file = static_cast<HRESULT>(0x80070026u);  // el fichero acaba antes
constexpr HRESULT invalid_data = static_cast<HRESULT>(0x8007000Du); // flujo comprimido erróneo
constexpr std::size_t page_bytes = std::size_t{64} << 10;

// Opciones de una petición.
constexpr std::uint64_t option_zlib = 1;
constexpr std::uint64_t option_bcpack = 0xFull << 1;            // formato de textura empaquetada
constexpr std::uint64_t option_page_destination = 1ull << 21;   // el destino es una lista de páginas
constexpr std::uint64_t option_memory_source = 1ull << 22;      // el origen es memoria, no un fichero

// La interfaz de fábrica que pide el juego.
constexpr GUID factory_id = {0x62959d11, 0xd45f, 0x4884, {0xa0, 0xa3, 0xf7, 0x86, 0x2e, 0xa2, 0x43, 0xae}};

// Lo que el juego pasa por cada lectura.
struct Request {
    std::uint64_t options;
    void* destination;         // una dirección o, con option_page_destination, una lista de números de página
    std::uint64_t page_offset; // sus 16 bits bajos: dónde empieza el destino en la primera página
    std::uint32_t destination_size;
    const void* source; // un objeto fichero nuestro o, con option_memory_source, una dirección
    std::uint64_t offset;
    std::uint32_t source_size;
    std::uint32_t intermediate_size; // tamaño entre las dos etapas de descompresión
    std::uint64_t tag;
    const char* name;
};
static_assert(sizeof(Request) == 72);

struct QueueDescription {
    std::uint64_t source_type;
    std::uint16_t capacity;
    std::int8_t priority;
    const char* name;
    std::uint64_t unknown;
};

// --- estado común ---------------------------------------------------------------

struct StatusArray;
struct Queue;

struct Item {
    bool is_status = false;
    Request request{};
    StatusArray* array = nullptr;
    std::uint32_t index = 0;
    enum class State : std::uint8_t { waiting, running, done } state = State::waiting;
    HRESULT result = S_OK;
};

struct Shared {
    std::mutex mutex;
    std::condition_variable work;     // hay peticiones que empezar
    std::condition_variable finished; // ha terminado alguna
    std::vector<Queue*> queues;
    std::vector<std::thread> workers;
    bool stopping = false;
    StorageOptions options;
    std::vector<std::string> notes;

    std::atomic<std::uint64_t> files_opened{0};
    std::atomic<std::uint64_t> files_missing{0};
    std::atomic<std::uint64_t> requests{0};
    std::atomic<std::uint64_t> requests_failed{0};
    std::atomic<std::uint64_t> bytes_read{0};
    std::atomic<std::uint64_t> bytes_written{0};
    std::atomic<std::uint64_t> queue_count{0};
};

// Las tablas de BCPack, cargadas al reiniciar; vacías con su motivo si no las hay.
std::shared_ptr<const bcpack::Tables> g_bcpack;
std::string g_bcpack_why = "no se ha dicho dónde están las tablas de BCPack";
std::atomic<unsigned long long> g_bcpack_requests{0};
std::atomic<unsigned long long> g_bcpack_bytes{0};
std::mutex g_bcpack_mutex;

std::shared_ptr<const bcpack::Tables> bcpack_tables(std::string& why)
{
    const std::lock_guard<std::mutex> lock(g_bcpack_mutex);
    why = g_bcpack_why;
    return g_bcpack;
}

Shared& shared()
{
    static Shared instance;
    return instance;
}

void note(std::string text)
{
    Shared& state = shared();
    const std::lock_guard<std::mutex> lock(state.mutex);
    if (state.notes.size() < 512 && std::find(state.notes.begin(), state.notes.end(), text) == state.notes.end()) {
        state.notes.push_back(std::move(text));
    }
}

// --- objetos ----------------------------------------------------------------------
//
// Cada objeto que ve el juego empieza por un puntero a su tabla de funciones. Lo demás
// es nuestro.

struct Object {
    const void* const* table = nullptr;
    std::atomic<std::uint32_t> references{1};
};

struct File : Object {
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::string name;
};

struct StatusArray : Object {
    std::vector<std::atomic<HRESULT>> entries;
    explicit StatusArray(std::size_t capacity) : entries(capacity) {}
};

struct Queue : Object {
    std::deque<std::unique_ptr<Item>> unsubmitted;
    std::deque<std::unique_ptr<Item>> submitted;
    HRESULT failure = S_OK; // el primer fallo desde la última entrada de estado
    std::size_t running = 0;
    bool closed = false;
    std::string name;
};

template <typename Function>
const void* slot(Function function)
{
    return reinterpret_cast<const void*>(function);
}

// Una función de un objeto que el juego llama y todavía no existe: queda apuntada.
template <int Kind, int Slot>
HRESULT WINAPI missing(void*)
{
    static constexpr const char* kinds[] = {"fábrica", "fichero", "tabla de estado", "cola"};
    note(std::string("función sin escribir: ") + kinds[Kind] + ", casilla " + std::to_string(Slot));
    return E_NOTIMPL;
}

ULONG WINAPI add_reference(Object* object)
{
    return object->references.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG WINAPI static_reference(Object*)
{
    return 1;
}

template <typename T>
ULONG WINAPI release(T* object)
{
    const std::uint32_t left = object->references.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (left == 0) {
        delete object;
    }
    return left;
}

ULONG WINAPI release_file(File* file)
{
    const std::uint32_t left = file->references.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (left == 0) {
        CloseHandle(file->handle);
        delete file;
    }
    return left;
}

HRESULT put(void** out, void* value)
{
    if (out == nullptr) {
        return E_INVALIDARG;
    }
    *out = value;
    return S_OK;
}

// --- ejecución de una petición ---------------------------------------------------

HRESULT read_file(const File& file, std::uint8_t* out, std::size_t size, std::uint64_t offset)
{
    std::size_t done = 0;
    while (done < size) {
        OVERLAPPED position{};
        position.Offset = static_cast<DWORD>(offset + done);
        position.OffsetHigh = static_cast<DWORD>((offset + done) >> 32);
        DWORD got = 0;
        const DWORD wanted = static_cast<DWORD>(std::min<std::size_t>(size - done, std::size_t{1} << 30));
        if (!ReadFile(file.handle, out + done, wanted, &got, &position)) {
            const DWORD error = GetLastError();
            return error == ERROR_HANDLE_EOF ? end_of_file : HRESULT_FROM_WIN32(error);
        }
        if (got == 0) {
            return end_of_file;
        }
        done += got;
    }
    shared().bytes_read.fetch_add(size, std::memory_order_relaxed);
    return S_OK;
}

HRESULT read_source(const Request& request, std::uint8_t* out, std::size_t size)
{
    if ((request.options & option_memory_source) != 0) {
        std::memcpy(out, request.source, size);
        return S_OK;
    }
    return read_file(*static_cast<const File*>(request.source), out, size, request.offset);
}

// Los números de página que la lista del juego tiene ahora mismo.
std::vector<std::size_t> read_list(const Request& request, std::size_t offset, std::size_t length)
{
    const auto* list = static_cast<const volatile std::size_t*>(request.destination);
    std::vector<std::size_t> pages((offset + length + page_bytes - 1) / page_bytes);
    for (std::size_t index = 0; index < pages.size(); ++index) {
        pages[index] = list[index];
    }
    return pages;
}

// Escribe `length` bytes ya preparados en el destino de la petición.
HRESULT write_destination(const Request& request, const std::uint8_t* data, std::size_t length)
{
    if ((request.options & option_page_destination) == 0) {
        std::memcpy(request.destination, data, length);
        return S_OK;
    }
    // El destino es un trozo de la tabla de páginas del propio juego, que él rellena al
    // enviar el lote. Puede no estar rellena todavía (se espera un poco) y puede cambiar
    // mientras se escribe (se escribe también en las páginas nuevas).
    const std::size_t offset = static_cast<std::size_t>(request.page_offset & 0xFFFF);
    std::vector<std::size_t> pages = read_list(request, offset, length);
    for (int waited = 0; waited < 1500 && !memory_pages_known(pages.data(), pages.size()); ++waited) {
        Sleep(1);
        pages = read_list(request, offset, length);
    }
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (!memory_write_pages(pages.data(), pages.size(), offset, data, length)) {
            return E_INVALIDARG;
        }
        std::vector<std::size_t> now = read_list(request, offset, length);
        if (now == pages || !memory_pages_known(now.data(), now.size())) {
            break;
        }
        pages = std::move(now);
    }
    return S_OK;
}

HRESULT execute(const Request& request)
{
    const std::uint64_t known = option_zlib | option_bcpack | option_page_destination | option_memory_source;
    if ((request.options & ~known) != 0) {
        note("petición con opciones sin escribir: " + std::to_string(request.options & ~known));
        return E_NOTIMPL;
    }
    if (request.source == nullptr || request.destination == nullptr) {
        return E_INVALIDARG;
    }
    // Bits 1 a 4: el formato BC de unos datos empaquetados en BCPack (0: ninguno).
    const int bc = static_cast<int>((request.options & option_bcpack) >> 1);
    std::shared_ptr<const bcpack::Tables> tables;
    if (bc != 0) {
        std::string why;
        tables = bcpack_tables(why);
        if (!tables) {
            note("petición de textura empaquetada (BCPack) sin poder hacerse: " + why);
            return E_NOTIMPL;
        }
    }
    const bool direct = (request.options & option_page_destination) == 0;
    if ((request.options & (option_zlib | option_bcpack)) == 0) {
        if (request.source_size > request.destination_size) {
            return E_INVALIDARG;
        }
        // Sin transformar y a una dirección: se lee derecho al destino.
        if (direct) {
            const HRESULT read = read_source(request, static_cast<std::uint8_t*>(request.destination), request.source_size);
            if (SUCCEEDED(read)) {
                shared().bytes_written.fetch_add(request.source_size, std::memory_order_relaxed);
            }
            return read;
        }
        std::vector<std::uint8_t> data(request.source_size);
        const HRESULT read = read_source(request, data.data(), data.size());
        if (FAILED(read)) {
            return read;
        }
        shared().bytes_written.fetch_add(data.size(), std::memory_order_relaxed);
        return write_destination(request, data.data(), data.size());
    }

    std::vector<std::uint8_t> packed;
    std::span<const std::uint8_t> source;
    if ((request.options & option_memory_source) != 0) {
        source = std::span(static_cast<const std::uint8_t*>(request.source), request.source_size);
    } else {
        packed.resize(request.source_size);
        const HRESULT read = read_source(request, packed.data(), packed.size());
        if (FAILED(read)) {
            return read;
        }
        source = packed;
    }
    // El orden de la consola: primero zlib, luego BCPack.
    std::vector<std::uint8_t> inflated;
    if (bc != 0 && (request.options & option_zlib) != 0) {
        inflated.resize(request.intermediate_size);
        const std::ptrdiff_t got = inflate_zlib(source, inflated);
        if (got < 0) {
            return invalid_data;
        }
        inflated.resize(static_cast<std::size_t>(got));
        source = inflated;
    }
    const auto transform = [&](std::span<std::uint8_t> out) -> std::ptrdiff_t {
        if (bc == 0) {
            return inflate_zlib(source, out);
        }
        std::string why;
        if (!bcpack::decode(bc, source, out, *tables, why)) {
            note("textura empaquetada (BCPack) que no se pudo deshacer: " + why);
            return -1;
        }
        g_bcpack_requests.fetch_add(1, std::memory_order_relaxed);
        g_bcpack_bytes.fetch_add(out.size(), std::memory_order_relaxed);
        return static_cast<std::ptrdiff_t>(out.size());
    };
    std::ptrdiff_t produced = -1;
    if (direct) {
        produced = transform(std::span(static_cast<std::uint8_t*>(request.destination), request.destination_size));
        if (produced < 0) {
            return invalid_data;
        }
        shared().bytes_written.fetch_add(static_cast<std::uint64_t>(produced), std::memory_order_relaxed);
        return S_OK;
    }
    std::vector<std::uint8_t> data(request.destination_size);
    produced = transform(data);
    if (produced < 0) {
        return invalid_data;
    }
    shared().bytes_written.fetch_add(static_cast<std::uint64_t>(produced), std::memory_order_relaxed);
    return write_destination(request, data.data(), static_cast<std::size_t>(produced));
}

// --- colas ------------------------------------------------------------------------

// Da por terminado, en orden, lo que ya se puede: una entrada de estado se escribe
// cuando ha acabado todo lo que se encoló antes que ella en su cola, con el primer
// fallo desde la entrada anterior, o con éxito.
void retire(Queue& queue)
{
    while (!queue.submitted.empty()) {
        Item& front = *queue.submitted.front();
        if (front.is_status) {
            front.array->entries[front.index].store(queue.failure, std::memory_order_release);
            queue.failure = S_OK;
            release(front.array);
        } else if (front.state == Item::State::done) {
            if (FAILED(front.result) && SUCCEEDED(queue.failure)) {
                queue.failure = front.result;
            }
        } else {
            break;
        }
        queue.submitted.pop_front();
    }
}

void work()
{
    Shared& state = shared();
    std::unique_lock<std::mutex> lock(state.mutex);
    std::size_t turn = 0;
    for (;;) {
        Item* next = nullptr;
        Queue* owner = nullptr;
        // Las colas se atienden por turnos; dentro de una, en el orden en que se encoló.
        for (std::size_t tried = 0; tried < state.queues.size() && next == nullptr; ++tried) {
            Queue* queue = state.queues[(turn + tried) % state.queues.size()];
            for (const auto& item : queue->submitted) {
                if (!item->is_status && item->state == Item::State::waiting) {
                    next = item.get();
                    owner = queue;
                    break;
                }
            }
        }
        if (next == nullptr) {
            if (state.stopping) {
                return;
            }
            state.work.wait(lock);
            continue;
        }
        ++turn;
        next->state = Item::State::running;
        ++owner->running;
        const Request request = next->request;
        lock.unlock();
        const HRESULT result = execute(request);
        state.requests.fetch_add(1, std::memory_order_relaxed);
        if (FAILED(result)) {
            state.requests_failed.fetch_add(1, std::memory_order_relaxed);
            char code[16];
            std::snprintf(code, sizeof(code), "%#lx", static_cast<unsigned long>(result));
            note(std::string("petición fallida (") + code + ")" + (request.name != nullptr ? std::string(": ") + request.name : ""));
        }
        lock.lock();
        next->result = result;
        next->state = Item::State::done;
        --owner->running;
        retire(*owner);
        state.finished.notify_all();
    }
}

void start_workers()
{
    Shared& state = shared();
    if (!state.workers.empty()) {
        return;
    }
    unsigned count = state.options.workers;
    if (count == 0) {
        count = std::clamp(std::thread::hardware_concurrency(), 2u, 8u);
    }
    for (unsigned index = 0; index < count; ++index) {
        state.workers.emplace_back(work);
    }
}

void WINAPI enqueue_request(Queue* queue, const Request* request)
{
    if (request == nullptr) {
        return;
    }
    auto item = std::make_unique<Item>();
    item->request = *request;
    const std::lock_guard<std::mutex> lock(shared().mutex);
    if (!queue->closed) {
        queue->unsubmitted.push_back(std::move(item));
    }
}

void WINAPI enqueue_status(Queue* queue, StatusArray* array, std::uint32_t index)
{
    if (array == nullptr || index >= array->entries.size()) {
        return;
    }
    array->entries[index].store(E_PENDING, std::memory_order_release);
    add_reference(array);
    auto item = std::make_unique<Item>();
    item->is_status = true;
    item->array = array;
    item->index = index;
    const std::lock_guard<std::mutex> lock(shared().mutex);
    queue->unsubmitted.push_back(std::move(item));
}

// Las peticiones empiezan al enviar la cola, no antes: el juego prepara el destino de
// un lote (muestra sus páginas, rellena sus listas) dentro de su propio envío.
void WINAPI submit(Queue* queue)
{
    Shared& state = shared();
    const std::lock_guard<std::mutex> lock(state.mutex);
    while (!queue->unsubmitted.empty()) {
        queue->submitted.push_back(std::move(queue->unsubmitted.front()));
        queue->unsubmitted.pop_front();
    }
    retire(*queue);
    start_workers();
    state.work.notify_all();
}

// Termina la cola, tenga las referencias que tenga: lo que no ha empezado no termina
// nunca, y vuelve cuando acaban las lecturas ya en marcha.
void WINAPI close_queue(Queue* queue)
{
    Shared& state = shared();
    std::unique_lock<std::mutex> lock(state.mutex);
    queue->closed = true;
    queue->unsubmitted.clear();
    const auto idle = [&] { return queue->running == 0; };
    state.finished.wait(lock, idle);
    for (const auto& item : queue->submitted) {
        if (item->is_status) {
            release(item->array);
        }
    }
    queue->submitted.clear();
}

ULONG WINAPI release_queue(Queue* queue)
{
    const std::uint32_t left = queue->references.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (left == 0) {
        close_queue(queue);
        Shared& state = shared();
        {
            const std::lock_guard<std::mutex> lock(state.mutex);
            std::erase(state.queues, queue);
        }
        delete queue;
    }
    return left;
}

const void* const queue_table[12] = {
    slot(&missing<3, 0>),  slot(&add_reference),   slot(&release_queue),
    slot(&enqueue_request), slot(&enqueue_status), slot(&missing<3, 5>),
    slot(&submit),          slot(&missing<3, 7>),  slot(&close_queue),
    slot(&missing<3, 9>),   slot(&missing<3, 10>), slot(&missing<3, 11>),
};

// --- tabla de estado ----------------------------------------------------------------

HRESULT WINAPI status_result(StatusArray* array, std::uint32_t index)
{
    return index < array->entries.size() ? array->entries[index].load(std::memory_order_acquire) : E_INVALIDARG;
}

// El juego consulta esto en un bucle con pausas, y no mira el resultado en sí.
bool WINAPI is_complete(StatusArray* array, std::uint32_t index)
{
    return status_result(array, index) != E_PENDING;
}

const void* const status_table[5] = {
    slot(&missing<2, 0>), slot(&add_reference), slot(&release<StatusArray>), slot(&is_complete), slot(&status_result),
};

// --- ficheros y fábrica -------------------------------------------------------------

const void* const file_table[8] = {
    slot(&missing<1, 0>), slot(&add_reference),  slot(&release_file),   slot(&missing<1, 3>),
    slot(&missing<1, 4>), slot(&missing<1, 5>), slot(&missing<1, 6>), slot(&missing<1, 7>),
};

std::string narrow(const std::wstring& text)
{
    std::string out;
    for (const wchar_t c : text) {
        out.push_back(c < 128 ? static_cast<char>(c) : '?');
    }
    return out;
}

HRESULT WINAPI open_file(Object*, const wchar_t* path, const GUID*, void** out)
{
    if (path == nullptr) {
        return E_INVALIDARG;
    }
    // Con la pieza de ficheros en marcha, las rutas siguen sus reglas: la carpeta del
    // juego, y antes lo que el juego haya escrito aparte.
    const std::filesystem::path host_path = files_configured() ? files_resolve(path, false) : storage_resolve(path);
    // Solo lectura, siempre: son los ficheros originales del juego.
    const HANDLE handle = CreateFileW(host_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        shared().files_missing.fetch_add(1, std::memory_order_relaxed);
        note("fichero que no se encuentra: " + narrow(path));
        return HRESULT_FROM_WIN32(error);
    }
    auto* file = new File();
    file->table = file_table;
    file->handle = handle;
    file->name = narrow(path);
    shared().files_opened.fetch_add(1, std::memory_order_relaxed);
    note("fichero abierto: " + file->name);
    return put(out, file);
}

HRESULT WINAPI create_status_array(Object*, std::uint32_t capacity, const char*, const GUID*, void** out)
{
    auto* array = new StatusArray(capacity);
    array->table = status_table;
    for (auto& entry : array->entries) {
        entry.store(S_OK, std::memory_order_relaxed);
    }
    return put(out, array);
}

HRESULT WINAPI create_queue(Object*, const QueueDescription* description, const GUID*, void** out)
{
    if (description == nullptr) {
        return E_INVALIDARG;
    }
    auto* queue = new Queue();
    queue->table = queue_table;
    queue->name = description->name != nullptr ? description->name : "";
    Shared& state = shared();
    {
        const std::lock_guard<std::mutex> lock(state.mutex);
        state.queues.push_back(queue);
    }
    state.queue_count.fetch_add(1, std::memory_order_relaxed);
    return put(out, queue);
}

// El juego pide un tamaño de zona intermedia y se detiene si esto falla. Aquí no hay
// tal zona: cada petición trae la suya.
HRESULT WINAPI set_staging_buffer_size(Object*, std::uint32_t)
{
    return S_OK;
}

const void* const factory_table[16] = {
    slot(&missing<0, 0>),   slot(&static_reference),    slot(&static_reference), slot(&missing<0, 3>),
    slot(&open_file),       slot(&create_status_array), slot(&missing<0, 6>),    slot(&missing<0, 7>),
    slot(&set_staging_buffer_size), slot(&missing<0, 9>), slot(&create_queue),  slot(&missing<0, 11>),
    slot(&missing<0, 12>),  slot(&missing<0, 13>),      slot(&missing<0, 14>),   slot(&missing<0, 15>),
};

Object g_factory;

HRESULT WINAPI DStorageGetFactory(const GUID* id, void** out)
{
    if (id == nullptr || std::memcmp(id, &factory_id, sizeof(GUID)) != 0) {
        note("se pide una interfaz de fábrica que no se conoce");
        return E_NOINTERFACE;
    }
    g_factory.table = factory_table;
    return put(out, &g_factory);
}

} // namespace

void storage_reset(const StorageOptions& options)
{
    Shared& state = shared();
    std::vector<std::thread> workers;
    {
        const std::lock_guard<std::mutex> lock(state.mutex);
        state.stopping = true;
        workers.swap(state.workers);
        state.work.notify_all();
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    const std::lock_guard<std::mutex> lock(state.mutex);
    state.stopping = false;
    state.queues.clear();
    state.notes.clear();
    state.options = options;
    state.files_opened = 0;
    state.files_missing = 0;
    state.requests = 0;
    state.requests_failed = 0;
    state.bytes_read = 0;
    state.bytes_written = 0;
    state.queue_count = 0;
    storage_use_bcpack_tables(options.bcpack_tables);
}

bool storage_use_bcpack_tables(const std::filesystem::path& file)
{
    std::string why;
    std::unique_ptr<bcpack::Tables> loaded = file.empty() ? nullptr : bcpack::load_tables(file, why);
    const std::lock_guard<std::mutex> tables_lock(g_bcpack_mutex);
    const bool ready = loaded != nullptr;
    g_bcpack = std::move(loaded);
    g_bcpack_why = file.empty() ? "no se ha dicho dónde están las tablas de BCPack" : why + " (" + file.filename().string() + ")";
    g_bcpack_requests = 0;
    g_bcpack_bytes = 0;
    return ready;
}

bool storage_bcpack_ready(std::string& why)
{
    return bcpack_tables(why) != nullptr;
}

std::vector<loader::OwnExport> storage_exports()
{
    return {loader::OwnExport{"xcrdapi.dll", "DStorageGetFactory", reinterpret_cast<void*>(&DStorageGetFactory)}};
}

StorageTotals storage_totals()
{
    const Shared& state = shared();
    StorageTotals totals;
    totals.files_opened = state.files_opened.load();
    totals.files_missing = state.files_missing.load();
    totals.requests = state.requests.load();
    totals.requests_failed = state.requests_failed.load();
    totals.bytes_read = state.bytes_read.load();
    totals.bytes_written = state.bytes_written.load();
    totals.queues = state.queue_count.load();
    return totals;
}

std::vector<std::string> storage_notes()
{
    std::string why;
    const bool ready = bcpack_tables(why) != nullptr;
    char line[200];
    std::snprintf(line, sizeof(line), "texturas empaquetadas (BCPack): %llu deshechas, %.1f MiB",
        g_bcpack_requests.load(), static_cast<double>(g_bcpack_bytes.load()) / (1024.0 * 1024.0));
    std::vector<std::string> notes{ready ? std::string(line) : "texturas empaquetadas (BCPack): sin tablas, " + why};
    Shared& state = shared();
    const std::lock_guard<std::mutex> lock(state.mutex);
    notes.insert(notes.end(), state.notes.begin(), state.notes.end());
    return notes;
}

std::filesystem::path storage_resolve(const std::wstring& title_path)
{
    // Una ruta sin unidad es relativa a la carpeta del juego. Una ruta con unidad se
    // toma tal cual: todavía no se sabe con qué unidades nombra el juego sus ficheros.
    const std::filesystem::path given(title_path);
    if (given.is_absolute()) {
        return given;
    }
    std::wstring relative = title_path;
    while (!relative.empty() && (relative.front() == L'\\' || relative.front() == L'/')) {
        relative.erase(relative.begin());
    }
    return shared().options.root / relative;
}

} // namespace lt::console
