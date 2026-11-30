#include "lt/console/input.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

#include <windows.h>

#include <xinput.h>

namespace lt::console {

namespace {

using Clock = std::chrono::steady_clock;

// Errores documentados de la interfaz de entrada.
constexpr HRESULT error_base = static_cast<HRESULT>(0x838A0000u);
constexpr HRESULT device_disconnected = error_base + 1;
constexpr HRESULT device_not_found = error_base + 2;
constexpr HRESULT reading_not_found = error_base + 3;
constexpr HRESULT reference_too_old = error_base + 4;

// Clases de entrada (bits) de nuestros dispositivos.
constexpr std::uint32_t keyboard_kind = 0x10;
constexpr std::uint32_t gamepad_kind = 1u << 18;
// Estado de un dispositivo conectado: conectado y con la entrada encendida.
constexpr std::uint32_t status_connected = 0x3;
constexpr std::uint32_t async_enumeration = 1;

// Dispositivos: los cuatro huecos de mando de este equipo, el mando del teclado y el
// teclado. Con un solo mando (como hace la capa de referencia por defecto) el juego ve
// siempre el mismo, que junta el teclado y todos los mandos: el juego se queda con el
// mando con el que empezó, y quitarle el de teclado al conectar uno le hacía enseñar su
// pantalla de mando desconectado.
constexpr std::size_t pads = 4;
constexpr std::size_t fallback_index = pads;
constexpr std::size_t keyboard_index = pads + 1;
constexpr std::size_t device_count = pads + 2;

// Lecturas que se guardan por dispositivo para buscar la siguiente o la anterior.
constexpr std::size_t history_size = 256;
constexpr auto poll_period = std::chrono::milliseconds(8);

namespace pb = pad_button;

// El mando de teclado: (tecla virtual, botón).
struct KeyButton {
    std::uint8_t key;
    std::uint32_t button;
};
constexpr KeyButton fallback_buttons[] = {
    {VK_ESCAPE, pb::menu},     {VK_TAB, pb::view},          {VK_RETURN, pb::a},   {VK_BACK, pb::b},
    {'X', pb::x},              {'Y', pb::y},                {VK_UP, pb::up},      {VK_DOWN, pb::down},
    {VK_LEFT, pb::left},       {VK_RIGHT, pb::right},       {'Q', pb::left_shoulder},
    {'E', pb::right_shoulder}, {'F', pb::left_stick},       {'H', pb::right_stick},
};

PadState fallback_pad(const std::vector<KeyState>& keys)
{
    const auto on = [&keys](std::uint8_t key) {
        return std::any_of(keys.begin(), keys.end(), [key](const KeyState& k) { return k.virtual_key == key; }) ? 1.0f
                                                                                                                : 0.0f;
    };
    PadState pad;
    for (const KeyButton& entry : fallback_buttons) {
        if (on(entry.key) != 0.0f) {
            pad.buttons |= entry.button;
        }
    }
    pad.left_trigger = on('Z');
    pad.right_trigger = on('C');
    pad.left_x = on('D') - on('A');
    pad.left_y = on('W') - on('S');
    pad.right_x = on('L') - on('J');
    pad.right_y = on('I') - on('K');
    return pad;
}

// Dos mandos como uno: los botones de los dos y, de cada eje, el que esté más lejos.
PadState merged(const PadState& a_pad, const PadState& b_pad)
{
    const auto further = [](float one, float other) { return (other < 0 ? -other : other) > (one < 0 ? -one : one) ? other : one; };
    PadState out;
    out.buttons = a_pad.buttons | b_pad.buttons;
    out.left_trigger = further(a_pad.left_trigger, b_pad.left_trigger);
    out.right_trigger = further(a_pad.right_trigger, b_pad.right_trigger);
    out.left_x = further(a_pad.left_x, b_pad.left_x);
    out.left_y = further(a_pad.left_y, b_pad.left_y);
    out.right_x = further(a_pad.right_x, b_pad.right_x);
    out.right_y = further(a_pad.right_y, b_pad.right_y);
    return out;
}

const Clock::time_point g_start = Clock::now();

// Microsegundos: el reloj de todas las marcas de tiempo que se dan.
std::uint64_t now_us()
{
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - g_start).count());
}

template <typename Function>
const void* slot(Function function)
{
    return reinterpret_cast<const void*>(function);
}

// --- objetos ---------------------------------------------------------------------------

struct Hub;

struct InputObject {
    const void* const* table;
    Hub* hub;
};

// Lo que un dispositivo dice de sí mismo. El juego lee `id` (+0x20); lo demás sigue la
// forma pública y va a cero donde no hay nada que decir.
struct DeviceInfo {
    std::uint32_t size;
    std::uint16_t vendor;
    std::uint16_t product;
    std::uint16_t revision;
    std::uint8_t interface_number;
    std::uint8_t collection;
    std::uint16_t usage[2];
    std::uint16_t versions[8];
    std::uint8_t id[32];
    std::uint8_t root_id[32];
    std::int32_t family;
    std::uint32_t capabilities;
    std::uint32_t supported_input;
    std::uint32_t rumble_motors;
    std::uint64_t rest[26]; // cuentas y punteros opcionales a detalles
};
static_assert(offsetof(DeviceInfo, id) == 0x20);

