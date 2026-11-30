#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "layout.h"

// El relleno de tablas de recursos.
//
// El motor compone cada tabla copiando un descriptor por recurso desde el objeto que hay
// enlazado en cada ranura de su contexto. La descripción de la tabla trae tres grupos de
// recursos; cada recurso es una palabra con su ranura, la forma del recurso (para elegir
// el descriptor vacío si la ranura no tiene nada) y su posición en la tabla. Los grupos
// primero y tercero pueden tener la ranura «pendiente»: el objeto se resuelve en ese
// momento con una función del motor.
namespace lt::port {

constexpr std::size_t descriptor_bytes = 32;

using ResolveRoutine = std::uint8_t* (*)(std::uint8_t* context, std::uint64_t slot, std::uint8_t* held);

struct FillGroup {
    std::uint64_t count = 0;   // en la descripción: byte con cuántos recursos
    std::uint64_t slots = 0;   // en el contexto: punteros a los objetos enlazados
    std::uint64_t pending = 0; // en el contexto: marcas de 16 bits (0 = el grupo no las usa)
    std::uint64_t view = 0;    // en el objeto: puntero a su descriptor
    std::uint64_t nulls = 1;   // cuántos descriptores vacíos hay (uno, o uno por forma)
    const std::uint8_t* null = nullptr; // punteros a los descriptores vacíos (en la imagen)
    ResolveRoutine resolve = nullptr;   // resuelve una ranura pendiente (en la imagen)
};

struct TableFill {
    std::uint64_t list_block = 0; // en el contexto: el bloque que recibe la función
    std::uint64_t entries = 0;    // en la descripción: la primera palabra de recurso
    std::uint64_t slot_mask = 0;
    std::uint64_t shape_shift = 0;
    std::uint64_t shape_mask = 0;
    std::uint64_t shape_flag = 0; // bit que elige el último descriptor vacío
    std::uint64_t position_shift = 0;
    std::uint64_t position_mask = 0;
    FillGroup groups[3];
};

// Los campos del fichero de formas. Las direcciones de la imagen (descriptores vacíos y
// funciones que resuelven) vuelven como desplazamientos en `null_at` y `resolve_at`; quien
// instala las convierte en punteros.
struct TableFillPlaces {
    std::uint64_t null_at[3] = {};
    std::uint64_t resolve_at[3] = {}; // 0 = el grupo no resuelve
};
bool read_table_fill(const Layout& layout, TableFill& fill, TableFillPlaces& places, std::string& error);

// Compone la tabla en `destination`. Con `resolve` hace lo que hace el motor con las
// ranuras pendientes; sin él no toca nada del juego y devuelve cuántas se encontró
// pendientes (cuyo descriptor no puede saber).
std::uint64_t compose(const TableFill& fill, std::uint8_t* block, const std::uint8_t* table,
    std::uint8_t* destination, bool resolve, std::uint64_t* entries_out);

struct FillCounts {
    std::atomic<std::uint64_t> calls{0};
    std::atomic<std::uint64_t> entries{0};
    std::atomic<std::uint64_t> same{0};
    std::atomic<std::uint64_t> different{0};
    std::atomic<std::uint64_t> still_pending{0};
    std::atomic<std::uint64_t> first_difference{~0ull}; // grupo << 32 | ranura
};

// Compara, recurso a recurso, lo que dejó el motor en `destination` con lo que compone
// nuestra versión, sin tocar nada.
void compare_fill(const TableFill& fill, std::uint8_t* block, const std::uint8_t* table,
    const std::uint8_t* destination, FillCounts& counts);

} // namespace lt::port
