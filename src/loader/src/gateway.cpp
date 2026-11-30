#include "lt/loader/gateway.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <new>

#include <windows.h>

namespace lt::loader {

namespace {

constexpr std::size_t max_denied_callers = 16;

std::size_t put(std::uint8_t* out, std::size_t at, std::initializer_list<std::uint8_t> bytes)
{
    std::memcpy(out + at, bytes.begin(), bytes.size());
    return at + bytes.size();
}

// Desplazamiento de 32 bits desde el final del campo hasta `target`. Todo está en la
// misma zona, así que siempre alcanza.
std::size_t put_rel32(std::uint8_t* out, std::size_t at, const void* target)
{
    const auto delta = static_cast<std::int32_t>(static_cast<const std::uint8_t*>(target) - (out + at + 4));
    std::memcpy(out + at, &delta, sizeof(delta));
    return at + 4;
}

} // namespace

void Gate::set_target(void* target)
{
    target_slot_->store(target, std::memory_order_release);
    if (target == nullptr) {
        mode_ = GateMode::deny;
    } else if (mode_ == GateMode::deny) {
        mode_ = GateMode::forward;
    }
    apply();
}

void Gate::set_mode(GateMode mode)
{
    mode_ = target() == nullptr ? GateMode::deny : mode;
    apply();
}

void Gate::apply()
{
    void* next = deny_thunk_;
    if (mode_ == GateMode::forward) {
        next = target();
    } else if (mode_ == GateMode::count) {
        next = count_thunk_;
    }
    switch_slot_->store(next, std::memory_order_release);
}

std::vector<DeniedCaller> Gate::denied_callers() const
{
    std::vector<DeniedCaller> out;
    {
        const std::lock_guard<std::mutex> lock(denied_mutex_);
        out = denied_;
    }
    std::sort(out.begin(), out.end(), [](const DeniedCaller& a, const DeniedCaller& b) { return a.calls > b.calls; });
    return out;
}

std::unique_ptr<GatewayTable> GatewayTable::create(hook::CodeZone& zone, ZoneUnwind& unwind, std::string& error)
{
    std::unique_ptr<GatewayTable> table(new GatewayTable());
    table->zone_ = &zone;

    // Tramo común de las pasarelas que deniegan. Llega con el número de pasarela en eax
    // y la dirección de retorno al juego en lo alto de la pila.
    constexpr std::size_t common_size = 32;
    std::uint8_t* code = zone.allocate_code(common_size, 16);
    auto** handler = reinterpret_cast<void**>(zone.allocate_data(sizeof(void*)));
    auto** context = reinterpret_cast<void**>(zone.allocate_data(sizeof(void*)));
    if (code == nullptr || handler == nullptr || context == nullptr) {
        error = "la zona de código no tiene sitio para las pasarelas";
        return nullptr;
    }
    *handler = reinterpret_cast<void*>(&GatewayTable::on_denied);
    *context = table.get();
    std::size_t at = 0;
    at = put(code, at, {0x48, 0x83, 0xEC, 0x28}); // sub rsp, 28h
    const std::size_t framed = at;
    at = put(code, at, {0x89, 0xC1});                   // mov ecx, eax
    at = put(code, at, {0x48, 0x8B, 0x54, 0x24, 0x28}); // mov rdx, [rsp+28h]
    at = put(code, at, {0x4C, 0x8B, 0x05});             // mov r8, [rip+contexto]
    at = put_rel32(code, at, context);
    at = put(code, at, {0xFF, 0x15}); // call [rip+manejador]
    at = put_rel32(code, at, handler);
    at = put(code, at, {0x48, 0x83, 0xC4, 0x28}); // add rsp, 28h
    at = put(code, at, {0xC3});                   // ret
    // La descripción de pila vale desde que la pila ya está bajada. La primera
    // instrucción queda sin describir, y sin descripción Windows la trata como función
    // hoja, que es justo lo que es en ese punto.
    const std::uint8_t* info = unwind.store_info(unwind_info_for_alloc(0x28));
    if (info == nullptr) {
        error = "la zona de código no tiene sitio para las pasarelas";
        return nullptr;
    }
    unwind.add(code + framed, at - framed, info);
    table->deny_common_ = code;
    return table;
}

Gate* GatewayTable::add(std::string library, std::string symbol, ImportClass cls, void* target)
{
    std::uint8_t* code = zone_->allocate_code(code_bytes_per_gate, 16);
    std::uint8_t* data = zone_->allocate_data(data_bytes_per_gate, 8);
    if (code == nullptr || data == nullptr) {
        return nullptr;
    }
    std::unique_ptr<Gate> gate(new Gate());
    gate->library_ = std::move(library);
    gate->symbol_ = std::move(symbol);
    gate->class_ = cls;
    gate->index_ = static_cast<std::uint32_t>(gates_.size());
    gate->switch_slot_ = new (data) std::atomic<void*>(nullptr);
    gate->target_slot_ = new (data + 8) std::atomic<void*>(target);
    gate->calls_ = new (data + 16) std::atomic<std::uint64_t>(0);

    // Relevo: lo único que ve el juego.
    gate->relay_ = code;
    std::size_t at = 0;
    at = put(code, at, {0xFF, 0x25}); // jmp [rip+interruptor]
    at = put_rel32(code, at, gate->switch_slot_);
    // Contador.
    gate->count_thunk_ = code + at;
    at = put(code, at, {0xF0, 0x48, 0xFF, 0x05}); // lock inc qword [rip+llamadas]
    at = put_rel32(code, at, gate->calls_);
    at = put(code, at, {0xFF, 0x25}); // jmp [rip+destino]
    at = put_rel32(code, at, gate->target_slot_);
    // Denegación: deja el número de pasarela en eax y va al tramo común.
    gate->deny_thunk_ = code + at;
    at = put(code, at, {0xB8});
    std::memcpy(code + at, &gate->index_, 4);
    at += 4;
    at = put(code, at, {0xE9});
    at = put_rel32(code, at, deny_common_);

    gate->mode_ = target != nullptr ? GateMode::forward : GateMode::deny;
    gate->apply();
    gates_.push_back(std::move(gate));
    return gates_.back().get();
}

Gate* GatewayTable::find(std::string_view library, std::string_view symbol) const
{
    for (const auto& gate : gates_) {
        if (gate->symbol_ == symbol && gate->library_.size() == library.size() &&
            std::equal(library.begin(), library.end(), gate->library_.begin(), [](char a, char b) {
                const auto fold = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
                return fold(a) == fold(b);
            })) {
            return gate.get();
        }
    }
    return nullptr;
}

void GatewayTable::set_denied_handler(DeniedHandler handler, void* context)
{
    denied_handler_ = handler;
    denied_context_ = context;
}

std::uint64_t GatewayTable::on_denied(std::uint32_t index, std::uint64_t caller, GatewayTable* table)
{
    if (index >= table->gates_.size()) {
        return 0;
    }
    Gate& gate = *table->gates_[index];
    gate.calls_->fetch_add(1, std::memory_order_relaxed);
    {
        const std::lock_guard<std::mutex> lock(gate.denied_mutex_);
        const auto known = std::find_if(gate.denied_.begin(), gate.denied_.end(),
            [&](const DeniedCaller& entry) { return entry.address == caller; });
        if (known != gate.denied_.end()) {
            ++known->calls;
        } else if (gate.denied_.size() < max_denied_callers) {
            gate.denied_.push_back(DeniedCaller{caller, 1});
        }
    }
    if (table->denied_handler_ != nullptr) {
        table->denied_handler_(gate, caller, table->denied_context_);
    }
    if (table->deny_action_.load(std::memory_order_acquire) == DenyAction::stop) {
        std::fprintf(stderr, "lowtide: el juego ha llamado a una importación sin implementar: %s!%s (vuelve a %#llx)\n",
            gate.library_.c_str(), gate.symbol_.c_str(), static_cast<unsigned long long>(caller));
        std::fflush(stderr);
        TerminateProcess(GetCurrentProcess(), 3);
    }
    return 0;
}

} // namespace lt::loader