struct Device {
    const void* const* table;
    Hub* hub;
    std::size_t index;
    DeviceInfo info;
};

std::uint32_t kind_of(std::size_t index)
{
    return index == keyboard_index ? keyboard_kind : gamepad_kind;
}

struct Reading {
    const void* const* table;
    std::atomic<std::uint32_t> references{1};
    const Device* device = nullptr;
    std::uint64_t sequence = 0;
    std::uint64_t timestamp = 0;
    bool is_pad = false;
    PadState pad;
    std::vector<KeyState> keys;

    std::uint32_t kind() const { return is_pad ? gamepad_kind : keyboard_kind; }
    bool same_value(bool other_is_pad, const PadState& other_pad, const std::vector<KeyState>& other_keys) const
    {
        return is_pad == other_is_pad && (is_pad ? pad == other_pad : keys == other_keys);
    }
};

ULONG WINAPI reading_add_ref(Reading* reading)
{
    return reading->references.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG WINAPI reading_release(Reading* reading)
{
    const std::uint32_t left = reading->references.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (left == 0) {
        delete reading;
    }
    return left;
}

using DeviceCallback = void(WINAPI*)(std::uint64_t token, void* context, const Device* device, std::uint64_t timestamp,
    std::uint32_t current, std::uint32_t previous);

struct Registration {
    std::uint64_t token = 0;
    const Device* device = nullptr; // uno concreto, o nulo para cualquiera
    std::uint32_t kind = 0;
    std::uint32_t status = 0;
    void* context = nullptr;
    DeviceCallback callback = nullptr;
};

struct Event {
    Registration registration;
    std::size_t device = 0;
    std::uint64_t timestamp = 0;
    std::uint32_t current = 0;
    std::uint32_t previous = 0;
};

struct Slot {
    bool connected = false;
    std::uint64_t sequence = 0;
    std::deque<Reading*> history; // cada una con una referencia nuestra
};

struct Totals {
    std::atomic<unsigned long long> reading_requests{0};
    std::atomic<unsigned long long> readings_found{0};
    std::atomic<unsigned long long> readings_made{0};
    std::atomic<unsigned long long> device_callbacks{0};
    std::atomic<unsigned long long> callbacks_run{0};
    std::atomic<std::uint32_t> kinds_asked{0};
    std::atomic<std::uint32_t> callback_kinds{0};
    std::atomic<std::uint64_t> pad_buttons_seen{0};
};

Totals g_totals;
std::atomic<std::uint64_t> g_next_token{1};

const void* const* input_table();
const void* const* device_table();
const void* const* reading_table();

struct Hub {
    InputObject object{};
    Device devices[device_count]{};
    std::mutex source_mutex; // aparte del estado: XInput puede tardar
    std::unique_ptr<InputSource> source;
    std::mutex mutex;
    Slot slots[device_count];
    std::vector<Registration> callbacks;
    std::vector<Event> pending; // enumeraciones asíncronas, para la siguiente lectura
    std::vector<std::pair<std::uint64_t, std::thread::id>> running;
    std::condition_variable returned; // un aviso de dispositivo ha vuelto

    explicit Hub(std::unique_ptr<InputSource> from) : source(std::move(from))
    {
        object.table = input_table();
        object.hub = this;
        for (std::size_t index = 0; index < device_count; ++index) {
            Device& device = devices[index];
            device.table = device_table();
            device.hub = this;
            device.index = index;
            std::memset(&device.info, 0, sizeof(device.info));
            device.info.size = sizeof(DeviceInfo);
            std::memcpy(device.info.id, "lowtide", 7);
            device.info.id[31] = static_cast<std::uint8_t>(index + 1);
            std::memcpy(device.info.root_id, device.info.id, sizeof(device.info.id));
            device.info.supported_input = kind_of(index);
            device.info.rumble_motors = index <= fallback_index ? 0x3 : 0; // baja y alta frecuencia
        }
    }

    ~Hub()
    {
        for (Slot& one : slots) {
            for (Reading* reading : one.history) {
                reading_release(reading);
            }
        }
    }

    std::optional<std::size_t> index_of(const Device* device) const
    {
        for (std::size_t index = 0; index < device_count; ++index) {
            if (&devices[index] == device) {
                return index;
            }
        }
        return std::nullopt;
    }

    bool matches(const Registration& registration, std::size_t index) const
    {
        return (kind_of(index) & registration.kind) != 0 &&
            (registration.device == nullptr || registration.device == &devices[index]);
    }

    // Apunta el estado de un dispositivo, con el cerrojo puesto: una lectura si cambió,
    // avisos si llegó o se fue.
    void update(std::size_t index, bool present, bool is_pad, const PadState& pad, const std::vector<KeyState>& keys,
        std::uint64_t now, std::vector<Event>& events)
    {
        Slot& one = slots[index];
        const bool was = one.connected;
        one.connected = present;
        if (present && (!was || one.history.empty() || !one.history.back()->same_value(is_pad, pad, keys))) {
            ++one.sequence;
            if (one.history.size() == history_size) {
                reading_release(one.history.front());
                one.history.pop_front();
            }
            Reading* reading = new Reading;
            reading->table = reading_table();
            reading->device = &devices[index];
            reading->sequence = one.sequence;
            reading->timestamp = now;
            reading->is_pad = is_pad;
            reading->pad = pad;
            reading->keys = keys;
            one.history.push_back(reading);
            g_totals.readings_made.fetch_add(1, std::memory_order_relaxed);
            if (is_pad) {
                g_totals.pad_buttons_seen.fetch_or(pad.buttons, std::memory_order_relaxed);
            }
        }
        if (was != present) {
            for (const Registration& registration : callbacks) {
                if (matches(registration, index) && (registration.status & status_connected) != 0) {
                    events.push_back(Event{registration, index, now, present ? status_connected : 0u,
                        present ? 0u : status_connected});
                }
            }
        }
    }

    // Lee la entrada una vez; los avisos corren en este hilo.
    void poll()
    {
        std::optional<PadState> host[pads];
        std::vector<KeyState> keys;
        {
            const std::lock_guard<std::mutex> lock(source_mutex);
            for (int pad_slot = 0; pad_slot < static_cast<int>(pads); ++pad_slot) {
                host[pad_slot] = source->pad(pad_slot);
            }
            keys = source->keys();
        }
        std::vector<Event> events;
        {
            const std::lock_guard<std::mutex> lock(mutex);
            events.swap(pending);
            PadState pad = fallback_pad(keys);
            for (const std::optional<PadState>& one : host) {
                if (one) {
                    pad = merged(pad, *one);
                }
            }
            const std::uint64_t now = now_us();
            update(fallback_index, true, true, pad, {}, now, events);
            update(keyboard_index, true, false, PadState{}, keys, now, events);
        }
        deliver(events);
    }

    // Corre los avisos sin el cerrojo puesto: llaman de vuelta. Uno que se ha quitado
    // desde que se tomó el suceso no corre, y quitarlo espera a uno que esté corriendo.
    void deliver(const std::vector<Event>& events)
    {
        const std::thread::id me = std::this_thread::get_id();
        for (const Event& event : events) {
            const Registration& registration = event.registration;
            {
                const std::lock_guard<std::mutex> lock(mutex);
                const bool still = std::any_of(callbacks.begin(), callbacks.end(),
                    [&registration](const Registration& one) { return one.token == registration.token; });
                if (!still) {
                    continue;
                }
                running.emplace_back(registration.token, me);
            }
            g_totals.callbacks_run.fetch_add(1, std::memory_order_relaxed);
            registration.callback(registration.token, registration.context, &devices[event.device], event.timestamp,
                event.current, event.previous);
            {
                const std::lock_guard<std::mutex> lock(mutex);
                const auto mine = std::find(running.begin(), running.end(), std::make_pair(registration.token, me));
                if (mine != running.end()) {
                    running.erase(mine);
                }
            }
            returned.notify_all();
        }
    }
};

// El objeto de entrada es uno y vive lo que el proceso; uno cambiado por las pruebas
// se deja sin liberar, por si alguien aún lo tiene.
std::mutex g_hub_mutex;
Hub* g_hub = nullptr;
std::atomic<bool> g_thread_wanted{true};

Hub* hub_of(InputObject* self)
{
    return self->hub;
}

// --- la entrada de este equipo -----------------------------------------------------------

struct ScriptedKey {
    double from;
    double to;
    std::uint8_t key;
};
std::mutex g_script_mutex;
std::vector<ScriptedKey> g_script;
Clock::time_point g_script_start = Clock::now();

std::vector<std::uint8_t> scripted_keys()
{
    const std::lock_guard<std::mutex> lock(g_script_mutex);
    const double now = std::chrono::duration<double>(Clock::now() - g_script_start).count();
    std::vector<std::uint8_t> down;
    for (const ScriptedKey& entry : g_script) {
        if (now >= entry.from && now < entry.to) {
            down.push_back(entry.key);
        }
    }
    return down;
}

// La ventana de delante es de este proceso (la del juego).
bool focused()
{
    DWORD process = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &process);
    return process == GetCurrentProcessId();
}

