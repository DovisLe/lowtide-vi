#include "lt/console/audio.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <thread>

#include <windows.h>

namespace lt::console {

namespace {

using Clock = std::chrono::steady_clock;

template <typename Function>
void* entry(Function function)
{
    return reinterpret_cast<void*>(function);
}

template <typename Function>
const void* slot(Function function)
{
    return reinterpret_cast<const void*>(function);
}

// Lo que el juego ha hecho, para el informe.
struct Totals {
    std::atomic<unsigned long long> heap_blocks{0};
    std::atomic<unsigned long long> heap_bytes{0};
    std::atomic<unsigned long long> acp_commands{0};
    std::atomic<unsigned long long> acp_messages{0};
    std::atomic<unsigned long long> acp_dropped{0};
    std::atomic<std::uint64_t> acp_kinds{0}; // bit n: se ha visto la orden n
    std::atomic<unsigned long long> xma_enabled{0};
    std::atomic<unsigned long long> xma_frames{0};
    std::atomic<unsigned long long> xma_blocks{0};
    std::atomic<unsigned long long> xma_ended{0};
    std::atomic<unsigned long long> opus_connections{0};
    std::atomic<unsigned long long> opus_commands{0};
    std::atomic<unsigned long long> opus_packets{0};
    std::atomic<unsigned long long> opus_refused{0};
    std::atomic<unsigned long long> dsp_streams{0};
    std::atomic<unsigned long long> dsp_blocks{0};
};

Totals g_totals;

// --- la memoria de audio -------------------------------------------------------------
//
// Memoria del anfitrión con una dirección de 32 bits para el hardware de audio. La
// consola reserva las dos partes (con y sin caché) de una vez; aquí se pide bloque a
// bloque y los tamaños solo deciden si la llamada es válida.
// Atajo: los tamaños de `ApuCreateHeap` no se hacen cumplir como límite.

struct Block {
    std::size_t size = 0;    // lo que pidió el juego
    std::uint32_t apu = 0;   // su dirección para el hardware
    std::uint32_t span = 0;  // lo que ocupa en el espacio de direcciones del hardware
};

// Las direcciones del hardware empiezan por encima de 0, que para el juego es "ninguna".
constexpr std::uint32_t apu_base = 1u << 16;
constexpr std::uint64_t apu_end = std::uint64_t{1} << 32;

struct Heap {
    std::map<std::uintptr_t, Block> blocks;         // por dirección del anfitrión
    std::map<std::uint32_t, std::uintptr_t> by_apu; // dirección del anfitrión por la del hardware
    std::map<std::uint32_t, std::uint64_t> free;    // tramos libres, inicio a fin, unidos
    bool created = false;

    // El primer tramo libre donde cabe.
    std::optional<std::uint32_t> take(std::uint32_t size, std::uint32_t align)
    {
        if (!created && free.empty()) {
            free.emplace(apu_base, apu_end);
        }
        created = true;
        align = std::max<std::uint32_t>(align, 1);
        for (auto it = free.begin(); it != free.end(); ++it) {
            const std::uint64_t start = it->first;
            const std::uint64_t end = it->second;
            const std::uint64_t apu = (start + align - 1) / align * align;
            if (apu + size > end) {
                continue;
            }
            free.erase(it);
            if (start < apu) {
                free.emplace(static_cast<std::uint32_t>(start), apu);
            }
            if (apu + size < end) {
                free.emplace(static_cast<std::uint32_t>(apu + size), end);
            }
            return static_cast<std::uint32_t>(apu);
        }
        return std::nullopt;
    }

