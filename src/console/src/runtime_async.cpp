// Colas de tareas (XTaskQueue) y llamadas asíncronas (XAsync) del motor de juego.
//
// Como dice la interfaz pública: una cola tiene un puerto de trabajo y otro de fin, y
// cada uno se atiende a mano (el juego llama a despachar), en un grupo de hilos, en un
// solo hilo por orden o en el acto en el hilo que lo pide. Una cola nula es la del
// proceso. La zona de sistema de un bloque asíncrono guarda su estado y el tamaño de su
// resultado, así que se leen aunque lo nuestro de la llamada ya no exista.
// Comportamiento de cool_fox, `crates/victory-hle/src/modules/xasync.rs`.
#include "runtime_areas.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace lt::console {

namespace {

constexpr HRESULT e_pending = E_PENDING;
constexpr HRESULT e_abort = E_ABORT;
constexpr HRESULT e_illegal_method_call = E_ILLEGAL_METHOD_CALL;
const HRESULT e_not_sufficient_buffer = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);

constexpr std::uint32_t work_port = 0;
constexpr std::uint32_t completion_port = 1;
constexpr std::uint32_t infinite = UINT32_MAX;

using Callback = void(WINAPI*)(void* context, bool canceled);
using MonitorCallback = void(WINAPI*)(void* context, void* queue, std::uint32_t port);
using TerminatedCallback = void(WINAPI*)(void* context);

enum class Mode { manual, thread_pool, serialized, immediate };

bool mode_of(std::uint32_t raw, Mode& out)
{
    if (raw > 3) {
        return false;
    }
    out = static_cast<Mode>(raw);
    return true;
}

// Un aviso del juego y su contexto.
struct Task {
    void* context = nullptr;
    Callback callback = nullptr;

    void run(bool canceled) const { callback(context, canceled); }
};

// El grupo de hilos: los libres se reutilizan y se abre uno nuevo cuando esperan más
// tareas que hilos libres, para que un aviso que espera a otro no lo deje sin hilo.
struct Pool {
    std::mutex mutex;
    std::deque<Task> tasks;
    std::size_t idle = 0;
    std::condition_variable ready;

    void submit(const Task& task)
    {
        const std::lock_guard<std::mutex> lock(mutex);
        tasks.push_back(task);
        if (tasks.size() > idle) {
            std::thread([this] { work(); }).detach();
        } else {
            ready.notify_one();
        }
    }

    void work()
    {
        std::unique_lock<std::mutex> lock(mutex);
        for (;;) {
            while (tasks.empty()) {
                ++idle;
                ready.wait(lock);
                --idle;
            }
            const Task task = tasks.front();
            tasks.pop_front();
            lock.unlock();
            task.run(false);
            lock.lock();
        }
    }
};

Pool& pool()
{
    static Pool* instance = new Pool; // nunca se destruye: sus hilos viven lo que el proceso
    return *instance;
}

struct Port : std::enable_shared_from_this<Port> {
    Mode mode = Mode::manual;
    std::mutex mutex;
    std::deque<Task> tasks;
    std::condition_variable ready;

    void submit(const Task& task)
    {
        switch (mode) {
        case Mode::immediate:
            task.run(false);
            break;
        case Mode::thread_pool:
            pool().submit(task);
            break;
        default: {
            const std::lock_guard<std::mutex> lock(mutex);
            tasks.push_back(task);
            ready.notify_one();
        }
        }
    }

    // La siguiente tarea, esperando hasta `timeout_ms` o hasta que `ended` diga que no
    // vendrá ninguna.
    template <typename Ended>
    bool take(std::uint32_t timeout_ms, Ended ended, Task& out)
    {
        std::unique_lock<std::mutex> lock(mutex);
        const auto waiting = [&] { return tasks.empty() && !ended(); };
        if (timeout_ms == infinite) {
            ready.wait(lock, [&] { return !waiting(); });
        } else {
            ready.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] { return !waiting(); });
        }
        if (tasks.empty()) {
            return false;
        }
        out = tasks.front();
        tasks.pop_front();
        return true;
    }
};

