#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

// Lo que llega a las listas de órdenes, apuntado por hilo, para quien quiera comparar.
//
// Los métodos de estado de la lista (operación de dibujo, firmas raíz, tablas, búferes
// por raíz, constantes, índices, vértices, destinos, visor, recorte, mezcla, plantilla y
// los de la consola) apuntan cada llamada con sus argumentos si el hilo que llama está
// apuntando. Fuera de eso solo se cuentan, como siempre.
//
// Cómo se apunta una llamada:
// - `slot` es la posición de la tabla de la lista por la que llegó;
// - los argumentos de valor van en `arguments`, en su orden, sin el objeto. Un número
//   de coma flotante va con sus bits. Un puntero a datos va como 0 o 1 (si lo había) y
//   los datos a los que apunta se copian, en el orden de los argumentos, a `bytes`. Un
//   puntero a objeto (operación de dibujo, firma raíz) va tal cual: es su identidad;
// - `depth` es cuántos `begin()` había abiertos en el hilo al apuntarla. Quien anida
//   comprobaciones se queda con las de su nivel.
namespace lt::graphics::capture {

constexpr std::size_t max_arguments = 4;

struct Call {
    std::uint32_t slot = 0;
    std::uint32_t depth = 0;
    std::uint64_t caller = 0; // dirección de vuelta de quien llamó (0 si no viene al caso)
    std::uint64_t arguments[max_arguments] = {};
    std::uint32_t first_byte = 0; // dónde empiezan sus datos en `Sequence::bytes`
    std::uint32_t byte_count = 0;
};

// Una serie de llamadas con sus datos.
struct Sequence {
    std::vector<Call> calls;
    std::vector<std::uint8_t> bytes;

    void add(std::uint32_t slot, std::uint32_t depth, std::uint64_t caller,
        std::initializer_list<std::uint64_t> arguments, const void* data = nullptr, std::size_t size = 0,
        const void* more = nullptr, std::size_t more_size = 0);
    void clear()
    {
        calls.clear();
        bytes.clear();
    }
    const std::uint8_t* data(const Call& call) const { return bytes.data() + call.first_byte; }
};

// Marcas que no son métodos de la lista: quien compara las usa para apuntar, en la misma
// serie, que se entró en una función del motor y con qué.
constexpr std::uint32_t note_base = 0x10000;

struct Mark {
    std::size_t first = 0; // primera llamada apuntada después de la marca
    std::uint32_t depth = 0;
};

// Empieza a apuntar en este hilo. Se puede anidar.
Mark begin();
// Cierra un `begin()`. Al cerrar el último se vacía lo apuntado.
void end();
// Si este hilo está apuntando.
bool active();
// Lo apuntado en este hilo hasta ahora (vacío si no está apuntando).
const Sequence& recorded();

// Apunta una llamada si este hilo está apuntando; si no, no hace nada.
void record(std::uint32_t slot, std::uint64_t caller, std::initializer_list<std::uint64_t> arguments,
    const void* data = nullptr, std::size_t size = 0, const void* more = nullptr, std::size_t more_size = 0);

// Las llamadas de `recorded()` desde `mark` que son del nivel de la marca, copiadas a `out`.
void take_level(const Mark& mark, Sequence& out);

} // namespace lt::graphics::capture