    void give_back(std::uint32_t start, std::uint64_t end)
    {
        auto before = free.lower_bound(start);
        if (before != free.begin()) {
            --before;
            if (before->second == start) {
                start = before->first;
                free.erase(before);
            }
        }
        if (end < apu_end) {
            const auto after = free.find(static_cast<std::uint32_t>(end));
            if (after != free.end()) {
                end = after->second;
                free.erase(after);
            }
        }
        free[start] = end;
    }
};

std::mutex g_heap_mutex;
Heap g_heap;

// Cada bloque son páginas propias del sistema, no memoria del montón del anfitrión: el
// juego y el hardware escriben en ella sin que nada nuestro quede al lado, y llegan a
// ceros. Las páginas empiezan en múltiplos de 64 KiB, que cubre cualquier alineación
// razonable que pida el juego.
constexpr std::size_t host_granularity = std::size_t{64} << 10;

void* host_pages(std::size_t bytes)
{
    return VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}

// Memoria del anfitrión a ceros y su dirección para el hardware.
void* heap_alloc(std::size_t size, std::size_t align, std::uint32_t* apu)
{
    const std::size_t span = std::max<std::size_t>(size, 1);
    if (span > UINT32_MAX || (align & (align - 1)) != 0 || align > host_granularity) {
        return nullptr;
    }
    const std::lock_guard<std::mutex> lock(g_heap_mutex);
    const std::optional<std::uint32_t> address = g_heap.take(static_cast<std::uint32_t>(span),
        static_cast<std::uint32_t>(align));
    if (!address) {
        return nullptr;
    }
    void* memory = host_pages(span);
    if (memory == nullptr) {
        g_heap.give_back(*address, std::uint64_t{*address} + span);
        return nullptr;
    }
    const auto host = reinterpret_cast<std::uintptr_t>(memory);
    g_heap.blocks[host] = Block{size, *address, static_cast<std::uint32_t>(span)};
    g_heap.by_apu[*address] = host;
    g_totals.heap_blocks.fetch_add(1, std::memory_order_relaxed);
    g_totals.heap_bytes.fetch_add(size, std::memory_order_relaxed);
    if (apu != nullptr) {
        *apu = *address;
    }
    return memory;
}

void heap_free(void* memory)
{
    if (memory == nullptr) {
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(g_heap_mutex);
        const auto it = g_heap.blocks.find(reinterpret_cast<std::uintptr_t>(memory));
        if (it == g_heap.blocks.end()) {
            return;
        }
        const Block block = it->second;
        g_heap.blocks.erase(it);
        g_heap.by_apu.erase(block.apu);
        g_heap.give_back(block.apu, std::uint64_t{block.apu} + block.span);
        g_totals.heap_blocks.fetch_sub(1, std::memory_order_relaxed);
        g_totals.heap_bytes.fetch_sub(block.size, std::memory_order_relaxed);
    }
    VirtualFree(memory, 0, MEM_RELEASE);
}

// La dirección del hardware de cualquier byte de un bloque; 0 fuera.
std::uint32_t heap_map(std::uintptr_t host)
{
    const std::lock_guard<std::mutex> lock(g_heap_mutex);
    auto it = g_heap.blocks.upper_bound(host);
    if (it == g_heap.blocks.begin()) {
        return 0;
    }
    --it;
    if (host - it->first >= std::max<std::size_t>(it->second.size, 1)) {
        return 0;
    }
    return it->second.apu + static_cast<std::uint32_t>(host - it->first);
}

// `length` bytes en una dirección del hardware, si un mismo bloque los tiene todos; con
// `length` 0 basta con que la dirección caiga en un bloque.
std::uint8_t* heap_bytes(std::uint32_t apu, std::size_t length)
{
    const std::lock_guard<std::mutex> lock(g_heap_mutex);
    auto it = g_heap.by_apu.upper_bound(apu);
    if (it == g_heap.by_apu.begin()) {
        return nullptr;
    }
    --it;
    const Block& block = g_heap.blocks.at(it->second);
    const std::size_t offset = apu - it->first;
    const bool inside = length == 0 ? offset < std::max<std::size_t>(block.size, 1) : offset + length <= block.size;
    if (!inside) {
        return nullptr;
    }
    return reinterpret_cast<std::uint8_t*>(it->second + offset);
}

constexpr HRESULT already_allocated = static_cast<HRESULT>(0x8ACA0001u);

HRESULT WINAPI ApuCreateHeap(std::uint32_t cached, std::uint32_t)
{
    if (cached == 0) {
        return E_INVALIDARG;
    }
    const std::lock_guard<std::mutex> lock(g_heap_mutex);
    if (g_heap.created) {
        return already_allocated;
    }
    g_heap.created = true;
    g_heap.free.emplace(apu_base, apu_end);
    return S_OK;
}

void* WINAPI ApuMapApuAddress(std::uint32_t apu)
{
    return heap_bytes(apu, 0);
}

HRESULT WINAPI ApuAlloc(void** out, std::uint32_t* apu, std::uint32_t size, std::uint32_t align, std::uint32_t)
{
    if (out == nullptr || size == 0 || align < 4 || (align & (align - 1)) != 0) {
        return E_INVALIDARG;
    }
    std::uint32_t address = 0;
    void* memory = heap_alloc(size, align, &address);
    if (memory == nullptr) {
        return E_OUTOFMEMORY;
    }
    *out = memory;
    if (apu != nullptr) {
        *apu = address;
    }
    return S_OK;
}

void WINAPI ApuFree(void* memory)
{
    heap_free(memory);
}

std::uint32_t WINAPI ApuMapVirtualAddress(const void* host)
{
    return heap_map(reinterpret_cast<std::uintptr_t>(host));
}

bool WINAPI ApuIsVirtualAddressValid(const void* host, std::uint32_t align)
{
    const std::uint32_t apu = heap_map(reinterpret_cast<std::uintptr_t>(host));
    return apu != 0 && (align == 0 || apu % align == 0);
}

// --- tablas de contextos SHAPE ---------------------------------------------------------

// Seis cuentas (conversión de frecuencia, EQ/compresión, filtro/volumen, DMA, XMA, PCM),
// luego las seis tablas y sus direcciones para el hardware.
#pragma pack(push, 1)
struct ShapeContexts {
    std::uint32_t counts[6];
    void* arrays[6];
    std::uint32_t apu[6];
};
#pragma pack(pop)
static_assert(sizeof(ShapeContexts) == 96);

// Bytes por contexto: conversión, DMA y XMA como los borra el juego; los otros, sin ver
// todavía, con una cota holgada.
constexpr std::size_t context_bytes[6] = {32, 256, 256, 16, 64, 256};

// --- las voces XMA, en silencio --------------------------------------------------------
//
// Un contexto XMA (16 palabras en su tabla) nombra hasta dos entradas de paquetes de
// 2 KiB, un anillo de bloques de salida de 256 bytes que el hardware llena de PCM de
// 16 bits y la posición de lectura que el juego adelanta por orden. Palabras y campos:
// 0: tamaño de la entrada 0 en paquetes (0-11), vueltas (12-19, 255 sin fin), entradas
//    válidas (20-21), tamaño de la salida en bloques (22-26), bloque de escritura
//    (27-31, del hardware);
// 1: tamaño de la entrada 1 (0-11), subtrama de fin de vuelta (12-13), subtramas que
//    saltar al volver (17-19), subtramas que saltar al empezar (24-26), frecuencia
//    (27-28), estéreo (29), salida con sitio (31);
// 2: posición de lectura en bits (0-25), estado de error (26-30), error (31);
// 3: inicio de vuelta en bits; 4: fin de vuelta en bits (0-25), entrada actual (31);
// 5, 6: direcciones de las entradas; 7: dirección de la salida; 9: bloque de lectura.
// Las tramas se recorren de verdad (su longitud está en su cabecera), así que las
// entradas se gastan, las vueltas se dan y el anillo avanza al ritmo de lo que el juego
// le dio; lo único que falta es el sonido: cada trama da 512 muestras por canal a cero.
// Atajo: sin descodificar (sin la cola de solapamiento al acabar la entrada).

constexpr std::size_t packet_bytes = 2048;
constexpr std::size_t packet_bits = packet_bytes * 8;
constexpr std::size_t header_bits = 32;
constexpr std::size_t frame_samples = 512;
constexpr std::size_t subframe_samples = 128;
constexpr std::uint32_t length_bits = 15;
constexpr std::size_t block_bytes = 256;
constexpr std::size_t samples_per_block = block_bytes / 2;
constexpr std::uint32_t input_invalid = 4; // estado de error: se acabó la entrada

struct PacketHeader {
    std::uint32_t frames = 0;
    std::uint32_t first_frame_bit = 0;
    std::uint32_t skip = 0;
};

struct Bytes {
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
};

std::optional<PacketHeader> packet_header(Bytes data, std::size_t index)
{
    const std::size_t start = index * packet_bytes;
    if (start + 4 > data.size) {
        return std::nullopt;
    }
    const std::uint8_t* b = data.data + start;
    const std::uint32_t h = (std::uint32_t{b[0]} << 24) | (std::uint32_t{b[1]} << 16) | (std::uint32_t{b[2]} << 8) | b[3];
    return PacketHeader{h >> 26, (h >> 11) & 0x7fff, h & 0xff};
}

// Posiciones de bit en una ristra de paquetes, saltando la cabecera de cada uno y los
// paquetes de otras voces.
struct Cursor {
    Bytes data;
    std::size_t pos = 0;

    std::optional<std::uint32_t> bit()
    {
        if (pos % packet_bits == 0) {
            const std::size_t previous = pos / packet_bits;
            if (previous > 0) {
                const std::optional<PacketHeader> header = packet_header(data, previous - 1);
                if (!header) {
                    return std::nullopt;
                }
                pos = (previous + header->skip) * packet_bits;
            }
            pos += header_bits;
        }
        if (pos / 8 >= data.size) {
            return std::nullopt;
        }
        const std::uint32_t value = (data.data[pos / 8] >> (7 - pos % 8)) & 1u;
        ++pos;
        return value;
    }

    std::optional<std::uint32_t> bits(std::uint32_t count)
    {
        std::uint32_t value = 0;
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::optional<std::uint32_t> one = bit();
            if (!one) {
                return std::nullopt;
            }
            value = (value << 1) | *one;
        }
        return value;
    }