struct XButton {
    WORD host;
    std::uint32_t button;
};
constexpr XButton xinput_buttons[] = {
    {XINPUT_GAMEPAD_START, pb::menu},
    {XINPUT_GAMEPAD_BACK, pb::view},
    {XINPUT_GAMEPAD_A, pb::a},
    {XINPUT_GAMEPAD_B, pb::b},
    {XINPUT_GAMEPAD_X, pb::x},
    {XINPUT_GAMEPAD_Y, pb::y},
    {XINPUT_GAMEPAD_DPAD_UP, pb::up},
    {XINPUT_GAMEPAD_DPAD_DOWN, pb::down},
    {XINPUT_GAMEPAD_DPAD_LEFT, pb::left},
    {XINPUT_GAMEPAD_DPAD_RIGHT, pb::right},
    {XINPUT_GAMEPAD_LEFT_SHOULDER, pb::left_shoulder},
    {XINPUT_GAMEPAD_RIGHT_SHOULDER, pb::right_shoulder},
    {XINPUT_GAMEPAD_LEFT_THUMB, pb::left_stick},
    {XINPUT_GAMEPAD_RIGHT_THUMB, pb::right_stick},
};

// Valores en crudo, sin zona muerta: el juego pone la suya.
PadState convert(const XINPUT_GAMEPAD& pad)
{
    const auto stick = [](SHORT value) { return std::max(static_cast<float>(value) / 32767.0f, -1.0f); };
    PadState out;
    for (const XButton& entry : xinput_buttons) {
        if ((pad.wButtons & entry.host) != 0) {
            out.buttons |= entry.button;
        }
    }
    out.left_trigger = static_cast<float>(pad.bLeftTrigger) / 255.0f;
    out.right_trigger = static_cast<float>(pad.bRightTrigger) / 255.0f;
    out.left_x = stick(pad.sThumbLX);
    out.left_y = stick(pad.sThumbLY);
    out.right_x = stick(pad.sThumbRX);
    out.right_y = stick(pad.sThumbRY);
    return out;
}

