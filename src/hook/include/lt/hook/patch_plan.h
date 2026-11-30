#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace lt::hook {

// Un gancho sobrescribe el inicio de la función con un salto de 5 bytes. Las
// instrucciones que ocupaban esos bytes se mueven a un trampolín, que acaba saltando de
// vuelta a la primera instrucción que no se movió.
inline constexpr std::size_t patch_size = 5;

enum class PatchReject : std::uint8_t {
    none,
    too_short,            // la función acaba antes de dejar sitio para el salto
    undecodable,          // sus primeros bytes no son instrucciones válidas
    incoming_branch,      // otro punto de la función salta a los bytes que se moverían
    unsupported_relative, // instrucción relativa que no se sabe recolocar
    out_of_range,         // el trampolín queda demasiado lejos de lo que la instrucción nombra
    early_call,           // una llamada entre los bytes movidos que no es la última instrucción
    loops_to_start,       // una instrucción de la función salta a su propio inicio
};

const char* reject_text(PatchReject reject);

struct MovedInstruction {
    enum class Kind : std::uint8_t {
        copy,        // se copia tal cual
        rip_operand, // operando relativo a rip: se recalcula el desplazamiento
        rel32,       // salto o llamada con desplazamiento de 4 bytes: se recalcula
        // Salto incondicional directo, corto o largo: sale siempre en la forma larga y
        // con un prefijo delante (ver el salto de vuelta en emit_trampoline).
        widen_jump,
        widen_cond,  // salto condicional corto: pasa a la forma de 4 bytes
        // Llamadas. No se copian como llamadas: desde el trampolín dejarían en la pila
        // una dirección de retorno del trampolín, y Windows ya no sabría que la llamada
        // pertenece a la función (a su try, a sus destructores). Se convierten en
        // "apila la dirección de retorno original y salta": quien es llamado vuelve
        // directamente al cuerpo de la función.
        call_direct,
        call_indirect,
    };

    Kind kind = Kind::copy;
    std::uint8_t source_offset = 0;
    std::uint8_t length = 0;      // en la función
    std::uint8_t new_length = 0;  // en el trampolín
    std::uint8_t field_offset = 0; // dónde está, en la instrucción original, el campo relativo
    std::uint8_t modrm_offset = 0; // llamadas indirectas: el byte que pasa de "llamar" a "saltar"
    bool rip_relative = false;     // llamadas indirectas por una casilla relativa a rip
    std::uint64_t target = 0;     // dirección absoluta a la que se refiere
};

struct PatchPlan {
    std::size_t moved_bytes = 0; // bytes de la función que pasan al trampolín (>= 5)
    std::vector<MovedInstruction> moved;
    // La última instrucción movida no deja seguir (ret o salto incondicional): el
    // trampolín no necesita saltar de vuelta.
    bool ends_flow = false;
    // La última instrucción movida es una llamada. El trampolín acaba en ella y necesita
    // una casilla de datos con la dirección a la que debe volver quien es llamado: la
    // primera instrucción no movida.
    bool call_returns_to_function = false;
    // Primer byte de la función cuya instrucción cambia de tamaño al moverse, o
    // moved_bytes si ninguna cambia. Hasta ahí el trampolín es una copia byte a byte.
    std::size_t first_resized_offset = 0;
    std::size_t trampoline_bytes = 0; // con el salto de vuelta incluido
    // El cuerpo se leyó entero buscando saltos entrantes. Si es false la lectura se
    // paró antes (datos entre el código, o tope de tamaño) y la búsqueda es parcial.
    bool body_scanned = false;
    std::size_t body_bytes = 0; // extensión de la función según la lectura
};

// Decide qué instrucciones hay que mover para enganchar la función que empieza en
// `function`. `known_size` es su tamaño si se conoce (de la base de funciones) o 0; en
// ese caso la extensión se deduce leyendo instrucciones hasta donde acaba el flujo.
// `readable` es cuántos bytes se pueden leer con seguridad desde `function`.
bool plan_patch(const std::uint8_t* function, std::size_t known_size, std::size_t readable, PatchPlan& plan,
    PatchReject& reject, std::string& detail);

// Escribe el trampolín en `out`, que estará en `address` (puede no ser `out`: se puede
// componer en un búfer y copiar después). `return_slot` es la dirección de la casilla de
// 8 bytes que contiene la dirección de retorno, solo si el plan la pide. Devuelve false
// si algún destino no se alcanza.
bool emit_trampoline(const std::uint8_t* function, std::uint64_t function_address, const PatchPlan& plan,
    std::uint8_t* out, std::uint64_t address, std::uint64_t return_slot, std::string& detail);

} // namespace lt::hook