    bool skip(std::size_t count)
    {
        for (std::size_t i = 0; i < count; ++i) {
            if (!bit()) {
                return false;
            }
        }
        return true;
    }
};

struct FrameSpan {
    std::size_t start = 0;
    std::optional<std::size_t> next; // vacío: la entrada no tiene más tramas
};

// Dónde empieza la trama que sigue a la de `start`..`end`: justo detrás, salvo que fuera
// la última que empieza en su paquete y el resto sea relleno.
std::optional<std::size_t> next_frame(Bytes data, std::size_t start, std::size_t end)
{
    const std::size_t index = start / packet_bits;
    std::optional<PacketHeader> header = packet_header(data, index);
    if (!header) {
        return std::nullopt;
    }
    std::size_t at = index * packet_bits + header_bits + header->first_frame_bit;
    std::uint32_t number = 0;
    while (at < start) {
        Cursor cursor{data, at};
        const std::optional<std::uint32_t> bits = cursor.bits(length_bits);
        // Una longitud que no cubre su propio campo no es una trama (y no avanzaría).
        if (!bits || *bits <= length_bits) {
            return std::nullopt;
        }
        at += *bits;
        ++number;
    }
    const bool last = number + 1 >= header->frames;
    bool ends_in_packet_without_frames = false;
    if (end / packet_bits != index && end % packet_bits != 0) {
        const std::optional<PacketHeader> there = packet_header(data, end / packet_bits);
        if (!there) {
            return std::nullopt;
        }
        ends_in_packet_without_frames = there->frames == 0;
    }
    if (end % packet_bits == 0 || (last && end / packet_bits == index) || ends_in_packet_without_frames) {
        // La siguiente empieza en el siguiente paquete de esta voz que tenga alguna.
        const std::optional<PacketHeader> ending = packet_header(data, (end - 1) / packet_bits);
        if (!ending) {
            return std::nullopt;
        }
        std::size_t next = (end - 1) / packet_bits + 1 + ending->skip;
        header = packet_header(data, next);
        while (header && header->frames == 0) {
            next += 1 + header->skip;
            header = packet_header(data, next);
        }
        if (!header) {
            return std::nullopt;
        }
        end = next * packet_bits + header_bits + header->first_frame_bit;
    }
    if (end / 8 >= data.size) {
        return std::nullopt;
    }
    return end;
}

// La trama que empieza en el bit `start`, sin leer su contenido.
std::optional<FrameSpan> read_frame(Bytes data, std::size_t start)
{
    Cursor cursor{data, start};
    const std::optional<std::uint32_t> bits = cursor.bits(length_bits);
    if (!bits || *bits <= length_bits || *bits == 0x7fff) {
        return std::nullopt;
    }
    if (!cursor.skip(*bits - length_bits)) {
        return std::nullopt;
    }
    return FrameSpan{start, next_frame(data, start, cursor.pos)};
}

// Las palabras de un contexto en memoria del juego, que el juego lee y escribe a la vez.
struct Context {
    volatile std::uint32_t* words = nullptr;

    std::uint32_t get(int word) const { return words[word]; }
    void set(int word, std::uint32_t value) const { words[word] = value; }
    std::uint32_t field(int word, unsigned shift, unsigned bits) const
    {
        return (get(word) >> shift) & ((1u << bits) - 1);
    }
    void set_field(int word, unsigned shift, unsigned bits, std::uint32_t value) const
    {
        const std::uint32_t mask = ((1u << bits) - 1) << shift;
        set(word, (get(word) & ~mask) | ((value << shift) & mask));
    }
    std::size_t channels() const { return 1 + field(1, 29, 1); }
};

struct Voice {
    std::size_t pending = 0; // muestras (de todos los canales) por escribir
    std::size_t skip = 0;    // muestras por canal que saltar todavía
    bool ended = false;
};

struct VoiceSlot {
    std::mutex mutex; // una orden para una voz no espera a que se llenen las otras
    std::optional<Voice> voice;
};

struct Xma {
    std::uintptr_t array = 0; // dirección del anfitrión de la tabla de contextos
    std::vector<std::unique_ptr<VoiceSlot>> voices;

