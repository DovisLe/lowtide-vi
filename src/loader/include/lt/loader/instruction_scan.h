#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace lt::loader {

// Juegos de instrucciones que el procesador de la consola tiene y el de un PC puede no
// tener. El código del juego los usa sin preguntar, porque en la consola siempre están.
enum class CpuFeature : std::uint8_t {
    clwb,
    clzero,
    monitorx, // monitorx y mwaitx
    sse4a,
    sha,
    rdpru,
    mcommit,
    rdpid,
    count
};

const char* feature_name(CpuFeature feature);

struct HostFeatures {
    std::array<bool, static_cast<std::size_t>(CpuFeature::count)> present{};

    bool has(CpuFeature feature) const { return present[static_cast<std::size_t>(feature)]; }

    static HostFeatures detect(); // lo que dice el procesador de este PC
    static HostFeatures none();   // como si no tuviera ninguno: para pruebas
};

enum class ConsoleOp : std::uint8_t { clwb, clzero, monitorx, mwaitx, other };

const char* op_name(ConsoleOp op);

struct ConsoleInstruction {
    std::uint32_t rva = 0;
    std::uint8_t length = 0;
    CpuFeature feature = CpuFeature::count;
    ConsoleOp op = ConsoleOp::other;
    // Inicio de la función de la tabla que la contiene; 0 si cae entre funciones.
    std::uint32_t function_rva = 0;
    // Tramo de código al que pertenece: la función entera, o el trozo entre funciones
    // que va de un relleno al siguiente. Los saltos hacia ella solo se buscan ahí.
    std::uint32_t extent_rva = 0;
    std::uint32_t extent_size = 0;
    // Cierto si el tramo que la contiene se decodifica de principio a fin sin tropezar.
    // Solo esas se reescriben: un tropiezo indica datos mezclados con el código, y ahí
    // unos bytes pueden parecer una instrucción sin serlo.
    bool trusted = false;
};

struct CodeRange {
    std::uint32_t rva = 0;
    std::span<const std::uint8_t> bytes;
};

struct FunctionRange {
    std::uint32_t rva = 0;
    std::uint32_t size = 0;
};

struct ScanStats {
    std::size_t functions = 0;
    std::size_t functions_unclean = 0; // con algún byte que no se decodifica
    std::uint64_t function_bytes = 0;
    std::uint64_t gap_bytes = 0; // código fuera de la tabla de funciones (funciones hoja)
    std::uint64_t instructions = 0;
    double seconds = 0.0;
};

// Recorre todo el código y devuelve, ordenadas por dirección, las instrucciones de los
// juegos de la lista. `functions` debe estar ordenado por rva.
void scan_console_instructions(std::span<const CodeRange> code, std::span<const FunctionRange> functions,
    std::vector<ConsoleInstruction>& found, ScanStats& stats);

} // namespace lt::loader