std::shared_ptr<Port> new_port(Mode mode)
{
    auto port = std::make_shared<Port>();
    port->mode = mode;
    if (mode == Mode::serialized) {
        // El hilo acaba cuando solo él guarda el puerto y no queda nada por hacer.
        std::thread([port]() mutable {
            for (;;) {
                Task task;
                if (port->take(1000, [] { return false; }, task)) {
                    task.run(false);
                } else if (port.use_count() == 1) {
                    break;
                }
            }
        }).detach();
    }
    return port;
}

// Una cola: su manejador es su dirección, con cuenta de referencias propia; duplicar y
// cerrar el manejador suben y bajan la cuenta.
struct Queue {
    std::atomic<long> references{1};
    std::shared_ptr<Port> ports[2];
    std::mutex mutex;
    std::vector<std::tuple<std::uint64_t, void*, MonitorCallback>> monitors;
    std::atomic<bool> terminated{false};
    std::map<std::uint64_t, Task> delayed; // avisos esperando su retraso
};

void acquire(Queue* queue)
{
    queue->references.fetch_add(1, std::memory_order_relaxed);
}

void release(Queue* queue)
{
    if (queue != nullptr && queue->references.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        delete queue;
    }
}

// Una referencia a una cola, que se suelta al salir.
struct QueueRef {
    Queue* queue = nullptr;
    QueueRef() = default;
    explicit QueueRef(Queue* adopted) : queue(adopted) {}
    QueueRef(const QueueRef&) = delete;
    QueueRef& operator=(const QueueRef&) = delete;
    QueueRef(QueueRef&& other) noexcept : queue(other.queue) { other.queue = nullptr; }
    ~QueueRef() { release(queue); }
    Queue* operator->() const { return queue; }
    explicit operator bool() const { return queue != nullptr; }
    // Un manejador nuevo para el juego.
    Queue* hand_out() const
    {
        acquire(queue);
        return queue;
    }
};

Queue* new_queue(std::shared_ptr<Port> work, std::shared_ptr<Port> completion)
{
    Queue* queue = new Queue;
    queue->ports[0] = std::move(work);
    queue->ports[1] = std::move(completion);
    return queue;
}

void deliver(Queue* queue, std::uint32_t port, const Task& task)
{
    queue->ports[port]->submit(task);
    std::vector<std::tuple<std::uint64_t, void*, MonitorCallback>> monitors;
    {
        const std::lock_guard<std::mutex> lock(queue->mutex);
        monitors = queue->monitors; // copiados: un vigilante puede quitarse a sí mismo
    }
    for (const auto& [token, context, callback] : monitors) {
        callback(context, queue, port);
    }
}

std::atomic<std::uint64_t> g_next_delayed{0};

HRESULT submit(Queue* queue, std::uint32_t port, std::uint32_t delay_ms, const Task& task)
{
    if (port > completion_port) {
        return E_INVALIDARG;
    }
    if (queue->terminated.load(std::memory_order_acquire)) {
        return e_abort;
    }
    if (delay_ms == 0) {
        deliver(queue, port, task);
        return S_OK;
    }
    const std::uint64_t id = g_next_delayed.fetch_add(1, std::memory_order_relaxed);
    {
        // Se mira otra vez con el cerrojo que vacía la terminación: o se cancela con los
        // demás o se rechaza.
        const std::lock_guard<std::mutex> lock(queue->mutex);
        if (queue->terminated.load(std::memory_order_acquire)) {
            return e_abort;
        }
        queue->delayed[id] = task;
    }
    acquire(queue);
    std::thread([queue, port, delay_ms, id] {
        std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
        Task found;
        bool still = false;
        {
            const std::lock_guard<std::mutex> lock(queue->mutex);
            const auto it = queue->delayed.find(id);
            if (it != queue->delayed.end()) {
                found = it->second;
                queue->delayed.erase(it);
                still = true;
            }
        }
        if (still) {
            deliver(queue, port, found);
        }
        release(queue);
    }).detach();
    return S_OK;
}