class HostInput final : public InputSource {
public:
    std::optional<PadState> pad(int pad_slot) override
    {
        // Preguntar a XInput por un hueco vacío es lento: se vuelve a mirar cada segundo.
        if (Clock::now() < empty_until_[pad_slot]) {
            return std::nullopt;
        }
        XINPUT_STATE state{};
        if (XInputGetState(static_cast<DWORD>(pad_slot), &state) != ERROR_SUCCESS) {
            empty_until_[pad_slot] = Clock::now() + std::chrono::seconds(1);
            return std::nullopt;
        }
        PadState out = convert(state.Gamepad);
        // Las teclas guionizadas pulsan también el primer mando, por la tabla del de teclado.
        if (pad_slot == 0) {
            for (const std::uint8_t key : scripted_keys()) {
                for (const KeyButton& entry : fallback_buttons) {
                    if (entry.key == key) {
                        out.buttons |= entry.button;
                    }
                }
            }
        }
        return out;
    }

    std::vector<KeyState> keys() override
    {
        std::vector<std::uint8_t> down = scripted_keys();
        if (focused()) {
            // Las teclas de mayúsculas, control y alternativa solo por su lado, como las
            // dan los dispositivos; ningún botón de ratón (por debajo de 0x08).
            for (int key = 0x08; key <= 0xFE; ++key) {
                if ((key >= 0x10 && key <= 0x12) ||
                    std::find(down.begin(), down.end(), static_cast<std::uint8_t>(key)) != down.end()) {
                    continue;
                }
                if (GetAsyncKeyState(key) < 0) {
                    down.push_back(static_cast<std::uint8_t>(key));
                }
            }
        }
        std::vector<KeyState> out;
        for (const std::uint8_t key : down) {
            KeyState state;
            state.scan_code = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
            state.virtual_key = key; // atajo: sin carácter; el juego lee códigos y teclas
            out.push_back(state);
        }
        return out;
    }

    void rumble(int pad_slot, std::uint16_t low, std::uint16_t high) override
    {
        XINPUT_VIBRATION speeds{low, high};
        XInputSetState(static_cast<DWORD>(pad_slot), &speeds);
    }

private:
    Clock::time_point empty_until_[pads]{};
};

void start_poll_thread(Hub* hub)
{
    std::thread([hub] {
        for (;;) {
            std::this_thread::sleep_for(poll_period);
            {
                const std::lock_guard<std::mutex> lock(g_hub_mutex);
                if (g_hub != hub) {
                    return; // cambiado por las pruebas
                }
            }
            hub->poll();
        }
    }).detach();
}

Hub* current_hub()
{
    const std::lock_guard<std::mutex> lock(g_hub_mutex);
    if (g_hub == nullptr) {
        g_hub = new Hub(std::make_unique<HostInput>());
        g_hub->poll();
        if (g_thread_wanted.load()) {
            start_poll_thread(g_hub);
        }
    }
    return g_hub;
}

// --- el objeto de entrada ------------------------------------------------------------------

using Out = void**;

HRESULT fail(Out out, HRESULT code)
{
    if (out != nullptr) {
        *out = nullptr;
    }
    return code;
}

// Le da al juego una referencia a la lectura, o falla como si no hubiera.
HRESULT hand(Out out, Reading* reading)
{
    if (out == nullptr) {
        return E_INVALIDARG;
    }
    if (reading == nullptr) {
        return fail(out, reading_not_found);
    }
    reading_add_ref(reading);
    g_totals.readings_found.fetch_add(1, std::memory_order_relaxed);
    *out = reading;
    return S_OK;
}

