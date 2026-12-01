// La firma de raíz del juego, leída: qué es cada parámetro y, en las tablas, cuántos
// descriptores abarca. Hace falta para saber qué huecos de los montones del juego usa
// un dibujo: los que nombran sus tablas, ni uno más.
#pragma once

#include <cstdint>
#include <vector>

namespace lt::graphics::host {

enum class RootKind : std::uint32_t { table, constants, constants_view, shader_view, unordered_view };

struct TitleRootParameter {
    RootKind kind = RootKind::table;
    std::uint32_t dwords = 0;       // constantes: cuántas palabras
    std::uint32_t descriptors = 0;  // tabla: huecos que abarca desde su inicio
    bool samplers = false;          // tabla de muestreadores (no se mezclan con vistas)
    bool unbounded = false;         // algún tramo sin límite: `descriptors` cuenta solo los acotados
};

struct TitleRoot {
    std::vector<TitleRootParameter> parameters;
};

} // namespace lt::graphics::host