    std::optional<Context> context(std::uint32_t index) const
    {
        if (index >= voices.size() || array == 0) {
            return std::nullopt;
        }
        return Context{reinterpret_cast<volatile std::uint32_t*>(array + std::size_t{index} * 64)};
    }
};

std::shared_mutex g_xma_mutex; // de escritura solo al dar o quitar las tablas
Xma g_xma;

// La siguiente trama de la entrada actual, contada en `voice.pending`; false cuando no
// queda nada que recorrer.
bool walk(Context context, Voice& voice)
{
    const std::uint32_t valid = context.field(0, 20, 2);
    if (voice.ended) {
        // El juego puede rellenar cualquiera de las entradas con el contexto encendido.
        if (valid == 0) {
            return false;
        }
        voice.ended = false;
        if (context.field(2, 26, 5) == input_invalid) {
            context.set_field(2, 26, 6, 0);
        }
    }
    const std::size_t channels = context.channels();
    std::uint32_t current = context.field(4, 31, 1);
    if ((valid & (1u << current)) == 0) {
        if ((valid & (1u << (1 - current))) == 0) {
            voice.ended = true;
            g_totals.xma_ended.fetch_add(1, std::memory_order_relaxed);
            context.set_field(2, 26, 5, input_invalid);
            context.set_field(2, 31, 1, 1);
            return voice.pending != 0;
        }
        current = 1 - current;
        context.set_field(4, 31, 1, current);
        context.set_field(2, 0, 26, 0);
    }
    const std::uint32_t address = current == 0 ? context.get(5) : context.get(6);
    const std::uint32_t packets = current == 0 ? context.field(0, 0, 12) : context.field(1, 0, 12);
    const std::size_t length = std::size_t{packets} * packet_bytes;
    const std::uint8_t* bytes = length == 0 ? nullptr : heap_bytes(address & ~0x7ffu, length);
    if (bytes == nullptr) {
        context.set_field(0, 20 + current, 1, 0);
        return true;
    }
    const Bytes data{bytes, length};
    std::size_t at = context.field(2, 0, 26);
    if (at < 32) {
        const std::optional<PacketHeader> first = packet_header(data, 0);
        at = 32 + (first ? first->first_frame_bit : 0);
    }
    const std::optional<FrameSpan> frame = read_frame(data, at);
    if (!frame) {
        context.set_field(0, 20 + current, 1, 0); // esta entrada se ha gastado
        return true;
    }
    g_totals.xma_frames.fetch_add(1, std::memory_order_relaxed);
    std::size_t samples = frame_samples * channels;
    std::size_t next = frame->next.value_or(0);
    const std::uint32_t loops = context.field(0, 12, 8);
    const std::size_t loop_end = context.field(4, 0, 26);
    const bool ends_loop = loop_end != 0 &&
        (frame->start == loop_end || (frame->start < loop_end && (!frame->next || loop_end < *frame->next)));
    const bool looping = loops > 0 && ends_loop;
    if (looping) {
        samples = std::min(samples, (context.field(1, 12, 2) + 1) * subframe_samples * channels);
        next = context.field(3, 0, 26);
        if (loops != 255) {
            context.set_field(0, 12, 8, loops - 1);
        }
    }
    // Lo que queda por saltar es de esta trama (la primera, o la primera de una vuelta).
    const std::size_t skipped = std::min(voice.skip * channels, samples);
    voice.skip -= skipped / channels;
    voice.pending += samples - skipped;
    if (looping) {
        voice.skip = context.field(1, 17, 3) * subframe_samples;
    }
    if (next == 0) {
        context.set_field(0, 20 + current, 1, 0);
    }
    context.set_field(2, 0, 26, static_cast<std::uint32_t>(next));
    return true;
}

// Llena de silencio la salida de una voz hasta donde haya sitio.
void pump(Context context, Voice& voice)
{
    const std::uint32_t size = context.field(0, 22, 5);
    if (size == 0) {
        return;
    }
    while (context.field(1, 31, 1) == 1) {
        // Un salto o un cambio de entrada pueden avanzar sin dar muestras: pasos
        // limitados, para que una voz rota que da vueltas no retenga su cerrojo.
        for (int step = 0; step < 8; ++step) {
            if (voice.pending >= samples_per_block || !walk(context, voice)) {
                break;
            }
        }
        if (voice.pending == 0 || (voice.pending < samples_per_block && !voice.ended)) {
            return;
        }
        // El bloque de escritura también es del juego: se toma módulo el anillo.
        std::uint32_t write = context.field(0, 27, 5) % size;
        std::uint8_t* out = heap_bytes(context.get(7) + write * static_cast<std::uint32_t>(block_bytes), block_bytes);
        if (out == nullptr) {
            return;
        }
        std::memset(out, 0, block_bytes);
        voice.pending -= std::min(voice.pending, samples_per_block);
        g_totals.xma_blocks.fetch_add(1, std::memory_order_relaxed);
        write = (write + 1) % size;
        context.set_field(0, 27, 5, write);
        if (write == context.field(9, 0, 5) % size) {
            context.set_field(1, 31, 1, 0); // lleno hasta que el juego lea
        }
    }
}

// El hilo que llena los anillos: arranca con la primera voz y se despierta cuando una
// voz se enciende o el juego lee de ella. Un bloque de 256 bytes dura 2,7 ms a 48 kHz.
std::mutex g_decoder_mutex;
std::condition_variable g_decoder_wake;
bool g_decoder_started = false;
bool g_decoder_poked = false;

void decoder_loop()
{
    for (;;) {
        {
            const std::shared_lock<std::shared_mutex> lock(g_xma_mutex);
            for (std::uint32_t index = 0; index < g_xma.voices.size(); ++index) {
                const std::optional<Context> context = g_xma.context(index);
                VoiceSlot& voice_slot = *g_xma.voices[index];
                const std::lock_guard<std::mutex> voice_lock(voice_slot.mutex);
                if (context && voice_slot.voice) {
                    pump(*context, *voice_slot.voice);
                }
            }
        }
        std::unique_lock<std::mutex> lock(g_decoder_mutex);
        g_decoder_wake.wait_for(lock, std::chrono::milliseconds(2), [] { return g_decoder_poked; });
        g_decoder_poked = false;
    }
}

void wake_decoder()
{
    const std::lock_guard<std::mutex> lock(g_decoder_mutex);
    if (!g_decoder_started) {
        g_decoder_started = true;
        std::thread(&decoder_loop).detach();
    }
    g_decoder_poked = true;
    g_decoder_wake.notify_one();
}

void xma_enable(const Xma& xma, std::uint32_t index)
{
    const std::optional<Context> context = xma.context(index);
    if (!context) {
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(xma.voices[index]->mutex);
        context->set_field(2, 26, 6, 0);
        Voice voice;
        voice.skip = context->field(1, 24, 3) * subframe_samples;
        xma.voices[index]->voice = voice;
    }
    g_totals.xma_enabled.fetch_add(1, std::memory_order_relaxed);
    wake_decoder();
}

void xma_disable(const Xma& xma, std::uint32_t index)
{
    if (!xma.context(index)) {
        return;
    }
    const std::lock_guard<std::mutex> lock(xma.voices[index]->mutex);
    xma.voices[index]->voice.reset();
}

// El juego adelanta su bloque de lectura, lo que deja sitio en la salida.
void xma_advance_read(const Xma& xma, std::uint32_t index, std::uint32_t blocks)
{
    const std::optional<Context> context = xma.context(index);
    if (!context) {
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(xma.voices[index]->mutex);
        const std::uint32_t size = std::max<std::uint32_t>(context->field(0, 22, 5), 1);
        context->set_field(9, 0, 5, (context->field(9, 0, 5) + blocks % size) % size);
        if (blocks > 0) {
            context->set_field(1, 31, 1, 1);
        }
    }
    wake_decoder();
}

constexpr std::uint32_t enable_xma = 5;
constexpr std::uint32_t enable_xmas = 6;
constexpr std::uint32_t disable_xma = 7;
constexpr std::uint32_t disable_xmas = 8;
constexpr std::uint32_t advance_xma_read = 18;

struct Words {
    const void* data = nullptr;
    std::uint32_t operator()(std::size_t at, std::uint32_t otherwise) const
    {
        if (data == nullptr) {
            return otherwise;
        }
        std::uint32_t value = 0;
        std::memcpy(&value, static_cast<const std::uint8_t*>(data) + at * 4, 4);
        return value;
    }
};

// Una orden XMA; false si no es de las XMA.
bool xma_command(std::uint32_t command, Words word)
{
    const std::shared_lock<std::shared_mutex> lock(g_xma_mutex);
    switch (command) {
    case enable_xma:
        xma_enable(g_xma, word(0, UINT32_MAX));
        return true;
    case disable_xma:
        xma_disable(g_xma, word(0, UINT32_MAX));
        return true;
    case enable_xmas:
    case disable_xmas:
        for (std::uint32_t index = 0; index < g_xma.voices.size(); ++index) {
            if ((word(index / 32, 0) & (1u << (index % 32))) != 0) {
                if (command == enable_xmas) {
                    xma_enable(g_xma, index);
                } else {
                    xma_disable(g_xma, index);
                }
            }
        }
        return true;
    case advance_xma_read:
        xma_advance_read(g_xma, word(0, UINT32_MAX), word(1, 0));
        return true;
    default:
        return false;
    }
}

std::mutex g_contexts_mutex;
std::optional<std::array<void*, 6>> g_contexts;

HRESULT WINAPI AcpHalAllocateShapeContexts(ShapeContexts* contexts)
{
    if (contexts == nullptr) {
        return E_INVALIDARG;
    }
    const std::lock_guard<std::mutex> lock(g_contexts_mutex);
    if (g_contexts) {
        return E_FAIL;
    }
    std::uint32_t counts[6];
    std::memcpy(counts, contexts->counts, sizeof(counts));
    std::array<void*, 6> arrays{};
    std::uint32_t addresses[6] = {};
    for (int i = 0; i < 6; ++i) {
        if (counts[i] == 0) {
            continue;
        }
        arrays[i] = heap_alloc(std::size_t{counts[i]} * context_bytes[i], 256, &addresses[i]);
        if (arrays[i] == nullptr) {
            for (void* allocated : arrays) {
                heap_free(allocated);
            }
            return E_OUTOFMEMORY;
        }
    }
    std::memcpy(contexts->arrays, arrays.data(), sizeof(contexts->arrays));
    std::memcpy(contexts->apu, addresses, sizeof(contexts->apu));
    g_contexts = arrays;
    const std::unique_lock<std::shared_mutex> xma_lock(g_xma_mutex);
    g_xma.array = reinterpret_cast<std::uintptr_t>(arrays[4]);
    g_xma.voices.clear();
    for (std::uint32_t i = 0; i < counts[4]; ++i) {
        g_xma.voices.push_back(std::make_unique<VoiceSlot>());
    }
    return S_OK;
}

HRESULT WINAPI AcpHalReleaseShapeContexts()
{
    const std::lock_guard<std::mutex> lock(g_contexts_mutex);
    if (!g_contexts) {
        return E_FAIL;
    }
    {
        const std::unique_lock<std::shared_mutex> xma_lock(g_xma_mutex);
        g_xma.array = 0;
        g_xma.voices.clear();
    }
    for (void* array : *g_contexts) {
        heap_free(array);
    }
    g_contexts.reset();
    return S_OK;
}

// --- el coprocesador de audio ---------------------------------------------------------
//
// Cada orden se da por hecha al recibirla y se acusa como lo haría el hardware: los
// registros de mensajes valen, un grafo de flujo se completa sin procesar, una orden con
// identificador se confirma y su palabra de aviso se pone a 1. La biblioteca de audio
// del juego espera dentro de su arranque a que se confirme su primera orden.
// Atajo: las órdenes de las otras unidades SHAPE se acusan pero no se llevan a cabo.

constexpr std::uint32_t load_flowgraph = 1;
constexpr std::uint32_t register_messages = 2;
constexpr std::uint32_t unregister_messages = 3;

constexpr std::uint32_t flowgraph_completed = 0x02;
constexpr std::uint32_t command_completed = 0x10;
constexpr std::uint32_t disconnected = 0x80;

constexpr std::uint64_t frames_per_second = 375; // tramas de 128 muestras a 48 kHz

#pragma pack(push, 1)
struct AcpMessage {
    std::uint32_t kind;
    std::uint32_t dropped;
    std::uint32_t usec;
    std::uint8_t data[16];
};
#pragma pack(pop)
static_assert(sizeof(AcpMessage) == 28);

struct AcpState {
    std::mutex mutex;
    bool connected = false;
    std::uint32_t mask = 0; // tipos de mensaje que el juego quiere
    std::deque<AcpMessage> messages;
    std::size_t capacity = 0; // tamaño de la cola dado al conectar
    std::uint32_t dropped = 0;
    Clock::time_point since = Clock::now();

