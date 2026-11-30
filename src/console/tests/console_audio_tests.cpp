// Pruebas del audio en silencio. Llaman a las funciones como las llamaría el juego: por
// la dirección que el cargador pondría en su casilla, y a los objetos por su tabla.
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#include <windows.h>

#include "check.h"
#include "lt/console/audio.h"

using namespace lt::console;

namespace {

template <typename Function>
Function find(const char* symbol)
{
    for (const lt::loader::OwnExport& own : audio_exports()) {
        if (own.symbol == symbol) {
            return reinterpret_cast<Function>(own.function);
        }
    }
    return nullptr;
}

using CreateHeapFn = HRESULT(WINAPI*)(std::uint32_t, std::uint32_t);
using AllocFn = HRESULT(WINAPI*)(void**, std::uint32_t*, std::uint32_t, std::uint32_t, std::uint32_t);
using FreeFn = void(WINAPI*)(void*);
using MapApuFn = void*(WINAPI*)(std::uint32_t);
using MapVirtualFn = std::uint32_t(WINAPI*)(const void*);
using ValidFn = bool(WINAPI*)(const void*, std::uint32_t);
using CreateAcpFn = HRESULT(WINAPI*)(void**);
using ContextsFn = HRESULT(WINAPI*)(void*);
using ReleaseContextsFn = HRESULT(WINAPI*)();

using ConnectFn = HRESULT(WINAPI*)(void*, std::uint32_t, std::uint32_t);
using SubmitFn = HRESULT(WINAPI*)(void*, std::uint32_t, std::uint64_t, std::uint32_t, const void*, std::uint32_t);
using PopFn = bool(WINAPI*)(void*, void*);
using CountFn = std::uint32_t(WINAPI*)(void*);
using ReleaseFn = void(WINAPI*)(void*);

#pragma pack(push, 1)
struct ShapeContexts {
    std::uint32_t counts[6];
    void* arrays[6];
    std::uint32_t apu[6];
};

struct Message {
    std::uint32_t kind;
    std::uint32_t dropped;
    std::uint32_t usec;
    std::uint8_t data[16];
};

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
    std::uint32_t init_length;
    const void* init;
    float start_pitch;
    std::uint32_t processing_length;
    void* processing;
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

struct StreamDesc {
    std::uint32_t kind;
    std::uint32_t options;
    std::uint32_t frames;
    std::uint32_t channels;
    std::uint32_t ir_floats;
    const float* ir;
};
#pragma pack(pop)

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

struct DspStatus {
    std::uint32_t submitted;
    std::uint32_t completed;
    std::uint32_t reserved;
    HRESULT result;
};

struct DspCommand {
    float gains[2];
    const float* input;
    float* output;
    std::uint64_t reserved;
};

template <typename Method>
Method method(void* object, int index)
{
    const auto table = *static_cast<void* const* const*>(object);
    return reinterpret_cast<Method>(table[index]);
}

// Espera a que el hilo del hardware de audio haga lo que se le pide, con un tope.
template <typename Condition>
bool wait_for(Condition condition)
{
    for (int i = 0; i < 2000; ++i) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return condition();
}

void test_heap()
{
    std::puts("-- memoria de audio");
    audio_reset();
    const auto create = find<CreateHeapFn>("ApuCreateHeap");
    const auto allocate = find<AllocFn>("ApuAlloc");
    const auto release = find<FreeFn>("ApuFree");
    const auto map_apu = find<MapApuFn>("ApuMapApuAddress");
    const auto map_virtual = find<MapVirtualFn>("ApuMapVirtualAddress");
    const auto valid = find<ValidFn>("ApuIsVirtualAddressValid");
    LT_CHECK(create && allocate && release && map_apu && map_virtual && valid);

    LT_CHECK_EQ(create(0, 0), E_INVALIDARG);
    LT_CHECK_EQ(create(1 << 20, 1 << 20), S_OK);
    LT_CHECK(create(1 << 20, 1 << 20) != S_OK); // una sola vez

    void* first = nullptr;
    std::uint32_t first_apu = 0;
    LT_CHECK_EQ(allocate(&first, &first_apu, 1000, 256, 0), S_OK);
    LT_CHECK(first != nullptr);
    LT_CHECK(first_apu != 0);
    LT_CHECK_EQ(first_apu % 256, 0u);
    // A ceros, y cada byte del bloque tiene su dirección.
    bool zero = true;
    for (int i = 0; i < 1000; ++i) {
        zero = zero && static_cast<std::uint8_t*>(first)[i] == 0;
    }
    LT_CHECK(zero);
    LT_CHECK_EQ(map_virtual(static_cast<std::uint8_t*>(first) + 999), first_apu + 999);
    LT_CHECK_EQ(map_virtual(static_cast<std::uint8_t*>(first) + 1000), 0u);
    LT_CHECK(map_apu(first_apu + 10) == static_cast<std::uint8_t*>(first) + 10);
    LT_CHECK(map_apu(first_apu + 1000) == nullptr);
    LT_CHECK(valid(first, 256));
    LT_CHECK(!valid(static_cast<std::uint8_t*>(first) + 4, 256));
    int outside = 0;
    LT_CHECK(!valid(&outside, 0));

    LT_CHECK_EQ(allocate(&first, nullptr, 16, 3, 0), E_INVALIDARG);
    LT_CHECK_EQ(allocate(&first, nullptr, 0, 16, 0), E_INVALIDARG);

    // Una dirección liberada se vuelve a dar.
    void* second = nullptr;
    std::uint32_t second_apu = 0;
    LT_CHECK_EQ(allocate(&second, &second_apu, 64, 64, 0), S_OK);
    LT_CHECK(second_apu >= first_apu + 1000);
    release(first);
    LT_CHECK(map_apu(first_apu) == nullptr);
    void* third = nullptr;
    std::uint32_t third_apu = 0;
    LT_CHECK_EQ(allocate(&third, &third_apu, 512, 256, 0), S_OK);
    LT_CHECK_EQ(third_apu, first_apu);
    release(second);
    release(third);
}

// Un paquete XMA con dos tramas de 100 bits que empiezan nada más pasar la cabecera.
void write_bits(std::uint8_t* data, std::size_t at, std::uint32_t value, int count)
{
    for (int i = count - 1; i >= 0; --i, ++at) {
        if ((value >> i) & 1u) {
            data[at / 8] |= static_cast<std::uint8_t>(0x80u >> (at % 8));
        }
    }
}

void test_coprocessor_and_xma()
{
    std::puts("-- coprocesador y voces XMA");
    audio_reset();
    const auto allocate = find<AllocFn>("ApuAlloc");
    const auto map_apu = find<MapApuFn>("ApuMapApuAddress");
    const auto create = find<CreateAcpFn>("AcpHalCreate");
    const auto contexts_allocate = find<ContextsFn>("AcpHalAllocateShapeContexts");
    const auto contexts_release = find<ReleaseContextsFn>("AcpHalReleaseShapeContexts");
    LT_CHECK(allocate && map_apu && create && contexts_allocate && contexts_release);

    ShapeContexts shape{};
    shape.counts[0] = 4;
    shape.counts[4] = 8;
    LT_CHECK_EQ(contexts_allocate(&shape), S_OK);
    LT_CHECK(shape.arrays[0] != nullptr && shape.arrays[4] != nullptr);
    LT_CHECK(shape.arrays[1] == nullptr);
    LT_CHECK(map_apu(shape.apu[4]) == shape.arrays[4]);
    LT_CHECK(contexts_allocate(&shape) != S_OK);

    void* acp = nullptr;
    LT_CHECK_EQ(create(&acp), S_OK);
    const auto connect = method<ConnectFn>(acp, 0);
    const auto submit = method<SubmitFn>(acp, 2);
    const auto pop = method<PopFn>(acp, 3);
    const auto count = method<CountFn>(acp, 4);
    const auto release = method<ReleaseFn>(acp, 5);
    LT_CHECK_EQ(connect(acp, 0, 8), E_INVALIDARG);
    LT_CHECK_EQ(connect(acp, 16, 8), S_OK);

    // Sin registrarse no llega ningún mensaje; registrada la confirmación, sí.
    void* notify = nullptr;
    std::uint32_t notify_apu = 0;
    LT_CHECK_EQ(allocate(&notify, &notify_apu, 4, 4, 0), S_OK);
    LT_CHECK_EQ(submit(acp, 9, 1, 0, nullptr, notify_apu), S_OK);
    LT_CHECK_EQ(count(acp), 0u);
    LT_CHECK_EQ(*static_cast<volatile std::uint32_t*>(notify), 1u);
    const std::uint32_t mask = 0x10 | 0x02;
    LT_CHECK_EQ(submit(acp, 2, 0, 0, &mask, 0), S_OK);
    LT_CHECK_EQ(submit(acp, 9, 0x1234, 0, nullptr, 0), S_OK);
    LT_CHECK_EQ(count(acp), 1u);
    Message message{};
    LT_CHECK(pop(acp, &message));
    LT_CHECK_EQ(message.kind, 0x10u);
    std::uint64_t id = 0;
    std::memcpy(&id, message.data + 4, 8);
    LT_CHECK_EQ(id, 0x1234ull);
    LT_CHECK(!pop(acp, &message));
    const std::uint32_t flowgraph[2] = {0, 77};
    LT_CHECK_EQ(submit(acp, 1, 0, 0, flowgraph, 0), S_OK);
    LT_CHECK(pop(acp, &message));
    LT_CHECK_EQ(message.kind, 0x02u);
    std::uint32_t completed_graph = 0;
    std::memcpy(&completed_graph, message.data, 4);
    LT_CHECK_EQ(completed_graph, 77u);

    // Una voz mono con una entrada de un paquete (dos tramas: 1.024 muestras, 8 bloques)
    // y un anillo de 4 bloques.
    void* input = nullptr;
    std::uint32_t input_apu = 0;
    LT_CHECK_EQ(allocate(&input, &input_apu, 2048, 2048, 0), S_OK);
    auto* packet = static_cast<std::uint8_t*>(input);
    write_bits(packet, 0, 2, 6);        // dos tramas empiezan en este paquete
    write_bits(packet, 32, 100, 15);    // primera trama, 100 bits
    write_bits(packet, 132, 100, 15);   // segunda trama
    void* output = nullptr;
    std::uint32_t output_apu = 0;
    LT_CHECK_EQ(allocate(&output, &output_apu, 4 * 256, 256, 0), S_OK);
    std::memset(output, 0x55, 4 * 256);

    const std::uint32_t index = 3;
    auto* words = static_cast<volatile std::uint32_t*>(shape.arrays[4]) + index * 16;
    words[0] = 1u | (1u << 20) | (4u << 22);
    words[1] = 1u << 31;
    words[5] = input_apu;
    words[7] = output_apu;
    const auto writable = [&] { return (words[1] >> 31) != 0; };
    const auto write_block = [&] { return words[0] >> 27; };

    LT_CHECK_EQ(submit(acp, 5, 0, 0, &index, 0), S_OK);
    LT_CHECK(wait_for([&] { return !writable(); }));
    LT_CHECK_EQ(write_block(), 0u); // 4 bloques: dio la vuelta y está lleno
    LT_CHECK_EQ(words[2] & 0x3ffffffu, 132u); // la lectura está en la segunda trama
    LT_CHECK_EQ(static_cast<std::uint8_t*>(output)[0], 0);
    LT_CHECK_EQ(static_cast<std::uint8_t*>(output)[4 * 256 - 1], 0);

    // El juego lee los 4: la segunda trama llena otra vez el anillo y agota la entrada.
    const std::uint32_t advance[2] = {index, 4};
    LT_CHECK_EQ(submit(acp, 18, 0, 0, advance, 0), S_OK);
    LT_CHECK(wait_for([&] { return !writable(); }));
    LT_CHECK_EQ((words[0] >> 20) & 1u, 0u);
    LT_CHECK_EQ(words[9] & 31u, 0u);

    // Y otra vez: ya no hay entrada, el estado lo dice.
    LT_CHECK_EQ(submit(acp, 18, 0, 0, advance, 0), S_OK);
    LT_CHECK(wait_for([&] { return ((words[2] >> 26) & 31u) == 4u; }));
    LT_CHECK_EQ(words[2] >> 31, 1u);

    const std::uint32_t disable = index;
    LT_CHECK_EQ(submit(acp, 7, 0, 0, &disable, 0), S_OK);
    release(acp);
    LT_CHECK_EQ(contexts_release(), S_OK);
    LT_CHECK(contexts_release() != S_OK);
}

void test_opus()
{
    std::puts("-- descodificador Opus");
    using XConnectFn = HRESULT(WINAPI*)(const ConnectInput*, ConnectOutput*, void**);
    using XDisconnectFn = HRESULT(WINAPI*)(void*);
    using XEnqueueFn = HRESULT(WINAPI*)(void*, const void*, std::uint32_t*);
    using XDequeueFn = HRESULT(WINAPI*)(void*, ApuResult*);
    using XCountFn = std::uint32_t(WINAPI*)(void*, std::uint32_t*);
    const auto connect = find<XConnectFn>("XApuConnect");
    const auto disconnect = find<XDisconnectFn>("XApuDisconnect");
    const auto enqueue = find<XEnqueueFn>("XApuEnqueueCommand");
    const auto dequeue = find<XDequeueFn>("XApuDequeueResult");
    const auto results = find<XCountFn>("XApuGetResultCount");
    LT_CHECK(connect && disconnect && enqueue && dequeue && results);

    ConnectInput input{1, 256, 2, 1 << 20, 0, 1};
    ConnectOutput output{};
    void* handle = nullptr;
    LT_CHECK_EQ(connect(&input, &output, &handle), S_OK);
    LT_CHECK(output.memory != nullptr);
    ConnectInput other = input;
    other.process = 2;
    void* refused = nullptr;
    LT_CHECK_EQ(connect(&other, &output, &refused), E_NOTIMPL);

    ActivateCommand activate{};
    activate.id = CommandId{1, 3, 7, 0, 0x1234};
    activate.channels = 2;
    std::uint32_t total = 0;
    LT_CHECK_EQ(enqueue(handle, &activate, &total), S_OK);
    LT_CHECK_EQ(total, 1u);

    // Un paquete CELT de 20 ms (configuración 31, una trama): 960 muestras por canal.
    auto* base = static_cast<std::uint8_t*>(output.memory);
    base[0] = 31u << 3;
    base[1] = 0xAB;
    std::memset(base + 4096, 0x55, 960 * 8);
    ProcessCommand process{};
    process.id = CommandId{3, 3, 8, 0, 0x1234};
    process.target_pitch = 1.0f;
    process.frame_count = 960;
    process.input_length = 2;
    process.input = base;
    process.output_length = 960 * 8;
    process.output = base + 4096;
    LT_CHECK_EQ(enqueue(handle, &process, &total), S_OK);
    LT_CHECK_EQ(total, 2u);
    LT_CHECK(enqueue(handle, &process, &total) != S_OK); // dos por flujo: cola llena
    LT_CHECK_EQ(results(handle, nullptr), 2u);

    ApuResult result{};
    LT_CHECK_EQ(dequeue(handle, &result), S_OK);
    LT_CHECK_EQ(result.id.kind, 1u);
    LT_CHECK_EQ(result.error, S_OK);
    LT_CHECK_EQ(result.id.context, 0x1234ull);
    LT_CHECK_EQ(dequeue(handle, &result), S_OK);
    LT_CHECK_EQ(result.id.kind, 3u);
    LT_CHECK_EQ(result.error, S_OK);
    LT_CHECK_EQ(result.frames, 960u);
    LT_CHECK_EQ(result.output_length, 960u * 8);
    LT_CHECK_EQ(base[4096], 0);
    LT_CHECK_EQ(base[4096 + 960 * 8 - 1], 0);
    LT_CHECK(dequeue(handle, &result) != S_OK); // nada pendiente
    std::uint32_t dequeued = 0;
    LT_CHECK_EQ(results(handle, &dequeued), 0u);
    LT_CHECK_EQ(dequeued, 2u);

    // Procesar en un flujo sin activar falla en su resultado.
    process.id.stream = 4;
    LT_CHECK_EQ(enqueue(handle, &process, &total), S_OK);
    LT_CHECK_EQ(dequeue(handle, &result), S_OK);
    LT_CHECK(result.error != S_OK);
    LT_CHECK_EQ(disconnect(handle), S_OK);
}

void test_dsp()
{
    std::puts("-- DSP");
    using DConnectFn = HRESULT(WINAPI*)(void*, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, void**);
    using DDisconnectFn = HRESULT(WINAPI*)(void*);
    using DActivateFn = HRESULT(WINAPI*)(void*, const StreamDesc*, const DspStatus**, void**);
    using DDeactivateFn = HRESULT(WINAPI*)(void*);
    using DSubmitFn = HRESULT(WINAPI*)(void*, const DspCommand*, std::uint32_t*);
    const auto connect = find<DConnectFn>("XDspConnectWithMaximumStreamLimit");
    const auto disconnect = find<DDisconnectFn>("XDspDisconnect");
    const auto activate = find<DActivateFn>("XDspActivate");
    const auto deactivate = find<DDeactivateFn>("XDspDeactivate");
    const auto submit = find<DSubmitFn>("XDspSubmitCommand");
    LT_CHECK(connect && disconnect && activate && deactivate && submit);

    std::vector<std::uint8_t> base(1 << 20);
    void* dsp = nullptr;
    LT_CHECK_EQ(connect(base.data(), 1 << 20, 24, 128, 1, &dsp), S_OK);
    std::vector<float> ir(2048);
    StreamDesc desc{1, 2, 1024, 2, 2048, ir.data()};
    const DspStatus* status = nullptr;
    void* stream = nullptr;
    LT_CHECK_EQ(activate(dsp, &desc, &status, &stream), S_OK);
    std::vector<float> in(2048, 0.5f);
    std::vector<float> out(2048, 1.0f);
    const DspCommand command{{1.0f, 1.0f}, in.data(), out.data(), 0};
    std::uint32_t ticket = 0;
    LT_CHECK_EQ(submit(stream, &command, &ticket), S_OK);
    LT_CHECK_EQ(status->completed, ticket);
    LT_CHECK_EQ(status->result, S_OK);
    bool silent = true;
    for (float sample : out) {
        silent = silent && sample == 0.0f;
    }
    LT_CHECK(silent);
    LT_CHECK_EQ(deactivate(stream), S_OK);

    StreamDesc mono = desc;
    mono.channels = 1; // las opciones estéreo piden dos canales
    LT_CHECK_EQ(activate(dsp, &mono, &status, &stream), E_INVALIDARG);
    StreamDesc transform{2, 0, 1024, 1, 0, nullptr};
    LT_CHECK_EQ(activate(dsp, &transform, &status, &stream), S_OK);
    LT_CHECK_EQ(deactivate(stream), S_OK);
    LT_CHECK_EQ(disconnect(dsp), S_OK);
}

} // namespace

int main()
{
    test_heap();
    test_coprocessor_and_xma();
    test_opus();
    test_dsp();
    for (const std::string& line : audio_notes()) {
        std::printf("  %s\n", line.c_str());
    }
    return lt_test::finish("lt_console_audio");
}