// La cola del proceso: sin crear hasta que se usa (entonces de grupo de hilos), o
// quitada por el juego.
std::mutex g_process_mutex;
bool g_process_set = false;
Queue* g_process_queue = nullptr;

QueueRef process_queue()
{
    const std::lock_guard<std::mutex> lock(g_process_mutex);
    if (!g_process_set) {
        g_process_queue = new_queue(new_port(Mode::thread_pool), new_port(Mode::thread_pool));
        g_process_set = true;
    }
    if (g_process_queue == nullptr) {
        return QueueRef();
    }
    acquire(g_process_queue);
    return QueueRef(g_process_queue);
}

// Una referencia nueva a la cola de un manejador (nulo: la del proceso).
QueueRef queue_of(void* handle)
{
    if (handle == nullptr) {
        return process_queue();
    }
    Queue* queue = static_cast<Queue*>(handle);
    acquire(queue);
    return QueueRef(queue);
}

std::atomic<std::uint64_t> g_next_token{1};

// --- llamadas asíncronas ------------------------------------------------------------------

// Una llamada en marcha, hasta que se recoge su resultado o falla.
struct Call {
    AsyncProvider provider = nullptr;
    void* context = nullptr;
    const void* identity = nullptr;
    std::mutex mutex;
    bool done = false;
    std::condition_variable finished;

    HRESULT call(std::uint32_t operation, AsyncBlock* block, std::size_t size = 0, void* buffer = nullptr) const
    {
        const AsyncProviderData data{block, size, buffer, context};
        return provider(operation, &data);
    }
};

std::mutex g_calls_mutex;
std::unordered_map<AsyncBlock*, std::shared_ptr<Call>> g_calls;

std::shared_ptr<Call> call_of(AsyncBlock* block)
{
    const std::lock_guard<std::mutex> lock(g_calls_mutex);
    const auto it = g_calls.find(block);
    return it == g_calls.end() ? nullptr : it->second;
}

// Si `call` sigue siendo la llamada del bloque: acabada, el juego puede empezar otra.
bool is_current(const std::shared_ptr<Call>& call, AsyncBlock* block)
{
    const std::lock_guard<std::mutex> lock(g_calls_mutex);
    const auto it = g_calls.find(block);
    return it != g_calls.end() && it->second == call;
}

std::atomic<std::uintptr_t>& status_word(AsyncBlock* block)
{
    return *reinterpret_cast<std::atomic<std::uintptr_t>*>(&block->internal[1]);
}

std::atomic<std::uintptr_t>& size_word(AsyncBlock* block)
{
    return *reinterpret_cast<std::atomic<std::uintptr_t>*>(&block->internal[2]);
}

HRESULT status_of(AsyncBlock* block)
{
    return static_cast<HRESULT>(static_cast<std::uint32_t>(status_word(block).load(std::memory_order_acquire)));
}

// Si la zona de sistema del bloque está a cero, como la de un bloque sin usar.
bool zeroed(AsyncBlock* block)
{
    for (const std::uintptr_t word : block->internal) {
        if (*reinterpret_cast<volatile const std::uintptr_t*>(&word) != 0) {
            return false;
        }
    }
    return true;
}

void release_call(AsyncBlock* block)
{
    std::shared_ptr<Call> removed;
    {
        // Sin el cerrojo mientras corre el proveedor: puede llamarnos.
        const std::lock_guard<std::mutex> lock(g_calls_mutex);
        const auto it = g_calls.find(block);
        if (it != g_calls.end()) {
            removed = it->second;
            g_calls.erase(it);
        }
    }
    if (removed) {
        removed->call(async_operation::cleanup, block);
    }
}

void WINAPI run_completion(void* context, bool)
{
    auto* block = static_cast<AsyncBlock*>(context);
    if (block->callback != nullptr) {
        block->callback(block);
    }
}

