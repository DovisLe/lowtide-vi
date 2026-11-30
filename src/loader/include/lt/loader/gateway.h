#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "lt/hook/code_zone.h"
#include "lt/loader/import_policy.h"
#include "lt/loader/zone_unwind.h"

namespace lt::loader {

enum class GateMode : std::uint8_t {
    forward, // va derecha a su destino: un salto de más y nada más
    count,   // cuenta cada llamada y sigue a su destino
    deny,    // no tiene destino: la llamada se anota y se trata según la tabla
};

struct DeniedCaller {
    std::uint64_t address = 0; // dirección de retorno: la instrucción siguiente a la llamada
    std::uint64_t calls = 0;
};

// La pasarela de una importación. Su dirección es lo que se escribe en la casilla del
// juego y no cambia nunca: lo que cambia es adónde lleva, con una escritura de 8 bytes
// que se puede hacer con hilos dentro.
class Gate {
public:
    const std::string& library() const { return library_; }
    const std::string& symbol() const { return symbol_; }
    ImportClass import_class() const { return class_; }
    std::uint32_t index() const { return index_; }

    void* address() const { return relay_; }

    void* target() const { return target_slot_->load(std::memory_order_acquire); }
    // Cambia el destino. Con nullptr la pasarela pasa a denegar.
    void set_target(void* target);

    GateMode mode() const { return mode_; }
    // forward y count necesitan destino; sin él la pasarela se queda en deny.
    void set_mode(GateMode mode);

    // Llamadas contadas: las hechas en modo count y las denegadas.
    std::uint64_t calls() const { return calls_->load(std::memory_order_relaxed); }
    std::vector<DeniedCaller> denied_callers() const; // de más a menos llamadas

private:
    friend class GatewayTable;
    Gate() = default;
    void apply();

    std::string library_;
    std::string symbol_;
    ImportClass class_ = ImportClass::denied;
    std::uint32_t index_ = 0;
    GateMode mode_ = GateMode::deny;

    std::uint8_t* relay_ = nullptr;
    std::uint8_t* count_thunk_ = nullptr;
    std::uint8_t* deny_thunk_ = nullptr;
    std::atomic<void*>* switch_slot_ = nullptr;
    std::atomic<void*>* target_slot_ = nullptr;
    std::atomic<std::uint64_t>* calls_ = nullptr;

    mutable std::mutex denied_mutex_;
    std::vector<DeniedCaller> denied_;
};

// Qué hacer cuando el juego llama a una importación denegada.
enum class DenyAction : std::uint8_t {
    stop,        // escribir cuál era y quién la llamó, y terminar el proceso
    return_zero, // anotarla, devolver cero y seguir
};

// Todas las pasarelas de un proceso.
class GatewayTable {
public:
    using DeniedHandler = void (*)(const Gate& gate, std::uint64_t caller, void* context);

    // `zone` y `unwind` deben vivir más que la tabla.
    static std::unique_ptr<GatewayTable> create(hook::CodeZone& zone, ZoneUnwind& unwind, std::string& error);

    // Crea una pasarela. Con `target` nulo nace denegando. nullptr si la zona se llena.
    Gate* add(std::string library, std::string symbol, ImportClass cls, void* target);

    const std::vector<std::unique_ptr<Gate>>& gates() const { return gates_; }
    Gate* find(std::string_view library, std::string_view symbol) const;

    void set_deny_action(DenyAction action) { deny_action_.store(action, std::memory_order_release); }
    // Se llama en cada llamada denegada, antes de aplicar la acción.
    void set_denied_handler(DeniedHandler handler, void* context);

    static constexpr std::size_t code_bytes_per_gate = 32;
    static constexpr std::size_t data_bytes_per_gate = 24;

private:
    GatewayTable() = default;
    static std::uint64_t on_denied(std::uint32_t index, std::uint64_t caller, GatewayTable* table);

    hook::CodeZone* zone_ = nullptr;
    std::uint8_t* deny_common_ = nullptr;
    std::vector<std::unique_ptr<Gate>> gates_;
    std::atomic<DenyAction> deny_action_{DenyAction::stop};
    DeniedHandler denied_handler_ = nullptr;
    void* denied_context_ = nullptr;
};

} // namespace lt::loader