HRESULT WINAPI no_interface(void*, const void*, Out out)
{
    return fail(out, E_NOINTERFACE);
}

// El objeto de entrada y los dispositivos viven lo que el proceso.
ULONG WINAPI add_ref(void*)
{
    return 1;
}

std::uint64_t WINAPI timestamp(InputObject*)
{
    return now_us();
}

HRESULT WINAPI current_reading(InputObject* self, std::uint32_t kind, const Device* device, Out out)
{
    g_totals.reading_requests.fetch_add(1, std::memory_order_relaxed);
    g_totals.kinds_asked.fetch_or(kind, std::memory_order_relaxed);
    Hub& hub = *hub_of(self);
    const std::lock_guard<std::mutex> lock(hub.mutex);
    const auto newest = [&hub, kind](std::size_t index) -> Reading* {
        const std::deque<Reading*>& history = hub.slots[index].history;
        return !history.empty() && (history.back()->kind() & kind) != 0 ? history.back() : nullptr;
    };
    Reading* found = nullptr;
    if (device == nullptr) {
        for (std::size_t index = 0; index < device_count; ++index) {
            Reading* one = hub.slots[index].connected ? newest(index) : nullptr;
            if (one != nullptr && (found == nullptr || one->timestamp > found->timestamp)) {
                found = one;
            }
        }
    } else {
        const std::optional<std::size_t> index = hub.index_of(device);
        if (!index) {
            return fail(out, E_INVALIDARG);
        }
        if (!hub.slots[*index].connected) {
            return fail(out, device_disconnected);
        }
        found = newest(*index);
    }
    return hand(out, found);
}

// La lectura de después (`forward`) o de antes de `reference`, en su dispositivo.
// Atajo: sin dispositivo dado solo se recorre el de la referencia, no todos por orden de
// tiempo; el juego solo recorre lecturas de teclado y la anterior del mando.
HRESULT relative(InputObject* self, const Reading* reference, std::uint32_t kind, const Device* device, Out out,
    bool forward)
{
    g_totals.reading_requests.fetch_add(1, std::memory_order_relaxed);
    if (reference == nullptr) {
        return fail(out, E_INVALIDARG);
    }
    Hub& hub = *hub_of(self);
    const std::optional<std::size_t> index = hub.index_of(reference->device);
    if (!index || (device != nullptr && device != reference->device)) {
        return fail(out, E_INVALIDARG);
    }
    const std::lock_guard<std::mutex> lock(hub.mutex);
    const std::deque<Reading*>& history = hub.slots[*index].history;
    if (history.empty() || reference->sequence < history.front()->sequence) {
        return fail(out, reference_too_old);
    }
    Reading* found = nullptr;
    if (forward) {
        for (Reading* one : history) {
            if (one->sequence > reference->sequence && (one->kind() & kind) != 0) {
                found = one;
                break;
            }
        }
    } else {
        for (auto it = history.rbegin(); it != history.rend(); ++it) {
            if ((*it)->sequence < reference->sequence && ((*it)->kind() & kind) != 0) {
                found = *it;
                break;
            }
        }
    }
    return hand(out, found);
}

HRESULT WINAPI next_reading(InputObject* self, const Reading* reference, std::uint32_t kind, const Device* device, Out out)
{
    return relative(self, reference, kind, device, out, true);
}

HRESULT WINAPI previous_reading(InputObject* self, const Reading* reference, std::uint32_t kind, const Device* device,
    Out out)
{
    return relative(self, reference, kind, device, out, false);
}

// La lectura del dispositivo en el instante `time`, entre las que se guardan.
HRESULT WINAPI temporal_reading(InputObject* self, std::uint64_t time, const Device* device, Out out)
{
    g_totals.reading_requests.fetch_add(1, std::memory_order_relaxed);
    Hub& hub = *hub_of(self);
    const std::optional<std::size_t> index = hub.index_of(device);
    if (!index) {
        return fail(out, E_INVALIDARG);
    }
    const std::lock_guard<std::mutex> lock(hub.mutex);
    const std::deque<Reading*>& history = hub.slots[*index].history;
    for (auto it = history.rbegin(); it != history.rend(); ++it) {
        if ((*it)->timestamp <= time) {
            return hand(out, *it);
        }
    }
    return hand(out, nullptr);
}

HRESULT give_token(std::uint64_t* token)
{
    if (token != nullptr) {
        *token = g_next_token.fetch_add(1, std::memory_order_relaxed);
    }
    return S_OK;
}

// Atajo: los avisos de lectura no se llaman nunca; el juego no se apunta (pregunta).
HRESULT WINAPI register_reading(InputObject*, const void*, std::uint32_t, float, void*, const void*, std::uint64_t* token)
{
    return give_token(token);
}

