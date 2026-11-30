#include "lt/loader/zone_unwind.h"

#include <algorithm>
#include <cstring>

#include <windows.h>

namespace lt::loader {

namespace {

constexpr std::uint8_t op_push_nonvol = 0;
constexpr std::uint8_t op_alloc_large = 1;
constexpr std::uint8_t op_alloc_small = 2;
constexpr std::uint8_t op_set_fpreg = 3;
constexpr std::uint8_t op_save_nonvol = 4;
constexpr std::uint8_t op_save_nonvol_far = 5;
constexpr std::uint8_t op_epilog = 6; // solo en la versión 2, al principio de la lista
constexpr std::uint8_t op_save_xmm128 = 8;
constexpr std::uint8_t op_save_xmm128_far = 9;
constexpr std::uint8_t op_push_machframe = 10;

constexpr std::uint8_t flag_chain = 4;

// Casillas de 2 bytes que ocupa un código; 0 si no se conoce.
std::size_t code_slots(std::uint8_t op, std::uint8_t info)
{
    switch (op) {
    case op_push_nonvol:
    case op_alloc_small:
    case op_set_fpreg:
    case op_push_machframe:
        return 1;
    case op_alloc_large:
        return info == 0 ? 2 : 3;
    case op_save_nonvol:
    case op_save_xmm128:
        return 2;
    case op_save_nonvol_far:
    case op_save_xmm128_far:
        return 3;
    default:
        return 0;
    }
}

std::vector<std::uint8_t> finish_info(std::uint8_t frame, const std::vector<std::uint8_t>& codes)
{
    const std::size_t slots = codes.size() / 2;
    std::vector<std::uint8_t> out(4 + ((slots + 1) & ~std::size_t{1}) * 2, 0);
    out[0] = 1; // versión 1, sin manejador y sin encadenar
    out[1] = 0; // prólogo de tamaño cero: todos los códigos cuentan en cualquier punto
    out[2] = static_cast<std::uint8_t>(slots);
    out[3] = frame;
    std::memcpy(out.data() + 4, codes.data(), codes.size());
    return out;
}

void push_alloc_small(std::vector<std::uint8_t>& codes, std::uint32_t bytes)
{
    codes.push_back(0);
    codes.push_back(static_cast<std::uint8_t>(op_alloc_small | ((bytes / 8 - 1) << 4)));
}

} // namespace

ZoneUnwind::~ZoneUnwind()
{
    if (table_ != nullptr) {
        RtlDeleteGrowableFunctionTable(table_);
    }
}

const std::uint8_t* ZoneUnwind::store_info(const std::vector<std::uint8_t>& info)
{
    std::uint8_t* memory = zone_.allocate_data(info.size(), 4);
    if (memory != nullptr) {
        std::memcpy(memory, info.data(), info.size());
    }
    return memory;
}

void ZoneUnwind::add(const std::uint8_t* begin, std::size_t size, const std::uint8_t* info)
{
    if (size == 0 || info == nullptr) {
        return;
    }
    Entry entry;
    entry.begin = static_cast<std::uint32_t>(begin - zone_.base());
    entry.end = entry.begin + static_cast<std::uint32_t>(size);
    entry.info = static_cast<std::uint32_t>(info - zone_.base());
    entries_.push_back(entry);
}

bool ZoneUnwind::publish()
{
    if (table_ != nullptr || entries_.empty()) {
        return true;
    }
    std::sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) { return a.begin < b.begin; });
    auto* table = reinterpret_cast<RUNTIME_FUNCTION*>(
        zone_.allocate_data(entries_.size() * sizeof(RUNTIME_FUNCTION), alignof(RUNTIME_FUNCTION)));
    if (table == nullptr) {
        return false;
    }
    for (std::size_t index = 0; index < entries_.size(); ++index) {
        table[index].BeginAddress = entries_[index].begin;
        table[index].EndAddress = entries_[index].end;
        table[index].UnwindData = entries_[index].info;
    }
    // Tabla "ampliable": es la única clase de tabla propia que ven también los
    // recorridos de pila rápidos de Windows, no solo el tratamiento de excepciones.
    const auto count = static_cast<DWORD>(entries_.size());
    if (RtlAddGrowableFunctionTable(&table_, table, count, count, reinterpret_cast<ULONG_PTR>(zone_.code_begin()),
            reinterpret_cast<ULONG_PTR>(zone_.code_end())) != 0) {
        table_ = nullptr;
        return false;
    }
    return true;
}

std::vector<std::uint8_t> unwind_info_for_alloc(std::uint32_t bytes)
{
    std::vector<std::uint8_t> codes;
    push_alloc_small(codes, bytes);
    return finish_info(0, codes);
}

bool unwind_info_as_body(const std::uint8_t* image_base, const std::uint8_t* info, std::uint32_t extra_bytes,
    std::vector<std::uint8_t>& out)
{
    std::vector<std::uint8_t> codes;
    if (extra_bytes != 0) {
        // Lo último que se bajó es lo primero que se deshace: va delante.
        push_alloc_small(codes, extra_bytes);
    }
    std::uint8_t frame = 0;
    // Una función partida en trozos encadena la descripción de cada trozo con la de la
    // función. Aquí se funden en una sola lista.
    for (int depth = 0; depth < 32; ++depth) {
        const std::uint8_t version = info[0] & 7;
        const std::uint8_t flags = static_cast<std::uint8_t>(info[0] >> 3);
        if (version != 1 && version != 2) {
            return false;
        }
        const std::size_t count = info[2];
        std::size_t slot = 0;
        if (version == 2) {
            while (slot < count && (info[4 + slot * 2 + 1] & 0x0F) == op_epilog) {
                ++slot;
            }
        }
        while (slot < count) {
            const std::uint8_t packed = info[4 + slot * 2 + 1];
            const std::uint8_t op = packed & 0x0F;
            const std::size_t slots = code_slots(op, static_cast<std::uint8_t>(packed >> 4));
            if (slots == 0 || slot + slots > count) {
                return false;
            }
            if (op == op_set_fpreg) {
                if (frame != 0 && frame != info[3]) {
                    return false;
                }
                frame = info[3];
            }
            codes.push_back(0); // desplazamiento en el prólogo: ya no importa
            codes.push_back(packed);
            for (std::size_t extra = 1; extra < slots; ++extra) {
                codes.push_back(info[4 + (slot + extra) * 2]);
                codes.push_back(info[4 + (slot + extra) * 2 + 1]);
            }
            slot += slots;
        }
        if ((flags & flag_chain) == 0) {
            if (codes.size() / 2 > 255) {
                return false;
            }
            out = finish_info(frame, codes);
            return true;
        }
        // Tras los códigos, alineada a 4 bytes, va la entrada de la función encadenada.
        const std::size_t chained_at = 4 + ((count + 1) & ~std::size_t{1}) * 2;
        std::uint32_t parent_info = 0;
        std::memcpy(&parent_info, info + chained_at + 8, sizeof(parent_info));
        info = image_base + parent_info;
    }
    return false;
}

} // namespace lt::loader