// Apunta el resultado (gana el primero), despierta a quien espera y pone el aviso de fin
// en el puerto de fin del bloque. Las nuestras nombran su llamada, no el bloque: el
// juego puede haber empezado ya otra en el mismo bloque.
void complete_call(Call& call, AsyncBlock* block, HRESULT result, std::size_t required_size)
{
    if (result == e_pending) {
        return;
    }
    std::unique_lock<std::mutex> lock(call.mutex);
    if (call.done) {
        return;
    }
    // Leído antes de publicar: con el estado puesto, el juego puede liberar el bloque.
    void* const handle = block->queue;
    const auto routine = block->callback;
    if (result < 0 || required_size == 0) {
        release_call(block);
    }
    size_word(block).store(required_size, std::memory_order_release);
    status_word(block).store(static_cast<std::uint32_t>(result), std::memory_order_release);
    call.done = true;
    call.finished.notify_all();
    lock.unlock();
    if (routine != nullptr) {
        const Task task{block, &run_completion};
        QueueRef queue = queue_of(handle);
        if (!queue || submit(queue.queue, completion_port, 0, task) != S_OK) {
            task.run(true);
        }
    }
}

struct ScheduledWork {
    std::shared_ptr<Call> call;
    AsyncBlock* block;
};

void WINAPI run_scheduled(void* context, bool canceled)
{
    std::unique_ptr<ScheduledWork> work(static_cast<ScheduledWork*>(context));
    if (!is_current(work->call, work->block)) {
        return;
    }
    const HRESULT result = canceled ? e_abort : work->call->call(async_operation::do_work, work->block);
    complete_call(*work->call, work->block, result, 0);
}

// Lo que reparten `async_finished_with`: un error, o los bytes del resultado.
struct FinishedData {
    HRESULT code = S_OK;
    std::vector<std::uint8_t> bytes;
};

HRESULT WINAPI finished_provider(std::uint32_t operation, const AsyncProviderData* data)
{
    auto* result = static_cast<FinishedData*>(data->context);
    switch (operation) {
    case async_operation::cleanup:
        delete result;
        break;
    case async_operation::begin: {
        // Copiado antes: completar puede limpiar.
        const HRESULT code = result->code;
        const std::size_t size = code < 0 ? 0 : result->bytes.size();
        async_complete(data->block, code, size);
        break;
    }
    case async_operation::get_result:
        if (result->code >= 0 && !result->bytes.empty()) {
            std::memcpy(data->buffer, result->bytes.data(), result->bytes.size());
        }
        break;
    default:
        break;
    }
    return S_OK;
}

HRESULT finished_any(AsyncBlock* block, const void* identity, FinishedData* data)
{
    const HRESULT code = async_begin(block, data, identity, nullptr, &finished_provider);
    if (code < 0) {
        delete data; // rechazada antes de existir: no habrá limpieza
    }
    return code;
}

using Work = HRESULT(WINAPI*)(AsyncBlock*);

HRESULT WINAPI run_provider(std::uint32_t operation, const AsyncProviderData* data)
{
    switch (operation) {
    case async_operation::begin:
        return async_schedule(data->block, 0);
    case async_operation::do_work:
        return reinterpret_cast<Work>(data->context)(data->block);
    default:
        return S_OK;
    }
}

// Corre `work` en el puerto de trabajo del bloque como llamada propia; lo que devuelve es
// el resultado de la llamada.
HRESULT async_run(AsyncBlock* block, Work work)
{
    if (work == nullptr) {
        return E_INVALIDARG;
    }
    static const char identity = 0;
    return async_begin(block, reinterpret_cast<void*>(work), &identity, nullptr, &run_provider);
}

// --- colas, como funciones -----------------------------------------------------------------

HRESULT queue_create(std::uint32_t work, std::uint32_t completion, void** out)
{
    Mode work_mode;
    Mode completion_mode;
    if (!mode_of(work, work_mode) || !mode_of(completion, completion_mode) || out == nullptr) {
        return E_INVALIDARG;
    }
    *out = new_queue(new_port(work_mode), new_port(completion_mode));
    return S_OK;
}

