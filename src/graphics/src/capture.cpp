// Lo que llega a las listas de órdenes, apuntado por hilo (ver capture.h).
#include "lt/graphics/capture.h"

#include <cstring>

namespace lt::graphics::capture {

namespace {

struct Thread {
    Sequence sequence;
    std::uint32_t depth = 0;
};

// Un registro por hilo, creado la primera vez que el hilo apunta. Un puntero y no un
// objeto con destructor: los hilos los crea el juego y viven lo que dura la partida.
thread_local Thread* t_thread = nullptr;

const Sequence& empty()
{
    static const Sequence none;
    return none;
}

} // namespace

void Sequence::add(std::uint32_t slot, std::uint32_t depth, std::uint64_t caller,
    std::initializer_list<std::uint64_t> arguments, const void* data, std::size_t size, const void* more,
    std::size_t more_size)
{
    Call call;
    call.slot = slot;
    call.depth = depth;
    call.caller = caller;
    std::size_t index = 0;
    for (const std::uint64_t argument : arguments) {
        if (index == max_arguments) {
            break;
        }
        call.arguments[index++] = argument;
    }
    call.first_byte = static_cast<std::uint32_t>(bytes.size());
    if (data != nullptr && size != 0) {
        const auto* from = static_cast<const std::uint8_t*>(data);
        bytes.insert(bytes.end(), from, from + size);
    }
    if (more != nullptr && more_size != 0) {
        const auto* from = static_cast<const std::uint8_t*>(more);
        bytes.insert(bytes.end(), from, from + more_size);
    }
    call.byte_count = static_cast<std::uint32_t>(bytes.size() - call.first_byte);
    calls.push_back(call);
}

Mark begin()
{
    if (t_thread == nullptr) {
        t_thread = new Thread;
    }
    Mark mark;
    mark.first = t_thread->sequence.calls.size();
    mark.depth = ++t_thread->depth;
    return mark;
}

void end()
{
    Thread* thread = t_thread;
    if (thread == nullptr || thread->depth == 0) {
        return;
    }
    if (--thread->depth == 0) {
        thread->sequence.clear();
    }
}

bool active()
{
    return t_thread != nullptr && t_thread->depth != 0;
}

const Sequence& recorded()
{
    return t_thread != nullptr ? t_thread->sequence : empty();
}

void record(std::uint32_t slot, std::uint64_t caller, std::initializer_list<std::uint64_t> arguments,
    const void* data, std::size_t size, const void* more, std::size_t more_size)
{
    Thread* thread = t_thread;
    if (thread == nullptr || thread->depth == 0) {
        return;
    }
    thread->sequence.add(slot, thread->depth, caller, arguments, data, size, more, more_size);
}

void take_level(const Mark& mark, Sequence& out)
{
    out.clear();
    const Sequence& from = recorded();
    for (std::size_t index = mark.first; index < from.calls.size(); ++index) {
        const Call& call = from.calls[index];
        if (call.depth != mark.depth) {
            continue;
        }
        Call copy = call;
        copy.first_byte = static_cast<std::uint32_t>(out.bytes.size());
        const std::uint8_t* data = from.data(call);
        out.bytes.insert(out.bytes.end(), data, data + call.byte_count);
        out.calls.push_back(copy);
    }
}

} // namespace lt::graphics::capture
