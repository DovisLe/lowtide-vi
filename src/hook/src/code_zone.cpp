#include "lt/hook/code_zone.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <vector>

#include <windows.h>

namespace lt::hook {

namespace {

constexpr std::uint64_t allocation_granularity = 0x10000;
// Algo menos de 2 GiB: deja margen para la longitud de la propia instrucción.
constexpr std::uint64_t reach = 0x7FF00000ull;

std::uint64_t align_up(std::uint64_t value, std::uint64_t alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

std::uint64_t align_down(std::uint64_t value, std::uint64_t alignment)
{
    return value & ~(alignment - 1);
}

struct FreeSpan {
    std::uint64_t begin = 0; // primer inicio válido para la zona, ya alineado
    std::uint64_t last = 0;  // último inicio válido para la zona, ya alineado
};

// Huecos libres donde cabe una zona de `size` bytes que empiece dentro de [low, high].
// El recorrido va siempre hacia arriba: VirtualQuery solo describe la memoria desde la
// dirección que se le pregunta en adelante, así que no sirve para ir hacia atrás.
std::vector<FreeSpan> free_spans(std::uint64_t low, std::uint64_t high, std::size_t size)
{
    std::vector<FreeSpan> spans;
    const std::uint64_t window_end = high + size;
    std::uint64_t cursor = low;
    for (int guard = 0; guard < 4000000 && cursor < window_end; ++guard) {
        MEMORY_BASIC_INFORMATION info;
        if (VirtualQuery(reinterpret_cast<const void*>(cursor), &info, sizeof(info)) == 0) {
            break;
        }
        const auto region_begin = reinterpret_cast<std::uint64_t>(info.BaseAddress);
        const std::uint64_t region_end = region_begin + info.RegionSize;
        if (info.State == MEM_FREE) {
            const std::uint64_t first = align_up(std::max(region_begin, low), allocation_granularity);
            const std::uint64_t usable_end = std::min(region_end, window_end);
            if (usable_end >= size && first <= usable_end - size) {
                const std::uint64_t last = align_down(std::min(usable_end - size, high), allocation_granularity);
                if (last >= first) {
                    spans.push_back(FreeSpan{first, last});
                }
            }
        }
        if (region_end <= cursor) {
            break;
        }
        cursor = region_end;
    }
    return spans;
}

std::uint8_t* reserve_at(std::uint64_t address, std::size_t size)
{
    return static_cast<std::uint8_t*>(
        VirtualAlloc(reinterpret_cast<void*>(address), size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
}

// Reserva la zona lo más cerca posible del módulo: primero por encima, en el hueco más
// bajo; si no hay ninguno, por debajo, en el más alto.
std::uint8_t* reserve_near(std::uint64_t low, std::uint64_t high, std::uint64_t module_low, std::uint64_t module_high,
    std::size_t size)
{
    const std::vector<FreeSpan> spans = free_spans(low, high, size);
    for (const FreeSpan& span : spans) {
        const std::uint64_t candidate = std::max(span.begin, align_up(module_high, allocation_granularity));
        if (candidate <= span.last) {
            if (std::uint8_t* reserved = reserve_at(candidate, size)) {
                return reserved;
            }
        }
    }
    for (auto span = spans.rbegin(); span != spans.rend(); ++span) {
        if (span->begin >= module_low) {
            continue;
        }
        // El inicio más alto del hueco con el que la zona entera queda bajo el módulo.
        std::uint64_t candidate = span->last;
        if (module_low >= size) {
            candidate = std::min(candidate, align_down(module_low - size, allocation_granularity));
        }
        if (candidate >= span->begin) {
            if (std::uint8_t* reserved = reserve_at(candidate, size)) {
                return reserved;
            }
        }
    }
    return nullptr;
}

} // namespace

bool fits_rel32(std::uint64_t from, std::uint64_t to)
{
    const std::int64_t delta = static_cast<std::int64_t>(to - from);
    return delta >= std::numeric_limits<std::int32_t>::min() && delta <= std::numeric_limits<std::int32_t>::max();
}

std::unique_ptr<CodeZone> CodeZone::create_near(const void* module_begin, std::size_t module_size, Sizes sizes,
    std::string& error)
{
    SYSTEM_INFO system;
    GetSystemInfo(&system);
    const std::uint64_t page = system.dwPageSize;
    const std::size_t code_bytes = static_cast<std::size_t>(align_up(std::max<std::size_t>(sizes.code_bytes, 1), page));
    const std::size_t data_bytes = static_cast<std::size_t>(align_up(std::max<std::size_t>(sizes.data_bytes, 1), page));
    const std::size_t total = code_bytes + data_bytes;

    const auto module_low = reinterpret_cast<std::uint64_t>(module_begin);
    const std::uint64_t module_high = module_low + module_size;
    if (module_size >= reach || total >= reach - module_size) {
        error = "el módulo y la zona de código juntos no caben en 2 GiB";
        return nullptr;
    }

    // Toda la zona tiene que alcanzar todo el módulo y al revés:
    //   base + total - module_low  <= reach    y    module_high - base <= reach
    const auto user_low = reinterpret_cast<std::uint64_t>(system.lpMinimumApplicationAddress);
    const auto user_high = reinterpret_cast<std::uint64_t>(system.lpMaximumApplicationAddress);
    const std::uint64_t low = std::max(user_low, module_high > reach ? module_high - reach : 0);
    const std::uint64_t high_limit = module_low + reach - total;
    const std::uint64_t high = std::min(high_limit, user_high > total ? user_high - total : 0);
    if (low > high) {
        error = "no hay espacio de direcciones al alcance del módulo";
        return nullptr;
    }

    std::uint8_t* base = reserve_near(low, high, module_low, module_high, total);
    if (base == nullptr) {
        error = "no se encuentra un hueco libre a menos de 2 GiB del módulo";
        return nullptr;
    }

    DWORD previous = 0;
    if (!VirtualProtect(base, code_bytes, PAGE_EXECUTE_READWRITE, &previous)) {
        VirtualFree(base, 0, MEM_RELEASE);
        error = "no se puede dar permiso de ejecución a la zona de código";
        return nullptr;
    }
    std::memset(base, 0xCC, code_bytes);

    std::unique_ptr<CodeZone> zone(new CodeZone());
    zone->base_ = base;
    zone->code_bytes_ = code_bytes;
    zone->data_bytes_ = data_bytes;
    return zone;
}

CodeZone::~CodeZone()
{
    if (base_ != nullptr) {
        VirtualFree(base_, 0, MEM_RELEASE);
    }
}

std::uint8_t* CodeZone::allocate_code(std::size_t size, std::size_t alignment)
{
    if (sealed_ || size == 0) {
        return nullptr;
    }
    const std::size_t at = static_cast<std::size_t>(align_up(code_used_, alignment));
    if (at > code_bytes_ || size > code_bytes_ - at) {
        return nullptr;
    }
    code_used_ = at + size;
    return base_ + at;
}

std::uint8_t* CodeZone::allocate_data(std::size_t size, std::size_t alignment)
{
    if (size == 0) {
        return nullptr;
    }
    const std::size_t at = static_cast<std::size_t>(align_up(data_used_, alignment));
    if (at > data_bytes_ || size > data_bytes_ - at) {
        return nullptr;
    }
    data_used_ = at + size;
    return base_ + code_bytes_ + at;
}

bool CodeZone::seal()
{
    if (sealed_) {
        return true;
    }
    DWORD previous = 0;
    if (!VirtualProtect(base_, code_bytes_, PAGE_EXECUTE_READ, &previous)) {
        return false;
    }
    FlushInstructionCache(GetCurrentProcess(), base_, code_bytes_);
    sealed_ = true;
    return true;
}

bool CodeZone::contains(const void* address) const
{
    const auto* pointer = static_cast<const std::uint8_t*>(address);
    return pointer >= base_ && pointer < base_ + size();
}

bool CodeZone::contains_code(const void* address) const
{
    const auto* pointer = static_cast<const std::uint8_t*>(address);
    return pointer >= base_ && pointer < base_ + code_bytes_;
}

} // namespace lt::hook
