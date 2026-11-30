#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "lt/titledb/hash.h"
#include "lt/titledb/pe.h"

namespace lt::titledb {

// Los tres primeros bits coinciden con los de la información de desenrollado.
enum FunctionFlags : std::uint32_t {
    fn_exception_handler = 1u << 0,
    fn_termination_handler = 1u << 1,
    fn_fragment = 1u << 2, // trozo de otra función; `parent` dice de cuál

    fn_not_executable = 1u << 8, // no cae entera en los bytes de una sección ejecutable
    fn_overlaps = 1u << 9,       // empieza dentro de una fila anterior
    fn_zero_size = 1u << 10,
    fn_bad_range = 1u << 11,      // final antes del principio o fuera de la imagen
    fn_bad_unwind = 1u << 12,     // información de desenrollado ilegible
    fn_orphan_fragment = 1u << 13 // el padre no tiene fila propia
};

struct FunctionRow {
    std::uint32_t rva = 0;
    std::uint32_t size = 0;
    std::uint32_t flags = 0;
    // Inicio de la función a la que pertenece; igual a `rva` salvo en los fragmentos.
    std::uint32_t parent = 0;
    // Todo ceros si la fila no tiene bytes que resumir (ver fn_not_executable).
    Fingerprint fingerprint{};

    bool is_fragment() const { return (flags & fn_fragment) != 0; }
    std::uint32_t end() const { return rva + size; }

    friend bool operator==(const FunctionRow&, const FunctionRow&) = default;
};

struct FunctionTableStats {
    std::uint32_t directory_entries = 0;
    std::uint32_t rows = 0;
    std::uint32_t fragments = 0;
    std::uint64_t total_bytes = 0;

    std::uint32_t empty_entries = 0; // relleno a cero al final de la tabla; no es anomalía

    std::uint32_t unsorted_entries = 0;
    std::uint32_t duplicate_entries = 0;
    std::uint32_t zero_size = 0;
    std::uint32_t bad_range = 0;
    std::uint32_t not_executable = 0;
    std::uint32_t overlapping = 0;
    std::uint32_t bad_unwind = 0;
    std::uint32_t orphan_fragments = 0;

    std::uint32_t anomalies() const
    {
        return unsorted_entries + duplicate_entries + zero_size + bad_range + not_executable + overlapping
            + bad_unwind + orphan_fragments;
    }
};

// Una fila por entrada del directorio de excepciones, ordenadas por rva y sin huella
// todavía. Las rarezas se cuentan en `stats` en lugar de abortar: un ejecutable real
// puede traer alguna y el resto de la tabla sigue siendo útil.
void build_function_table(const PeImage& image, std::vector<FunctionRow>& rows, FunctionTableStats& stats);

} // namespace lt::titledb