// El manejador de un puerto es el puerto, que su cola mantiene vivo.
HRESULT queue_get_port(void* handle, std::uint32_t port, void** out)
{
    QueueRef queue = queue_of(handle);
    if (!queue || port > completion_port || out == nullptr) {
        return E_INVALIDARG;
    }
    *out = queue->ports[port].get();
    return S_OK;
}

HRESULT queue_create_composite(void* work, void* completion, void** out)
{
    if (work == nullptr || completion == nullptr || out == nullptr) {
        return E_INVALIDARG;
    }
    *out = new_queue(static_cast<Port*>(work)->shared_from_this(), static_cast<Port*>(completion)->shared_from_this());
    return S_OK;
}

HRESULT queue_duplicate(void* handle, void** out)
{
    QueueRef queue = queue_of(handle);
    if (!queue || out == nullptr) {
        return E_INVALIDARG;
    }
    *out = queue.hand_out();
    return S_OK;
}

void queue_close(void* handle)
{
    if (handle != nullptr) {
        release(static_cast<Queue*>(handle));
    }
}

// Corre un aviso de un puerto a mano; falso si no llegó ninguno a tiempo o no puede
// llegar: la cola está terminada (eso acaba una espera en curso, como espera el bucle de
// un hilo despachador).
bool queue_dispatch(void* handle, std::uint32_t port, std::uint32_t timeout_ms)
{
    QueueRef queue = queue_of(handle);
    if (!queue || port > completion_port) {
        return false;
    }
    Port& one = *queue->ports[port];
    if (one.mode != Mode::manual) {
        return false;
    }
    Task task;
    Queue* const raw = queue.queue;
    if (!one.take(timeout_ms, [raw] { return raw->terminated.load(std::memory_order_acquire); }, task)) {
        return false;
    }
    task.run(false);
    return true;
}

HRESULT queue_submit(void* handle, std::uint32_t port, std::uint32_t delay_ms, void* context, Callback callback)
{
    QueueRef queue = queue_of(handle);
    if (!queue || callback == nullptr) {
        return E_INVALIDARG;
    }
    return submit(queue.queue, port, delay_ms, Task{context, callback});
}

// Cancela lo que queda en cola o esperando su retraso (los avisos lo ven), rechaza lo
// nuevo y llama a `callback`.
HRESULT queue_terminate(void* handle, void* context, TerminatedCallback callback)
{
    QueueRef queue = queue_of(handle);
    if (!queue) {
        return E_INVALIDARG;
    }
    queue->terminated.store(true, std::memory_order_release);
    for (const std::shared_ptr<Port>& port : queue->ports) {
        std::deque<Task> pending;
        {
            const std::lock_guard<std::mutex> lock(port->mutex);
            pending.swap(port->tasks);
        }
        // Las esperas de esta cola acaban: no vendrá nada más.
        port->ready.notify_all();
        for (const Task& task : pending) {
            task.run(true);
        }
    }
    std::map<std::uint64_t, Task> delayed;
    {
        const std::lock_guard<std::mutex> lock(queue->mutex);
        delayed.swap(queue->delayed);
    }
    for (const auto& [id, task] : delayed) {
        task.run(true);
    }
    if (callback != nullptr) {
        callback(context);
    }
    return S_OK;
}

HRESULT queue_register_monitor(void* handle, void* context, MonitorCallback callback, std::uint64_t* token)
{
    QueueRef queue = queue_of(handle);
    if (!queue || callback == nullptr || token == nullptr) {
        return E_INVALIDARG;
    }
    const std::uint64_t id = g_next_token.fetch_add(1, std::memory_order_relaxed);
    {
        const std::lock_guard<std::mutex> lock(queue->mutex);
        queue->monitors.emplace_back(id, context, callback);
    }
    *token = id;
    return S_OK;
}

