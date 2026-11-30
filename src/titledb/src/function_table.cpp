#include "lt/titledb/function_table.h"

#include <algorithm>

#include "bytes.h"

namespace lt::titledb {

namespace {

using detail::peek_le;

constexpr std::uint8_t unwind_chain_info = 4;
constexpr unsigned max_chain_depth = 32;

struct UnwindHeader {
    std::uint8_t flags = 0;
    std::uint8_t code_count = 0;
};

bool read_unwind_header(const PeImage& image, std::uint32_t rva, UnwindHeader& out)
{
    std::uint8_t raw[4];
    if (!image.read(rva, raw)) {
        return false;
    }
    const std::uint8_t version = raw[0] & 7;
    out.flags = static_cast<std::uint8_t>(raw[0] >> 3);
    out.code_count = raw[2];
    return version == 1 || version == 2;
}

bool read_runtime_function(const PeImage& image, std::uint64_t rva, PeRuntimeFunction& out)
{
    std::uint8_t raw[12];
    if (rva > image.headers.image_size || !image.read(static_cast<std::uint32_t>(rva), raw)) {
        return false;
    }
    out.begin = peek_le<std::uint32_t>(raw);
    out.end = peek_le<std::uint32_t>(raw + 4);
    out.unwind = peek_le<std::uint32_t>(raw + 8);
    return true;
}

// Sigue la cadena de desenrollado hasta la función raíz. Devuelve false si algún
// eslabón no se puede leer; lo averiguado hasta ahí queda en la fila.
bool resolve_unwind(const PeImage& image, const PeRuntimeFunction& entry, FunctionRow& row)
{
    PeRuntimeFunction current = entry;
    bool chained = false;
    bool readable = true;
    for (unsigned depth = 0;; ++depth) {
        if (depth > max_chain_depth) {
            readable = false;
            break;
        }
        PeRuntimeFunction next;
        if ((current.unwind & 1) != 0) {
            // Forma indirecta: el campo apunta a otra entrada de la tabla, no a la información.
            if (!read_runtime_function(image, current.unwind & ~std::uint32_t{1}, next)) {
                readable = false;
                break;
            }
        } else {
            UnwindHeader header;
            if (!read_unwind_header(image, current.unwind, header)) {
                readable = false;
                break;
            }
            if (depth == 0) {
                row.flags |= header.flags & (fn_exception_handler | fn_termination_handler);
            }
            if ((header.flags & unwind_chain_info) == 0) {
                break;
            }
            // La entrada del padre va tras los códigos, que ocupan un número par de casillas.
            const std::uint32_t code_slots = (std::uint32_t{header.code_count} + 1) & ~std::uint32_t{1};
            if (!read_runtime_function(image, std::uint64_t{current.unwind} + 4 + code_slots * 2, next)) {
                readable = false;
                break;
            }
        }
        chained = true;
        current = next;
    }

    if (chained && current.begin != row.rva) {
        if (current.begin < image.headers.image_size) {
            row.flags |= fn_fragment;
            row.parent = current.begin;
        } else {
            readable = false;
        }
    }
    return readable;
}

} // namespace

void build_function_table(const PeImage& image, std::vector<FunctionRow>& rows, FunctionTableStats& stats)
{
    rows.clear();
    stats = FunctionTableStats{};
    const std::uint32_t image_size = image.headers.image_size;
    stats.directory_entries = static_cast<std::uint32_t>(image.runtime_functions.size());
    rows.reserve(image.runtime_functions.size());

    bool have_previous = false;
    std::uint32_t previous_begin = 0;
    for (const PeRuntimeFunction& entry : image.runtime_functions) {
        if (entry.begin == 0 && entry.end == 0 && entry.unwind == 0) {
            ++stats.empty_entries;
            continue;
        }
        if (have_previous && entry.begin < previous_begin) {
            ++stats.unsorted_entries;
        }
        have_previous = true;
        previous_begin = entry.begin;

        if (entry.begin >= image_size) {
            // No puede ser una fila: no hay dirección de la imagen a la que asociarla.
            ++stats.bad_range;
            continue;
        }

        FunctionRow row;
        row.rva = entry.begin;
        row.parent = entry.begin;
        if (entry.end < entry.begin || entry.end > image_size) {
            row.flags |= fn_bad_range;
            ++stats.bad_range;
        } else if (entry.end == entry.begin) {
            row.flags |= fn_zero_size;
            ++stats.zero_size;
        } else {
            row.size = entry.end - entry.begin;
            if (!image.in_backed_executable(row.rva, row.size)) {
                row.flags |= fn_not_executable;
                ++stats.not_executable;
            }
        }
        if (!resolve_unwind(image, entry, row)) {
            row.flags |= fn_bad_unwind;
            ++stats.bad_unwind;
        }
        rows.push_back(row);
    }

    std::stable_sort(rows.begin(), rows.end(), [](const FunctionRow& a, const FunctionRow& b) { return a.rva < b.rva; });

    // Dos filas con el mismo inicio harían ambigua la búsqueda; se conserva la primera.
    const auto last = std::unique(rows.begin(), rows.end(),
        [](const FunctionRow& a, const FunctionRow& b) { return a.rva == b.rva; });
    stats.duplicate_entries = static_cast<std::uint32_t>(rows.end() - last);
    rows.erase(last, rows.end());

    std::uint64_t reach = 0;
    for (FunctionRow& row : rows) {
        if (row.rva < reach) {
            row.flags |= fn_overlaps;
            ++stats.overlapping;
        }
        reach = std::max(reach, std::uint64_t{row.rva} + row.size);
    }

    for (FunctionRow& row : rows) {
        stats.total_bytes += row.size;
        if (!row.is_fragment()) {
            continue;
        }
        ++stats.fragments;
        const auto parent = std::lower_bound(rows.begin(), rows.end(), row.parent,
            [](const FunctionRow& candidate, std::uint32_t rva) { return candidate.rva < rva; });
        if (parent == rows.end() || parent->rva != row.parent) {
            row.flags |= fn_orphan_fragment;
            ++stats.orphan_fragments;
        }
    }
    stats.rows = static_cast<std::uint32_t>(rows.end() - rows.begin());
}

} // namespace lt::titledb