    std::uint64_t usec() const
    {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - since).count());
    }

    // Encola un mensaje que el juego quiere; con la cola llena se pierde y se cuenta en
    // el siguiente que quepa.
    void post(std::uint32_t kind, const void* data, std::size_t length)
    {
        if ((mask & kind) == 0) {
            return;
        }
        if (messages.size() >= capacity) {
            ++dropped;
            g_totals.acp_dropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        AcpMessage message{};
        message.kind = kind;
        message.dropped = dropped;
        message.usec = static_cast<std::uint32_t>(usec());
        std::memcpy(message.data, data, std::min(length, sizeof(message.data)));
        dropped = 0;
        messages.push_back(message);
        g_totals.acp_messages.fetch_add(1, std::memory_order_relaxed);
    }
};

struct Acp {
    const void* const* table;
    AcpState* state;
};

HRESULT WINAPI acp_connect(Acp* acp, std::uint32_t commands, std::uint32_t messages)
{
    if (commands == 0) {
        return E_INVALIDARG;
    }
    const std::lock_guard<std::mutex> lock(acp->state->mutex);
    acp->state->connected = true;
    acp->state->capacity = messages;
    return S_OK;
}

HRESULT WINAPI acp_disconnect(Acp* acp)
{
    AcpState& state = *acp->state;
    const std::lock_guard<std::mutex> lock(state.mutex);
    if (!state.connected) {
        return E_FAIL;
    }
    state.post(disconnected, nullptr, 0);
    state.connected = false;
    return S_OK;
}

HRESULT WINAPI acp_submit(Acp* acp, std::uint32_t command, std::uint64_t id, std::uint32_t, const void* data,
    std::uint32_t notification)
{
    g_totals.acp_commands.fetch_add(1, std::memory_order_relaxed);
    if (command < 64) {
        g_totals.acp_kinds.fetch_or(std::uint64_t{1} << command, std::memory_order_relaxed);
    }
    const Words word{data};
    AcpState& state = *acp->state;
    const std::lock_guard<std::mutex> lock(state.mutex);
    switch (command) {
    case register_messages:
        state.mask |= word(0, 0);
        break;
    case unregister_messages:
        state.mask &= ~word(0, 0);
        break;
    case load_flowgraph: {
        const std::uint32_t flowgraph = word(1, 0);
        state.post(flowgraph_completed, &flowgraph, sizeof(flowgraph));
        break;
    }
    default:
        xma_command(command, word);
        break;
    }
    if (id != 0) {
        std::uint8_t done[16];
        const auto frame = static_cast<std::uint32_t>(state.usec() * frames_per_second / 1000000);
        std::memcpy(done, &command, 4);
        std::memcpy(done + 4, &id, 8);
        std::memcpy(done + 12, &frame, 4);
        state.post(command_completed, done, sizeof(done));
    }
    if (notification != 0) {
        if (std::uint8_t* word_address = heap_bytes(notification, 4)) {
            *reinterpret_cast<volatile std::uint32_t*>(word_address) = 1;
        }
    }
    return S_OK;
}

bool WINAPI acp_pop_message(Acp* acp, AcpMessage* out)
{
    AcpState& state = *acp->state;
    const std::lock_guard<std::mutex> lock(state.mutex);
    if (state.messages.empty()) {
        return false;
    }
    if (out != nullptr) {
        std::memcpy(out, &state.messages.front(), sizeof(AcpMessage));
    }
    state.messages.pop_front();
    return true;
}

std::uint32_t WINAPI acp_message_count(Acp* acp)
{
    const std::lock_guard<std::mutex> lock(acp->state->mutex);
    return static_cast<std::uint32_t>(acp->state->messages.size());
}