void queue_unregister_monitor(void* handle, std::uint64_t token)
{
    QueueRef queue = queue_of(handle);
    if (!queue) {
        return;
    }
    const std::lock_guard<std::mutex> lock(queue->mutex);
    std::erase_if(queue->monitors, [token](const auto& monitor) { return std::get<0>(monitor) == token; });
}

// Un manejador nuevo de la cola del proceso, si la hay.
bool queue_get_process(void** out)
{
    QueueRef found = process_queue();
    if (out != nullptr) {
        *out = found ? found.hand_out() : nullptr;
    }
    return static_cast<bool>(found);
}

void queue_set_process(void* handle)
{
    Queue* replacement = nullptr;
    if (handle != nullptr) {
        replacement = static_cast<Queue*>(handle);
        acquire(replacement);
    }
    Queue* previous = nullptr;
    {
        const std::lock_guard<std::mutex> lock(g_process_mutex);
        previous = g_process_queue;
        g_process_queue = replacement;
        g_process_set = true;
    }
    release(previous);
}

// --- el objeto -------------------------------------------------------------------------------
//
// Cada método recibe el objeto y luego los argumentos de la interfaz pública.

using This = const RuntimeObject*;

HRESULT WINAPI m_get_status(This, AsyncBlock* block, std::uint8_t wait)
{
    return async_get_status(block, wait != 0);
}

HRESULT WINAPI m_get_result_size(This, AsyncBlock* block, std::size_t* out)
{
    return async_get_result_size(block, out);
}

void WINAPI m_cancel(This, AsyncBlock* block)
{
    async_cancel(block);
}

HRESULT WINAPI m_run(This, AsyncBlock* block, Work work)
{
    return async_run(block, work);
}

HRESULT WINAPI m_begin(This, AsyncBlock* block, void* context, const void* identity, const char* name, AsyncProvider provider)
{
    return async_begin(block, context, identity, name, provider);
}

HRESULT WINAPI m_schedule(This, AsyncBlock* block, std::uint32_t delay)
{
    return async_schedule(block, delay);
}

void WINAPI m_complete(This, AsyncBlock* block, HRESULT result, std::size_t size)
{
    async_complete(block, result, size);
}

HRESULT WINAPI m_get_result(This, AsyncBlock* block, const void* identity, std::size_t size, void* buffer,
    std::size_t* used)
{
    return async_get_result(block, identity, size, buffer, used);
}

HRESULT WINAPI m_create(This, std::uint32_t work, std::uint32_t completion, void** out)
{
    return queue_create(work, completion, out);
}

HRESULT WINAPI m_create_composite(This, void* work, void* completion, void** out)
{
    return queue_create_composite(work, completion, out);
}

HRESULT WINAPI m_get_port(This, void* queue, std::uint32_t port, void** out)
{
    return queue_get_port(queue, port, out);
}

HRESULT WINAPI m_duplicate(This, void* queue, void** out)
{
    return queue_duplicate(queue, out);
}

bool WINAPI m_dispatch(This, void* queue, std::uint32_t port, std::uint32_t timeout)
{
    return queue_dispatch(queue, port, timeout);
}

void WINAPI m_close(This, void* queue)
{
    queue_close(queue);
}

HRESULT WINAPI m_submit(This, void* queue, std::uint32_t port, void* context, Callback callback)
{
    return queue_submit(queue, port, 0, context, callback);
}

HRESULT WINAPI m_submit_delayed(This, void* queue, std::uint32_t port, std::uint32_t delay, void* context,
    Callback callback)
{
    return queue_submit(queue, port, delay, context, callback);
}

HRESULT WINAPI m_terminate(This, void* queue, std::uint8_t, void* context, TerminatedCallback callback)
{
    return queue_terminate(queue, context, callback);
}

HRESULT WINAPI m_register_monitor(This, void* queue, void* context, MonitorCallback callback, std::uint64_t* token)
{
    return queue_register_monitor(queue, context, callback, token);
}