// Los avisos de dispositivo corren en el hilo de lectura cuando uno llega o se va. La
// enumeración cuenta los que ya están: en el hilo de quien llama y antes de volver (el
// juego se apunta con un cerrojo puesto que su aviso vuelve a tomar), o asíncrona en la
// siguiente lectura.
HRESULT WINAPI register_device(InputObject* self, const Device* device, std::uint32_t kind, std::uint32_t status,
    std::uint32_t enumeration, void* context, DeviceCallback callback, std::uint64_t* token)
{
    if (callback == nullptr) {
        return E_INVALIDARG;
    }
    g_totals.device_callbacks.fetch_add(1, std::memory_order_relaxed);
    g_totals.callback_kinds.fetch_or(kind, std::memory_order_relaxed);
    Hub& hub = *hub_of(self);
    Registration registration{g_next_token.fetch_add(1, std::memory_order_relaxed), device, kind, status, context, callback};
    std::vector<Event> found;
    {
        const std::lock_guard<std::mutex> lock(hub.mutex);
        if (enumeration != 0 && (status & status_connected) != 0) {
            const std::uint64_t now = now_us();
            for (std::size_t index = 0; index < device_count; ++index) {
                if (hub.slots[index].connected && hub.matches(registration, index)) {
                    found.push_back(Event{registration, index, now, status_connected, 0});
                }
            }
        }
        hub.callbacks.push_back(registration);
        if (enumeration == async_enumeration) {
            hub.pending.insert(hub.pending.end(), found.begin(), found.end());
            found.clear();
        }
    }
    if (token != nullptr) {
        *token = registration.token;
    }
    hub.deliver(found);
    return S_OK;
}

// Botón de guía y distribución de teclado: aquí no cambian nunca.
HRESULT WINAPI register_other(InputObject*, const void*, void*, const void*, std::uint64_t* token)
{
    return give_token(token);
}

void forget(Hub& hub, std::uint64_t token)
{
    const std::lock_guard<std::mutex> lock(hub.mutex);
    std::erase_if(hub.callbacks, [token](const Registration& one) { return one.token == token; });
    std::erase_if(hub.pending, [token](const Event& one) { return one.registration.token == token; });
}

void WINAPI stop_callback(InputObject* self, std::uint64_t token)
{
    forget(*hub_of(self), token);
}

// Quita el aviso y espera hasta `timeout` µs a una llamada suya que esté corriendo;
// falso si se acaba el tiempo o si se pide desde dentro de ese aviso (no puede
// esperarse a sí mismo). Pase lo que pase, no se vuelve a llamar.
bool WINAPI unregister_callback(InputObject* self, std::uint64_t token, std::uint64_t timeout)
{
    Hub& hub = *hub_of(self);
    forget(hub, token);
    const std::thread::id me = std::this_thread::get_id();
    const bool forever = timeout > (std::uint64_t{1} << 50);
    const Clock::time_point deadline = Clock::now() + std::chrono::microseconds(forever ? 0 : timeout);
    std::unique_lock<std::mutex> lock(hub.mutex);
    for (;;) {
        bool any = false;
        for (const auto& [running_token, thread] : hub.running) {
            if (running_token == token) {
                if (thread == me) {
                    return false;
                }
                any = true;
            }
        }
        if (!any) {
            return true;
        }
        if (forever) {
            hub.returned.wait(lock);
        } else if (hub.returned.wait_until(lock, deadline) == std::cv_status::timeout) {
            return false;
        }
    }
}

// Repartidor y dispositivo agregado: el juego no los pide.
HRESULT WINAPI create_dispatcher(InputObject*, Out out)
{
    return fail(out, E_NOTIMPL);
}

HRESULT WINAPI create_aggregate(InputObject*, std::uint32_t, Out out)
{
    return fail(out, E_NOTIMPL);
}

HRESULT WINAPI find_by_id(InputObject* self, const std::uint8_t* id, Out out)
{
    if (id == nullptr || out == nullptr) {
        return fail(out, E_INVALIDARG);
    }
    for (Device& device : hub_of(self)->devices) {
        if (std::memcmp(device.info.id, id, sizeof(device.info.id)) == 0) {
            *out = &device;
            return S_OK;
        }
    }
    return fail(out, device_not_found);
}

// Por objeto, por manejador o por cadena: nuestros dispositivos no tienen nada de eso.
HRESULT WINAPI find_device(InputObject*, const void*, Out out)
{
    return fail(out, device_not_found);
}

HRESULT WINAPI enable_oem_device(InputObject*, std::uint16_t, std::uint16_t, std::uint8_t, std::uint8_t)
{
    return S_OK;
}

void WINAPI set_focus_policy(InputObject*, std::uint32_t) {}

