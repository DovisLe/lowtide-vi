#pragma once

#include <cstddef>
#include <cstdint>

namespace lt::hook {

// Lo que un gancho necesita saber de una instrucción: cuánto mide, si corta o desvía el
// flujo y qué bytes suyos dependen de dónde esté colocada.
struct Instruction {
    enum class Flow : std::uint8_t {
        none,
        ret,
        jump,      // salto incondicional
        cond_jump, // salto condicional
        call,
        trap,      // int3 y demás interrupciones: aquí no sigue el código
    };

    std::uint8_t length = 0;
    Flow flow = Flow::none;
    bool indirect = false; // salto o llamada por registro o memoria: destino desconocido

    // Operando inmediato relativo (saltos y llamadas directos).
    bool has_relative_immediate = false;
    std::uint8_t immediate_offset = 0;
    std::uint8_t immediate_size = 0; // en bytes: 1 o 4
    std::int64_t immediate_value = 0;

    // Operando de memoria relativo a rip: siempre un desplazamiento de 4 bytes.
    bool has_rip_displacement = false;
    std::uint8_t displacement_offset = 0;
    std::int32_t displacement_value = 0;

    // Llamadas indirectas: dónde está el byte que distingue llamar de saltar, y si el
    // operando depende de rsp (apilar algo antes de evaluarlo lo cambiaría).
    std::uint8_t modrm_offset = 0;
    bool uses_stack_pointer = false;

    // Salto relativo que solo existe en forma corta (loop, jrcxz) u otra forma que no se
    // sabe recolocar.
    bool unsupported_relative = false;

    bool is_relative() const { return has_relative_immediate || has_rip_displacement; }

    // Destino del salto o la llamada directos, si la instrucción está en `address`.
    std::uint64_t branch_target(std::uint64_t address) const
    {
        return address + length + static_cast<std::uint64_t>(immediate_value);
    }
    // Dirección a la que apunta el operando relativo a rip.
    std::uint64_t rip_target(std::uint64_t address) const
    {
        return address + length + static_cast<std::uint64_t>(static_cast<std::int64_t>(displacement_value));
    }
};

// Lee una instrucción de x86-64. Nunca mira más allá de `available` bytes. Devuelve
// false si los bytes no forman una instrucción válida.
bool decode(const std::uint8_t* code, std::size_t available, Instruction& out);

inline constexpr std::size_t max_instruction_length = 15;

} // namespace lt::hook