void WINAPI m_unregister_monitor(This, void* queue, std::uint64_t token)
{
    queue_unregister_monitor(queue, token);
}

bool WINAPI m_get_process_queue(This, void** out)
{
    return queue_get_process(out);
}

void WINAPI m_set_process_queue(This, void* queue)
{
    queue_set_process(queue);
}

// La comprobación de depuración de que quien llama no es un hilo de tiempo crítico, que
// hace primero toda llamada al motor.
void WINAPI m_check_thread(This) {}

const void* const* async_table()
{
    using runtime::slot;
    static const std::vector<const void*> table = [] {
        std::vector<const void*> made = runtime::missing_table<31>();
        made[3] = slot(&m_get_status);           // 0x18
        made[4] = slot(&m_get_result_size);      // 0x20
        made[5] = slot(&m_cancel);               // 0x28
        made[6] = slot(&m_run);                  // 0x30
        made[7] = slot(&m_begin);                // 0x38
        made[9] = slot(&m_schedule);             // 0x48
        made[10] = slot(&m_complete);            // 0x50
        made[11] = slot(&m_get_result);          // 0x58
        made[12] = slot(&m_create);              // 0x60
        made[13] = slot(&m_create_composite);    // 0x68
        made[14] = slot(&m_get_port);            // 0x70
        made[15] = slot(&m_duplicate);           // 0x78
        made[16] = slot(&m_dispatch);            // 0x80
        made[17] = slot(&m_close);               // 0x88
        made[18] = slot(&m_submit);              // 0x90
        made[19] = slot(&m_submit_delayed);      // 0x98
        made[22] = slot(&m_terminate);           // 0xb0
        made[23] = slot(&m_register_monitor);    // 0xb8
        made[24] = slot(&m_unregister_monitor);  // 0xc0
        made[25] = slot(&m_get_process_queue);   // 0xc8
        made[26] = slot(&m_set_process_queue);   // 0xd0
        made[29] = slot(&m_check_thread);        // 0xe8
        return made;
    }();
    return table.data();
}

} // namespace

HRESULT async_begin(AsyncBlock* block, void* context, const void* identity, const char*, AsyncProvider provider)
{
    if (provider == nullptr || block == nullptr) {
        return E_INVALIDARG;
    }
    if (std::shared_ptr<Call> left = call_of(block)) {
        // Las llamadas van por la dirección del bloque, y una que acabó bien sigue ahí
        // hasta que se recoge su resultado. Un juego que no lo recoge y libera el bloque
        // puede recibir la misma dirección para el siguiente, que pone a cero como debe
        // hacerse con todo bloque nuevo; el de un resultado sin recoger nunca está a cero
        // (guarda su tamaño). Así que es un bloque nuevo y la llamada vieja acaba aquí.
        bool over = false;
        {
            const std::lock_guard<std::mutex> lock(left->mutex);
            over = left->done;
        }
        if (!(over && zeroed(block))) {
            return E_INVALIDARG;
        }
        release_call(block);
    }
    status_word(block).store(static_cast<std::uint32_t>(e_pending), std::memory_order_release);
    size_word(block).store(0, std::memory_order_release);
    auto call = std::make_shared<Call>();
    call->provider = provider;
    call->context = context;
    call->identity = identity;
    {
        const std::lock_guard<std::mutex> lock(g_calls_mutex);
        g_calls[block] = call;
    }
    // Un comienzo fallido hace fallar la llamada, así que su aviso de fin corre igual.
    const HRESULT code = call->call(async_operation::begin, block);
    if (code < 0) {
        complete_call(*call, block, code, 0);
    }
    return S_OK;
}