void WINAPI acp_release(Acp* acp)
{
    delete acp->state;
    delete acp;
}

const void* const acp_table[6] = {
    slot(&acp_connect),       // Connect
    slot(&acp_disconnect),    // Disconnect
    slot(&acp_submit),        // SubmitCommand
    slot(&acp_pop_message),   // PopMessage
    slot(&acp_message_count), // GetMessageCount
    slot(&acp_release),       // Release
};

HRESULT WINAPI AcpHalCreate(Acp** out)
{
    if (out == nullptr) {
        return E_INVALIDARG;
    }
    *out = new Acp{acp_table, new AcpState};
    return S_OK;
}

// --- el descodificador Opus (xapu.dll), en silencio -------------------------------------
//
// El juego se conecta una vez, recibe un bloque de memoria para sus paquetes y su
// salida, y encola órdenes por flujo (activar, procesar, reiniciar, desactivar) de las
// que saca un resultado cada una, en el mismo orden. Cada orden se resuelve al
// encolarla. Procesar un paquete da las muestras que dice su cabecera (el byte TOC de
// Opus), todas a cero.
// Atajo: sin descodificar; sin conversión de frecuencia (otros tipos de conexión).

constexpr HRESULT xapu_error(std::uint32_t code)
{
    return static_cast<HRESULT>(0x8AC81000u + code);
}
constexpr HRESULT queue_full = xapu_error(0);
constexpr HRESULT invalid_command = xapu_error(2);
constexpr HRESULT invalid_stream = xapu_error(3);
constexpr HRESULT already_active = xapu_error(5);
constexpr HRESULT bad_packet = xapu_error(8);

constexpr std::uint32_t decode_opus = 1;
constexpr std::uint32_t activate = 1;
constexpr std::uint32_t deactivate = 2;
constexpr std::uint32_t process = 3;
constexpr std::uint32_t notify = 4;
constexpr std::uint32_t reset = 5;
constexpr std::uint32_t signal_result = 1;   // opción de orden: avisar con el evento
constexpr std::uint32_t result_event = 8;    // opción de conexión: crear el evento
constexpr std::size_t max_frames = 5760;     // el paquete Opus más largo, 120 ms a 48 kHz

struct ConnectInput {
    std::uint32_t process;
    std::uint32_t streams;
    std::uint32_t commands_per_stream;
    std::uint32_t memory;
    std::uint32_t frames_per_output;
    std::uint32_t options;
};

struct ConnectOutput {
    void* memory;
    HANDLE result_event;
};

#pragma pack(push, 1)
struct CommandId {
    std::uint32_t kind;
    std::uint32_t stream;
    std::uint32_t sequence;
    std::uint32_t options;
    std::uint64_t context;
};

struct ActivateCommand {
    CommandId id;
    std::uint32_t channels;
};

struct ProcessCommand {
    CommandId id;
    float pitch_ramp;
    float target_pitch;
    std::uint32_t first_frame;
    std::uint32_t frame_count;
    std::uint32_t input_length;
    const std::uint8_t* input;
    std::uint32_t output_length;
    std::uint8_t* output;
};

struct ApuResult {
    CommandId id;
    std::uint32_t state;
    std::uint64_t state_data;
    std::uint64_t usec;
    HRESULT error;
    std::uint32_t frames;
    std::uint32_t output_length;
    std::uint8_t* output;
    float pitch;
    std::uint32_t input_length;
    const std::uint8_t* input;
};
#pragma pack(pop)
static_assert(sizeof(CommandId) == 24);
static_assert(sizeof(ApuResult) == 0x50);
static_assert(sizeof(ProcessCommand) == 64);

struct Connection {
    void* memory = nullptr;
    HANDLE event = nullptr;
    std::uint32_t options = 0;
    std::uint32_t per_stream = 0;
    std::mutex mutex;
    std::vector<std::uint32_t> channels; // 0: flujo sin activar
    std::vector<std::uint32_t> queued;   // resultados sin sacar, por flujo
    std::deque<ApuResult> results;
    std::uint32_t commands = 0;
    std::uint32_t dequeued = 0;
};

// Muestras por canal de un paquete Opus, por su byte TOC; 0 si no es válido.
std::size_t opus_samples(const std::uint8_t* packet, std::uint32_t length)
{
    if (packet == nullptr || length == 0) {
        return 0;
    }
    const std::uint32_t toc = packet[0];
    const std::uint32_t config = toc >> 3;
    std::size_t per_frame = 0;
    if (config < 12) {
        constexpr std::size_t silk[4] = {480, 960, 1920, 2880};
        per_frame = silk[config & 3];
    } else if (config < 16) {
        per_frame = (config & 1) != 0 ? 960 : 480;
    } else {
        per_frame = std::size_t{120} << (config & 3);
    }
    std::size_t frames = 0;
    switch (toc & 3) {
    case 0:
        frames = 1;
        break;
    case 1:
    case 2:
        frames = 2;
        break;
    default:
        if (length < 2) {
            return 0;
        }
        frames = packet[1] & 0x3f;
        break;
    }
    const std::size_t samples = frames * per_frame;
    return samples <= max_frames ? samples : 0;
}

HRESULT WINAPI XApuConnect(const ConnectInput* input, ConnectOutput* output, Connection** handle)
{
    if (input == nullptr || output == nullptr || handle == nullptr) {
        return E_INVALIDARG;
    }
    if (input->streams < 1 || input->streams > 500 || input->commands_per_stream < 1 ||
        input->commands_per_stream > 16 || input->memory == 0) {
        return E_INVALIDARG;
    }
    if (input->process != decode_opus) {
        return E_NOTIMPL;
    }
    if (input->frames_per_output != 0) {
        return E_INVALIDARG;
    }
    void* memory = host_pages(input->memory);
    if (memory == nullptr) {
        return E_OUTOFMEMORY;
    }
    HANDLE event = nullptr;
    if ((input->options & result_event) != 0) {
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (event == nullptr) {
            VirtualFree(memory, 0, MEM_RELEASE);
            return E_OUTOFMEMORY;
        }
    }
    auto* connection = new Connection;
    connection->memory = memory;
    connection->event = event;
    connection->options = input->options;
    connection->per_stream = input->commands_per_stream;
    connection->channels.assign(input->streams, 0);
    connection->queued.assign(input->streams, 0);
    g_totals.opus_connections.fetch_add(1, std::memory_order_relaxed);
    output->memory = memory;
    output->result_event = event;
    *handle = connection;
    return S_OK;
}

HRESULT WINAPI XApuDisconnect(Connection* connection)
{
    if (connection == nullptr) {
        return E_INVALIDARG;
    }
    if (connection->event != nullptr) {
        CloseHandle(connection->event);
    }
    VirtualFree(connection->memory, 0, MEM_RELEASE);
    delete connection;
    return S_OK;
}