const void* const* input_table()
{
    static const void* const table[22] = {
        slot(&no_interface),        // QueryInterface
        slot(&add_ref),             // AddRef
        slot(&add_ref),             // Release
        slot(&timestamp),           // GetCurrentTimestamp
        slot(&current_reading),     // GetCurrentReading
        slot(&next_reading),        // GetNextReading
        slot(&previous_reading),    // GetPreviousReading
        slot(&temporal_reading),    // GetTemporalReading
        slot(&register_reading),    // RegisterReadingCallback
        slot(&register_device),     // RegisterDeviceCallback
        slot(&register_other),      // RegisterGuideButtonCallback
        slot(&register_other),      // RegisterKeyboardLayoutCallback
        slot(&stop_callback),       // StopCallback
        slot(&unregister_callback), // UnregisterCallback
        slot(&create_dispatcher),   // CreateDispatcher
        slot(&create_aggregate),    // CreateAggregateDevice
        slot(&find_by_id),          // FindDeviceFromId
        slot(&find_device),         // FindDeviceFromObject
        slot(&find_device),         // FindDeviceFromPlatformHandle
        slot(&find_device),         // FindDeviceFromPlatformString
        slot(&enable_oem_device),   // EnableOemDeviceSupport
        slot(&set_focus_policy),    // SetFocusPolicy
    };
    return table;
}

// --- el objeto dispositivo -----------------------------------------------------------------

const DeviceInfo* WINAPI device_info(const Device* self)
{
    return &self->info;
}

std::uint32_t WINAPI device_status(const Device* self)
{
    const std::lock_guard<std::mutex> lock(self->hub->mutex);
    return self->hub->slots[self->index].connected ? status_connected : 0;
}

// Atajo: los motores de los gatillos se pierden (XInput no los tiene).
void WINAPI set_rumble(const Device* self, const float* levels)
{
    if (self->index != fallback_index) {
        return;
    }
    const float low = levels == nullptr ? 0.0f : levels[0];
    const float high = levels == nullptr ? 0.0f : levels[1];
    const auto speed = [](float level) {
        return static_cast<std::uint16_t>(std::clamp(level, 0.0f, 1.0f) * 65535.0f);
    };
    Hub& hub = *self->hub;
    const std::lock_guard<std::mutex> lock(hub.source_mutex);
    // El mando único son todos los mandos de este equipo.
    for (int pad_slot = 0; pad_slot < static_cast<int>(pads); ++pad_slot) {
        if (hub.source->pad(pad_slot)) {
            hub.source->rumble(pad_slot, speed(low), speed(high));
        }
    }
}

HRESULT WINAPI device_unsupported(const Device*)
{
    return E_NOTIMPL;
}

const void* const* device_table()
{
    static const void* const table[21] = {
        slot(&no_interface),       // QueryInterface
        slot(&add_ref),            // AddRef
        slot(&add_ref),            // Release
        slot(&device_info),        // GetDeviceInfo
        slot(&device_status),      // GetDeviceStatus
        slot(&device_unsupported), // batería
        slot(&device_unsupported), // efectos de fuerza
        slot(&device_unsupported),
        slot(&device_unsupported),
        slot(&device_unsupported), // hápticos
        slot(&set_rumble),         // SetRumbleState
        slot(&device_unsupported), // sincronización de entrada
        slot(&device_unsupported),
        slot(&device_unsupported), // apagar
        slot(&device_unsupported), // acceso en crudo
        slot(&device_unsupported),
        slot(&device_unsupported),
        slot(&device_unsupported),
        slot(&device_unsupported),
        slot(&device_unsupported),
        slot(&device_unsupported),
    };
    return table;
}

// --- el objeto lectura ---------------------------------------------------------------------

std::uint32_t WINAPI input_kind(const Reading* self)
{
    return self->kind();
}

std::uint64_t WINAPI sequence_number(const Reading* self, std::uint32_t kind)
{
    return (self->kind() & kind) != 0 ? self->sequence : 0;
}

std::uint64_t WINAPI reading_timestamp(const Reading* self)
{
    return self->timestamp;
}

void WINAPI reading_device(const Reading* self, const Device** out)
{
    if (out != nullptr) {
        *out = self->device; // los dispositivos no llevan cuenta de referencias
    }
}

std::uint32_t WINAPI key_count(const Reading* self)
{
    return self->is_pad ? 0 : static_cast<std::uint32_t>(self->keys.size());
}

std::uint32_t WINAPI key_state(const Reading* self, std::uint32_t count, KeyState* out)
{
    if (self->is_pad || out == nullptr) {
        return 0;
    }
    const std::size_t copied = std::min<std::size_t>(self->keys.size(), count);
    std::copy_n(self->keys.begin(), copied, out);
    return static_cast<std::uint32_t>(copied);
}

bool WINAPI gamepad_state(const Reading* self, PadState* out)
{
    if (!self->is_pad || out == nullptr) {
        return false;
    }
    *out = self->pad;
    return true;
}

// Clases que nuestros dispositivos no tienen: ni cuenta ni estado.
std::uintptr_t WINAPI nothing(const Reading*)
{
    return 0;
}