// Pone el trabajo del proveedor en el puerto de trabajo del bloque. El trabajo es de la
// llamada que lo pidió: cuando corra, puede que esa llamada haya acabado.
HRESULT async_schedule(AsyncBlock* block, std::uint32_t delay_ms)
{
    if (block == nullptr) {
        return E_INVALIDARG;
    }
    std::shared_ptr<Call> call = call_of(block);
    if (!call) {
        return E_INVALIDARG;
    }
    QueueRef queue = queue_of(block->queue);
    if (!queue) {
        return E_INVALIDARG;
    }
    auto* work = new ScheduledWork{std::move(call), block};
    const HRESULT code = submit(queue.queue, work_port, delay_ms, Task{work, &run_scheduled});
    if (code < 0) {
        delete work; // rechazada: no correrá
    }
    return code;
}

void async_complete(AsyncBlock* block, HRESULT result, std::size_t required_size)
{
    if (std::shared_ptr<Call> call = call_of(block)) {
        complete_call(*call, block, result, required_size);
    }
}

HRESULT async_get_status(AsyncBlock* block, bool wait)
{
    if (block == nullptr) {
        return E_INVALIDARG;
    }
    if (wait) {
        if (std::shared_ptr<Call> call = call_of(block)) {
            std::unique_lock<std::mutex> lock(call->mutex);
            call->finished.wait(lock, [&call] { return call->done; });
        }
    }
    return status_of(block);
}

HRESULT async_get_result_size(AsyncBlock* block, std::size_t* out)
{
    if (block == nullptr || out == nullptr) {
        return E_INVALIDARG;
    }
    const HRESULT code = status_of(block);
    // Todo final no negativo trae resultado, no solo S_OK.
    if (code >= 0) {
        *out = size_word(block).load(std::memory_order_acquire);
    }
    return code;
}

// Pide al proveedor que cancele; la llamada falla con E_ABORT salvo que el proveedor la
// acabara antes. Una llamada acabada se deja como está.
void async_cancel(AsyncBlock* block)
{
    std::shared_ptr<Call> call = call_of(block);
    if (!call) {
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(call->mutex);
        if (call->done) {
            return;
        }
    }
    call->call(async_operation::cancel, block);
    complete_call(*call, block, e_abort, 0);
}

// El proveedor escribe el resultado en `buffer` y la llamada acaba.
HRESULT async_get_result(AsyncBlock* block, const void* identity, std::size_t size, void* buffer, std::size_t* used)
{
    if (block == nullptr) {
        return E_INVALIDARG;
    }
    const HRESULT code = status_of(block);
    const std::size_t needed = size_word(block).load(std::memory_order_acquire);
    if (code < 0 || needed == 0) {
        if (code >= 0 && used != nullptr) {
            *used = 0;
        }
        return code;
    }
    std::shared_ptr<Call> call = call_of(block);
    if (!call) {
        return e_illegal_method_call;
    }
    if (call->identity != identity) {
        return E_INVALIDARG;
    }
    if (size < needed || buffer == nullptr) {
        return e_not_sufficient_buffer;
    }
    const HRESULT got = call->call(async_operation::get_result, block, size, buffer);
    if (used != nullptr) {
        *used = needed;
    }
    release_call(block);
    return got;
}

HRESULT async_finished(AsyncBlock* block, const void* identity, HRESULT code)
{
    auto* data = new FinishedData;
    data->code = code < 0 ? code : S_OK;
    return finished_any(block, identity, data);
}

HRESULT async_finished_with(AsyncBlock* block, const void* identity, std::vector<std::uint8_t> bytes)
{
    auto* data = new FinishedData;
    data->bytes = std::move(bytes);
    return finished_any(block, identity, data);
}

std::vector<RuntimeInterface> runtime_async_interfaces()
{
    // El proveedor de colas; su interfaz es el mismo identificador.
    static const RuntimeGuid provider{0x073b7dcb, 0x1fcf, 0x4030, {0x94, 0xbe, 0xe3, 0xc9, 0xeb, 0x62, 0x34, 0x28}}; // lt-guard: allow identificador público de interfaz
    static const RuntimeObject object{async_table(), "colas de tareas"};
    return {RuntimeInterface{provider, provider, &object}};
}

} // namespace lt::console
