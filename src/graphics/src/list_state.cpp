// Los métodos de estado de la lista, con sus argumentos.
//
// Además de contarse como el resto, apuntan cada llamada (ver lt/graphics/capture.h) si
// el hilo que llama está apuntando: es lo que usa el port para comparar lo que manda a
// la lista una función del motor con lo que mandaría la nuestra. Forma de los
// argumentos, de `crates/victory-gpu/src/list.rs` de la capa de referencia y de lo que
// pasa el código del juego en cada llamada.
#include "list.h"

#include <cstring>

#include "descriptor.h"
#include "lt/graphics/capture.h"
#include "root.h"

namespace lt::graphics {

namespace {

using capture::record;

#define LT_CALLER reinterpret_cast<std::uint64_t>(_ReturnAddress())

std::uint64_t present(const void* pointer)
{
    return pointer != nullptr ? 1 : 0;
}

std::uint64_t bits(float value)
{
    std::uint32_t out;
    static_assert(sizeof(out) == sizeof(value));
    std::memcpy(&out, &value, sizeof(out));
    return out;
}

// Lo mismo para la tarjeta, si la hay: la orden queda en la grabación de la lista.
void note(This self, host::OpKind kind, std::uint32_t a = 0, std::uint64_t b = 0, std::uint64_t c = 0,
    const void* payload = nullptr, std::size_t bytes = 0)
{
    if (!host::active()) {
        return;
    }
    host::Op op;
    op.kind = kind;
    op.a = a;
    op.b = b;
    op.c = c;
    list_record(self, op, payload, bytes);
}

// Un valor de 32 bits: topología, referencia de plantilla, valores de la consola.
template <unsigned Position, unsigned Slot>
void WINAPI one_u32(This self, std::uint32_t value)
{
    tally(Kind::list, Position);
    record(Slot, LT_CALLER, {value});
    if constexpr (Position == 20) {
        note(self, host::OpKind::topology, value);
    } else if constexpr (Position == 24) {
        note(self, host::OpKind::stencil_ref, value);
    }
}

// Un valor de 64 bits o un objeto: operación de dibujo, firma raíz, valores de la consola.
template <unsigned Position, unsigned Slot>
void WINAPI one_u64(This self, std::uint64_t value)
{
    tally(Kind::list, Position);
    record(Slot, LT_CALLER, {value});
    if constexpr (Position == 33 || Position == 34) {
        if (!host::active()) {
            return;
        }
        host::Op op;
        op.kind = Position == 33 ? host::OpKind::compute_root : host::OpKind::graphics_root;
        op.root = title_root_of(reinterpret_cast<This>(value));
        list_record(self, op);
    }
}

// Raíz y valor de 64 bits: tablas de recursos y búferes por raíz.
template <unsigned Position, unsigned Slot>
void WINAPI root_u64(This self, std::uint32_t root, std::uint64_t value)
{
    tally(Kind::list, Position);
    record(Slot, LT_CALLER, {root, value});
    if constexpr (Position == 35 || Position == 36) {
        note(self, Position == 35 ? host::OpKind::compute_table : host::OpKind::graphics_table, root, value);
    } else if constexpr (Position >= 41 && Position <= 46) {
        note(self, Position % 2 == 1 ? host::OpKind::compute_view : host::OpKind::graphics_view, root, value,
            (Position - 41) / 2);
    }
}

// Una constante de raíz suelta.
template <unsigned Position, unsigned Slot>
void WINAPI root_constant(This self, std::uint32_t root, std::uint32_t value, std::uint32_t offset)
{
    tally(Kind::list, Position);
    record(Slot, LT_CALLER, {root, value, offset});
    note(self, Position == 37 ? host::OpKind::compute_constants : host::OpKind::graphics_constants, root, offset, 0, &value,
        sizeof(value));
}

// Cuántos y dónde: visores (6 números) y rectángulos de recorte (4).
template <unsigned Position, unsigned Slot, std::size_t Stride>
void WINAPI counted(This self, std::uint32_t count, const void* items)
{
    tally(Kind::list, Position);
    record(Slot, LT_CALLER, {count, present(items)}, items, items != nullptr ? count * Stride : 0);
    if (items != nullptr) {
        note(self, Position == 21 ? host::OpKind::viewports : host::OpKind::scissors, count, 0, 0, items, count * Stride);
    }
}

// Un bloque de 16 bytes: factor de mezcla, vista del búfer de índices.
template <unsigned Position, unsigned Slot>
void WINAPI block16(This self, const void* block)
{
    tally(Kind::list, Position);
    record(Slot, LT_CALLER, {present(block)}, block, block != nullptr ? 16 : 0);
    if (!host::active()) {
        return;
    }
    host::Op op;
    if constexpr (Position == 23) {
        op.kind = host::OpKind::blend_factor;
        if (block != nullptr) {
            std::memcpy(op.colour, block, sizeof(op.colour));
        } else {
            op.colour[0] = op.colour[1] = op.colour[2] = op.colour[3] = 1.0f;
        }
    } else {
        // (dirección, bytes, formato); sin vista, no hay búfer de índices.
        op.kind = host::OpKind::index_buffer;
        if (block != nullptr) {
            std::uint32_t words[2];
            std::memcpy(&op.b, block, 8);
            std::memcpy(words, static_cast<const std::uint8_t*>(block) + 8, 8);
            op.a = words[0];
            op.c = words[1];
        }
    }
    list_record(self, op);
}

template <unsigned Position, unsigned Slot>
void WINAPI root_constants(This self, std::uint32_t root, std::uint32_t count, const void* values, std::uint32_t offset)
{
    tally(Kind::list, Position);
    record(Slot, LT_CALLER, {root, count, present(values), offset}, values, values != nullptr ? count * 4 : 0);
    if (values != nullptr) {
        note(self, Position == 39 ? host::OpKind::compute_constants : host::OpKind::graphics_constants, root, offset, 0,
            values, std::size_t{count} * 4);
    }
}

template <unsigned Position, unsigned Slot>
void WINAPI vertex_buffers(This self, std::uint32_t start, std::uint32_t count, const void* views)
{
    tally(Kind::list, Position);
    record(Slot, LT_CALLER, {start, count, present(views)}, views, views != nullptr ? count * 16 : 0);
    // Sin vistas, esas ranuras se quedan sin búfer: `b` dice cuántas.
    static_assert(sizeof(host::VertexView) == 16);
    note(self, host::OpKind::vertex_buffers, start, count, 0, views, views != nullptr ? std::size_t{count} * 16 : 0);
}

// Destinos: las asas de color (una sola si van seguidas) y la de profundidad.
template <unsigned Position, unsigned Slot>
void WINAPI targets(This self, std::uint32_t count, const std::uint64_t* colors, BOOL single, const std::uint64_t* depth)
{
    tally(Kind::list, Position);
    const std::size_t color_bytes = colors == nullptr ? 0 : (single != FALSE ? 1u : count) * 8u;
    record(Slot, LT_CALLER, {count, present(colors), static_cast<std::uint32_t>(single), present(depth)}, colors,
        color_bytes, depth, depth != nullptr ? 8 : 0);
    if (!host::active()) {
        return;
    }
    // Qué textura mira cada asa, y con qué vista, se resuelve ahora: el juego reutiliza
    // esos huecos.
    host::TargetRef refs[9];
    const std::uint32_t used = colors == nullptr ? 0 : (count < 8 ? count : 8);
    for (std::uint32_t index = 0; index < used; ++index) {
        const std::uint64_t handle = single != FALSE ? colors[0] + std::uint64_t{128} * index : colors[index];
        if (!target_ref(handle, false, refs[index])) {
            refs[index] = host::TargetRef{};
        }
    }
    host::Op op;
    op.kind = host::OpKind::targets;
    op.a = used;
    op.b = depth != nullptr && target_ref(*depth, true, refs[used]) ? 1 : 0;
    list_record(self, op, refs, (used + static_cast<std::uint32_t>(op.b)) * sizeof(host::TargetRef));
}

// Dos números de coma flotante (límites de profundidad, deducido).
template <unsigned Position, unsigned Slot>
void WINAPI two_floats(This, float first, float second)
{
    tally(Kind::list, Position);
    record(Slot, LT_CALLER, {bits(first), bits(second)});
}

// Un valor y un par de 32 bits que lo acompaña (método de la consola sin identificar).
template <unsigned Position, unsigned Slot>
void WINAPI value_pair(This, std::uint32_t value, const void* pair)
{
    tally(Kind::list, Position);
    record(Slot, LT_CALLER, {value, present(pair)}, pair, pair != nullptr ? 8 : 0);
}

#undef LT_CALLER

// Las listas nuevas tienen dos métodos más detrás de los borrados: la misma regla que
// `placed` en list.cpp.
constexpr unsigned newer_slot(unsigned position)
{
    return position >= 59 ? position + 2 : position;
}

} // namespace

void fill_state_methods(Table& made, bool newer)
{
    made[20] = slot(&one_u32<20, 20>);             // topología
    made[21] = slot(&counted<21, 21, 24>);         // visores
    made[22] = slot(&counted<22, 22, 16>);         // recortes
    made[23] = slot(&block16<23, 23>);             // factor de mezcla
    made[24] = slot(&one_u32<24, 24>);             // referencia de plantilla
    made[25] = slot(&one_u64<25, 25>);             // operación de dibujo
    made[33] = slot(&one_u64<33, 33>);             // firma raíz de cálculo
    made[34] = slot(&one_u64<34, 34>);             // firma raíz de dibujo
    made[35] = slot(&root_u64<35, 35>);            // tabla de recursos, cálculo
    made[36] = slot(&root_u64<36, 36>);            // tabla de recursos, dibujo
    made[37] = slot(&root_constant<37, 37>);       // constante de raíz, cálculo
    made[38] = slot(&root_constant<38, 38>);       // constante de raíz, dibujo
    made[39] = slot(&root_constants<39, 39>);      // constantes de raíz, cálculo
    made[40] = slot(&root_constants<40, 40>);      // constantes de raíz, dibujo
    made[41] = slot(&root_u64<41, 41>);            // búfer de constantes por raíz, cálculo
    made[42] = slot(&root_u64<42, 42>);            // búfer de constantes por raíz, dibujo
    made[43] = slot(&root_u64<43, 43>);            // búfer de lectura por raíz, cálculo
    made[44] = slot(&root_u64<44, 44>);            // búfer de lectura por raíz, dibujo
    made[45] = slot(&root_u64<45, 45>);            // búfer de escritura por raíz, cálculo
    made[46] = slot(&root_u64<46, 46>);            // búfer de escritura por raíz, dibujo
    made[47] = slot(&block16<47, 47>);             // búfer de índices
    made[48] = slot(&vertex_buffers<48, 48>);      // búferes de vértices
    made[50] = slot(&targets<50, 50>);             // destinos
    if (newer) {
        // Métodos de la capa nueva que el juego llama al volcar estado. Qué son 75, 126
        // y 142 no se sabe todavía; 70 parece los límites de profundidad.
        made[newer_slot(68)] = slot(&two_floats<68, newer_slot(68)>);
        made[newer_slot(73)] = slot(&one_u32<73, newer_slot(73)>);
        made[newer_slot(124)] = slot(&value_pair<124, newer_slot(124)>);
        made[142] = slot(&one_u64<142, 142>);
    }
}

} // namespace lt::graphics