const void* const* reading_table()
{
    static const void* const table[25] = {
        slot(&no_interface),      // QueryInterface
        slot(&reading_add_ref),   // AddRef
        slot(&reading_release),   // Release
        slot(&input_kind),        // GetInputKind
        slot(&sequence_number),   // GetSequenceNumber
        slot(&reading_timestamp), // GetTimestamp
        slot(&reading_device),    // GetDevice
        slot(&nothing),           // informe en crudo
        slot(&nothing),           // ejes, botones e interruptores de mando genérico
        slot(&nothing),
        slot(&nothing),
        slot(&nothing),
        slot(&nothing),
        slot(&nothing),
        slot(&key_count),         // GetKeyCount
        slot(&key_state),         // GetKeyState
        slot(&nothing),           // ratón
        slot(&nothing),           // toque
        slot(&nothing),
        slot(&nothing),           // movimiento
        slot(&nothing),           // palanca arcade
        slot(&nothing),           // palanca de vuelo
        slot(&gamepad_state),     // GetGamepadState
        slot(&nothing),           // volante
        slot(&nothing),           // navegación de interfaz
    };
    return table;
}

// La única exportación de la biblioteca (ordinal 1): el objeto de entrada, compartido.
HRESULT WINAPI GameInputCreate(InputObject** out)
{
    if (out == nullptr) {
        return E_INVALIDARG;
    }
    *out = &current_hub()->object;
    return S_OK;
}

std::uint8_t script_key(const std::string& name)
{
    struct Named {
        const char* name;
        std::uint8_t key;
    };
    static constexpr Named named[] = {
        {"Enter", VK_RETURN}, {"Esc", VK_ESCAPE}, {"Tab", VK_TAB},     {"Back", VK_BACK},
        {"Up", VK_UP},        {"Down", VK_DOWN},  {"Left", VK_LEFT},   {"Right", VK_RIGHT},
    };
    for (const Named& entry : named) {
        if (name == entry.name) {
            return entry.key;
        }
    }
    if (name.size() == 1 && std::isalnum(static_cast<unsigned char>(name[0]))) {
        return static_cast<std::uint8_t>(std::toupper(static_cast<unsigned char>(name[0])));
    }
    return 0;
}

} // namespace

std::vector<loader::OwnExport> input_exports()
{
    void* const create = reinterpret_cast<void*>(&GameInputCreate);
    return {
        loader::OwnExport{"gameinput.dll", "#1", create},
        loader::OwnExport{"gameinput.dll", "GameInputCreate", create},
        loader::OwnExport{"xgameruntime.dll", "GameInputCreate", create},
    };
}

bool input_script(const std::string& script)
{
    std::vector<ScriptedKey> parsed;
    std::size_t start = 0;
    while (start < script.size()) {
        std::size_t end = script.find(',', start);
        if (end == std::string::npos) {
            end = script.size();
        }
        const std::string entry = script.substr(start, end - start);
        start = end + 1;
        const std::size_t colon = entry.find(':');
        if (colon == std::string::npos) {
            return false;
        }
        const std::string when = entry.substr(0, colon);
        const std::uint8_t key = script_key(entry.substr(colon + 1));
        if (key == 0) {
            return false;
        }
        char* rest = nullptr;
        const double from = std::strtod(when.c_str(), &rest);
        double to = from + 0.2;
        if (rest == when.c_str()) {
            return false;
        }
        if (*rest == '-') {
            const char* second = rest + 1;
            to = std::strtod(second, &rest);
            if (rest == second) {
                return false;
            }
        }
        if (*rest != '\0' || to <= from) {
            return false;
        }
        parsed.push_back(ScriptedKey{from, to, key});
    }
    const std::lock_guard<std::mutex> lock(g_script_mutex);
    g_script = std::move(parsed);
    g_script_start = Clock::now();
    return true;
}

void input_reset(std::unique_ptr<InputSource> source, bool poll_thread)
{
    Hub* hub = new Hub(std::move(source));
    {
        const std::lock_guard<std::mutex> lock(g_hub_mutex);
        g_hub = hub; // el anterior se queda sin liberar: alguien puede tenerlo aún
        g_thread_wanted.store(poll_thread);
    }
    g_totals.reading_requests.store(0);
    hub->poll();
    if (poll_thread) {
        start_poll_thread(hub);
    }
}

void input_poll()
{
    current_hub()->poll();
}

unsigned long long input_reading_requests()
{
    return g_totals.reading_requests.load(std::memory_order_relaxed);
}

std::vector<std::string> input_notes()
{
    const auto get = [](const std::atomic<unsigned long long>& value) { return value.load(std::memory_order_relaxed); };
    char text[320];
    std::snprintf(text, sizeof(text),
        "%llu lecturas pedidas (%llu entregadas, clases pedidas %#x), %llu lecturas hechas, %llu avisos de dispositivo "
        "(clases %#x, %llu llamadas), botones vistos %#llx",
        get(g_totals.reading_requests), get(g_totals.readings_found), g_totals.kinds_asked.load(),
        get(g_totals.readings_made), get(g_totals.device_callbacks), g_totals.callback_kinds.load(),
        get(g_totals.callbacks_run), static_cast<unsigned long long>(g_totals.pad_buttons_seen.load()));
    return {text};
}

} // namespace lt::console
