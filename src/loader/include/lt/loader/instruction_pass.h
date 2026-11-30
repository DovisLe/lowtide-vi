#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "lt/hook/code_zone.h"
#include "lt/hook/hook_manager.h"
#include "lt/loader/instruction_scan.h"
#include "lt/loader/zone_unwind.h"

namespace lt::loader {

enum class RewriteAction : std::uint8_t {
    native,  // el procesador de este PC la tiene: no se toca
    nop,     // sustituida en el sitio por instrucciones que no hacen nada
    detour,  // sustituida por un salto a código propio que hace lo mismo
    left,    // no se ha podido reescribir; ver `reason`
};

struct RewriteOutcome {
    ConsoleInstruction instruction;
    RewriteAction action = RewriteAction::left;
    std::uint8_t patched_bytes = 0; // bytes del juego que cambian a partir de instruction.rva
    std::string reason;
};

// Bytes originales de un trozo reescrito. Quien calcule huellas del código del juego
// después del pase los necesita para comparar con la base de funciones.
using RewrittenBytes = hook::ModifiedBytes;

struct PassReport {
    std::vector<RewriteOutcome> outcomes;
    std::vector<RewrittenBytes> rewritten; // ordenados por rva
    std::size_t native = 0;
    std::size_t nops = 0;
    std::size_t detours = 0;
    std::size_t left = 0;
};

// Pase estático de instrucciones: antes de ejecutar nada, sustituye las instrucciones de
// consola que el procesador de este PC no tiene.
//
//   - clwb, monitorx y mwaitx son avisos al procesador y no cambian ningún resultado:
//     se anulan en el sitio.
//   - clzero e insertq sí hacen algo. Se sustituyen por un salto a un trozo de código de
//     la zona que hace lo mismo sin tocar nada más (ni registros ni indicadores), ejecuta
//     las instrucciones que el salto ha pisado y vuelve.
//
// Solo se reescriben las instrucciones de tramos limpios. Lo que no se pueda reescribir
// queda listado: si el juego llega a ejecutarlo, falla ahí.
//
// `base` es la imagen cargada; el pase escribe en su código. Nada del juego puede estar
// ejecutándose.
bool apply_instruction_pass(std::uint8_t* base, std::uint32_t image_size, std::span<const ConsoleInstruction> found,
    const HostFeatures& host, hook::CodeZone& zone, ZoneUnwind& unwind, PassReport& report, std::string& error);

} // namespace lt::loader