void process_packet(std::uint32_t channels, const ProcessCommand& command, ApuResult& result)
{
    result.input = command.input;
    result.input_length = command.input_length;
    result.output = command.output;
    if (command.input == nullptr || command.output == nullptr || command.input_length == 0) {
        result.error = E_INVALIDARG;
        return;
    }
    const std::size_t decoded = opus_samples(command.input, command.input_length);
    if (decoded == 0) {
        result.error = bad_packet;
        g_totals.opus_refused.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const std::size_t first = std::min<std::size_t>(command.first_frame, decoded);
    const std::size_t frames = std::min({decoded - first, std::size_t{command.frame_count},
        std::size_t{command.output_length} / (4 * channels)});
    const std::size_t bytes = frames * channels * 4;
    if (bytes > 0) {
        std::memset(command.output, 0, bytes); // entrelazada o no, el silencio es el mismo
    }
    result.frames = static_cast<std::uint32_t>(frames);
    result.output_length = static_cast<std::uint32_t>(bytes);
    g_totals.opus_packets.fetch_add(1, std::memory_order_relaxed);
}

HRESULT WINAPI XApuEnqueueCommand(Connection* connection, const CommandId* command, std::uint32_t* total)
{
    if (connection == nullptr || command == nullptr) {
        return E_INVALIDARG;
    }
    CommandId id;
    std::memcpy(&id, command, sizeof(id));
    const std::lock_guard<std::mutex> lock(connection->mutex);
    if (id.stream >= connection->channels.size()) {
        return invalid_stream;
    }
    if (connection->queued[id.stream] >= connection->per_stream) {
        return queue_full;
    }
    ApuResult result{};
    result.id = id;
    result.error = S_OK;
    result.pitch = 1.0f;
    std::uint32_t& channels = connection->channels[id.stream];
    switch (id.kind) {
    case activate: {
        ActivateCommand activate_command;
        std::memcpy(&activate_command, command, sizeof(activate_command));
        if (channels != 0) {
            result.error = already_active;
        } else if (activate_command.channels < 1 || activate_command.channels > 2) {
            result.error = E_INVALIDARG;
        } else {
            channels = activate_command.channels;
        }
        break;
    }
    case deactivate:
        channels = 0;
        break;
    case reset:
    case notify:
        break;
    case process: {
        ProcessCommand process_command;
        std::memcpy(&process_command, command, sizeof(process_command));
        if (channels == 0) {
            result.error = invalid_stream;
        } else {
            process_packet(channels, process_command, result);
        }
        break;
    }
    default:
        return invalid_command;
    }
    ++connection->queued[id.stream];
    ++connection->commands;
    connection->results.push_back(result);
    g_totals.opus_commands.fetch_add(1, std::memory_order_relaxed);
    if (total != nullptr) {
        *total = connection->commands;
    }
    if ((id.options & signal_result) != 0 && connection->event != nullptr) {
        SetEvent(connection->event);
    }
    return S_OK;
}

HRESULT WINAPI XApuDequeueResult(Connection* connection, ApuResult* out)
{
    if (connection == nullptr || out == nullptr) {
        return E_INVALIDARG;
    }
    const std::lock_guard<std::mutex> lock(connection->mutex);
    if (connection->results.empty()) {
        return xapu_error(1); // todavía sin resultado: el juego pregunta otra vez
    }
    const ApuResult result = connection->results.front();
    connection->results.pop_front();
    --connection->queued[result.id.stream];
    ++connection->dequeued;
    std::memcpy(out, &result, sizeof(result));
    return S_OK;
}

std::uint32_t WINAPI XApuGetResultCount(Connection* connection, std::uint32_t* total)
{
    if (connection == nullptr) {
        return 0;
    }
    const std::lock_guard<std::mutex> lock(connection->mutex);
    if (total != nullptr) {
        *total = connection->dequeued;
    }
    return static_cast<std::uint32_t>(connection->results.size());
}

// --- el DSP (chad.dll), en silencio ----------------------------------------------------
//
// Flujos que convolucionan bloques de muestras con una respuesta al impulso
// (reverberación) u otras transformaciones por bloque. Al activar un flujo se le da al
// juego un bloque de estado cuya segunda palabra es el número de la última orden hecha y
// la cuarta su resultado; el juego lo mira un bloque después y una orden tardía es para
// él un desbordamiento. Cada orden se completa al enviarla, con la salida a cero.
// Atajo: sin convolución (la disposición de las respuestas al impulso del hardware no se
// conoce): los retornos de reverberación salen secos.

constexpr std::uint32_t convolution = 1;
constexpr std::uint32_t stereo_options = 2 | 8;
constexpr std::uint32_t not_for_convolution = 4;

struct Dsp {
    std::uint32_t max_streams = 0;
    std::mutex mutex;
    std::uint32_t active = 0;
};

#pragma pack(push, 1)
struct StreamDesc {
    std::uint32_t kind;
    std::uint32_t options;
    std::uint32_t frames;
    std::uint32_t channels;
    std::uint32_t ir_floats;
    const float* ir;
};
#pragma pack(pop)

struct DspStatus {
    std::uint32_t submitted;
    std::uint32_t completed;
    std::uint32_t reserved;
    HRESULT result;
};

struct DspStream {
    Dsp* dsp = nullptr;
    std::uint32_t frames = 0;
    std::uint32_t channels = 0;
    DspStatus status{};
};

struct DspCommand {
    float gains[2];
    const float* input;
    float* output;
    std::uint64_t reserved;
};

HRESULT WINAPI XDspConnectWithMaximumStreamLimit(void* base, std::uint32_t base_length, std::uint32_t ir_seconds,
    std::uint32_t max_streams, std::uint32_t max_channels, Dsp** out)
{
    if (base == nullptr || base_length < (1u << 16) || base_length > (500u << 20) || ir_seconds > 128 ||
        max_streams > 256 || max_channels > 2) {
        return E_INVALIDARG;
    }
    if (out == nullptr) {
        return E_POINTER;
    }
    auto* dsp = new Dsp;
    dsp->max_streams = max_streams;
    *out = dsp;
    return S_OK;
}

HRESULT WINAPI XDspDisconnect(Dsp* dsp)
{
    if (dsp == nullptr) {
        return E_INVALIDARG;
    }
    delete dsp;
    return S_OK;
}

bool valid_stream(const StreamDesc& desc)
{
    bool shape = false;
    if (desc.kind == convolution) {
        shape = desc.channels >= 1 && desc.channels <= 2 && (desc.frames == 512 || desc.frames == 1024) &&
            (desc.options & not_for_convolution) == 0;
    } else {
        shape = desc.channels == 1 && (desc.frames == 512 || desc.frames == 1024 || desc.frames == 2048);
    }
    return shape && ((desc.options & stereo_options) == 0 || desc.channels == 2);
}

HRESULT WINAPI XDspActivate(Dsp* dsp, const StreamDesc* desc, const DspStatus** status, DspStream** stream)
{
    if (status == nullptr || stream == nullptr) {
        return E_POINTER;
    }
    if (dsp == nullptr || desc == nullptr) {
        return E_INVALIDARG;
    }
    StreamDesc copy;
    std::memcpy(&copy, desc, sizeof(copy));
    if (!valid_stream(copy)) {
        return E_INVALIDARG;
    }
    {
        const std::lock_guard<std::mutex> lock(dsp->mutex);
        if (dsp->active >= dsp->max_streams) {
            return E_OUTOFMEMORY;
        }
        ++dsp->active;
    }
    auto* created = new DspStream;
    created->dsp = dsp;
    created->frames = copy.frames;
    created->channels = copy.channels;
    created->status.result = S_OK;
    g_totals.dsp_streams.fetch_add(1, std::memory_order_relaxed);
    *status = &created->status;
    *stream = created;
    return S_OK;
}

HRESULT WINAPI XDspDeactivate(DspStream* stream)
{
    if (stream == nullptr) {
        return E_INVALIDARG;
    }
    {
        const std::lock_guard<std::mutex> lock(stream->dsp->mutex);
        --stream->dsp->active;
    }
    delete stream;
    return S_OK;
}

HRESULT WINAPI XDspSubmitCommand(DspStream* stream, const DspCommand* command, std::uint32_t* ticket)
{
    if (stream == nullptr || command == nullptr) {
        return E_INVALIDARG;
    }
    if (command->output != nullptr) {
        std::memset(command->output, 0, std::size_t{stream->frames} * stream->channels * sizeof(float));
    }
    volatile DspStatus& status = stream->status;
    const std::uint32_t next = status.submitted + 1;
    status.submitted = next;
    status.result = S_OK;
    status.completed = next;
    g_totals.dsp_blocks.fetch_add(1, std::memory_order_relaxed);
    if (ticket != nullptr) {
        *ticket = next;
    }
    return S_OK;
}

std::string count_line(const char* format, unsigned long long a, unsigned long long b = 0,
    unsigned long long c = 0, unsigned long long d = 0)
{
    char text[256];
    std::snprintf(text, sizeof(text), format, a, b, c, d);
    return text;
}

} // namespace

std::vector<loader::OwnExport> audio_exports()
{
    return {
        loader::OwnExport{"acphal.dll", "ApuCreateHeap", entry(&ApuCreateHeap)},
        loader::OwnExport{"acphal.dll", "ApuAlloc", entry(&ApuAlloc)},
        loader::OwnExport{"acphal.dll", "ApuFree", entry(&ApuFree)},
        loader::OwnExport{"acphal.dll", "ApuMapApuAddress", entry(&ApuMapApuAddress)},
        loader::OwnExport{"acphal.dll", "ApuMapVirtualAddress", entry(&ApuMapVirtualAddress)},
        loader::OwnExport{"acphal.dll", "ApuIsVirtualAddressValid", entry(&ApuIsVirtualAddressValid)},
        loader::OwnExport{"acphal.dll", "AcpHalCreate", entry(&AcpHalCreate)},
        loader::OwnExport{"acphal.dll", "AcpHalAllocateShapeContexts", entry(&AcpHalAllocateShapeContexts)},
        loader::OwnExport{"acphal.dll", "AcpHalReleaseShapeContexts", entry(&AcpHalReleaseShapeContexts)},
        loader::OwnExport{"xapu.dll", "XApuConnect", entry(&XApuConnect)},
        loader::OwnExport{"xapu.dll", "XApuDisconnect", entry(&XApuDisconnect)},
        loader::OwnExport{"xapu.dll", "XApuEnqueueCommand", entry(&XApuEnqueueCommand)},
        loader::OwnExport{"xapu.dll", "XApuDequeueResult", entry(&XApuDequeueResult)},
        loader::OwnExport{"xapu.dll", "XApuGetResultCount", entry(&XApuGetResultCount)},
        loader::OwnExport{"chad.dll", "XDspConnectWithMaximumStreamLimit", entry(&XDspConnectWithMaximumStreamLimit)},
        loader::OwnExport{"chad.dll", "XDspDisconnect", entry(&XDspDisconnect)},
        loader::OwnExport{"chad.dll", "XDspActivate", entry(&XDspActivate)},
        loader::OwnExport{"chad.dll", "XDspDeactivate", entry(&XDspDeactivate)},
        loader::OwnExport{"chad.dll", "XDspSubmitCommand", entry(&XDspSubmitCommand)},
    };
}

std::vector<loader::ImportRule> audio_rules()
{
    return {loader::ImportRule{"xaudio2_9.dll", "", loader::ImportClass::windows}};
}

void audio_reset()
{
    {
        const std::lock_guard<std::mutex> lock(g_contexts_mutex);
        g_contexts.reset();
    }
    {
        const std::unique_lock<std::shared_mutex> lock(g_xma_mutex);
        g_xma.array = 0;
        g_xma.voices.clear();
    }
    std::vector<void*> blocks;
    {
        const std::lock_guard<std::mutex> lock(g_heap_mutex);
        for (const auto& [host, block] : g_heap.blocks) {
            blocks.push_back(reinterpret_cast<void*>(host));
        }
    }
    for (void* block : blocks) {
        heap_free(block);
    }
    const std::lock_guard<std::mutex> lock(g_heap_mutex);
    g_heap = Heap{};
}

std::vector<std::string> audio_notes()
{
    const Totals& t = g_totals;
    const auto get = [](const std::atomic<unsigned long long>& value) { return value.load(std::memory_order_relaxed); };
    std::vector<std::string> notes;
    notes.push_back(count_line("memoria de audio: %llu bloques vivos, %llu KiB", get(t.heap_blocks),
        get(t.heap_bytes) / 1024));
    std::string kinds;
    const std::uint64_t seen = t.acp_kinds.load(std::memory_order_relaxed);
    for (unsigned kind = 0; kind < 64; ++kind) {
        if ((seen & (std::uint64_t{1} << kind)) != 0) {
            kinds += (kinds.empty() ? "" : " ") + std::to_string(kind);
        }
    }
    notes.push_back(count_line("coprocesador: %llu órdenes, %llu mensajes, %llu perdidos por cola llena",
                        get(t.acp_commands), get(t.acp_messages), get(t.acp_dropped)) +
        (kinds.empty() ? std::string() : ", tipos " + kinds));
    notes.push_back(count_line("XMA en silencio: %llu voces encendidas, %llu tramas recorridas, %llu bloques escritos, "
                               "%llu entradas agotadas",
        get(t.xma_enabled), get(t.xma_frames), get(t.xma_blocks), get(t.xma_ended)));
    notes.push_back(count_line("Opus en silencio: %llu conexiones, %llu órdenes, %llu paquetes, %llu rechazados",
        get(t.opus_connections), get(t.opus_commands), get(t.opus_packets), get(t.opus_refused)));
    notes.push_back(count_line("DSP en silencio: %llu flujos, %llu bloques", get(t.dsp_streams), get(t.dsp_blocks)));
    return notes;
}

} // namespace lt::console
