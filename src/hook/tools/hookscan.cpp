// lt_hookscan: cuenta cuántas funciones de un ejecutable admiten gancho, sin cargarlo.
//
// Aplica a cada función de la tabla el mismo análisis que hace el gestor de ganchos
// antes de instalar (qué instrucciones habría que mover y si se pueden mover) y resume
// el resultado. Solo lee el fichero: no ejecuta nada ni escribe nada.
//
// Uso: lt_hookscan <ejecutable>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include <windows.h>

#include "lt/hook/patch_plan.h"
#include "lt/titledb/database.h"
#include "lt/titledb/files.h"
#include "lt/titledb/function_table.h"
#include "lt/titledb/pe.h"

using namespace lt::titledb;
using namespace lt::hook;

int wmain(int argc, wchar_t** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    if (argc != 2) {
        std::fprintf(stderr, "uso: lt_hookscan <ejecutable>\n");
        return 2;
    }

    std::string error;
    std::vector<std::uint8_t> file;
    PeImage image;
    std::vector<FunctionRow> rows;
    FunctionTableStats stats;
    if (!read_file(std::filesystem::path(argv[1]), file, error) || !PeImage::parse(file, image, error)) {
        std::fprintf(stderr, "lt_hookscan: %s\n", error.c_str());
        return 1;
    }
    build_function_table(image, rows, stats);

    // Tamaño del prólogo de cada función, de su información de desenrollado: mover una
    // instrucción del prólogo cambiándola de tamaño no se admite.
    std::map<std::uint32_t, std::uint32_t> unwind_of;
    for (const PeRuntimeFunction& entry : image.runtime_functions) {
        unwind_of.emplace(entry.begin, entry.unwind);
    }

    std::size_t candidates = 0;
    std::size_t accepted = 0;
    std::size_t skipped_fragments = 0;
    std::size_t skipped_other = 0;
    std::size_t partial_scan = 0;
    std::size_t with_moved_call = 0;
    std::size_t with_resize = 0;
    std::size_t with_relative = 0;
    std::size_t prologue_resize = 0;
    std::map<PatchReject, std::size_t> rejected;

    for (const FunctionRow& row : rows) {
        if (row.is_fragment()) {
            ++skipped_fragments;
            continue;
        }
        if (row.size == 0 || (row.flags & (fn_not_executable | fn_bad_range)) != 0) {
            ++skipped_other;
            continue;
        }
        ++candidates;
        const std::span<const std::uint8_t> bytes = image.backed(row.rva);
        PatchPlan plan;
        PatchReject reject = PatchReject::none;
        std::string detail;
        if (!plan_patch(bytes.data(), row.size, bytes.size(), plan, reject, detail)) {
            ++rejected[reject];
            continue;
        }

        std::uint8_t prolog_size = 0;
        if (const auto found = unwind_of.find(row.rva); found != unwind_of.end() && (found->second & 1) == 0) {
            std::uint8_t header[4] = {};
            if (image.read(found->second, header)) {
                prolog_size = header[1];
            }
        }
        if (plan.first_resized_offset < plan.moved_bytes && plan.first_resized_offset < prolog_size) {
            ++prologue_resize;
            continue;
        }

        ++accepted;
        partial_scan += plan.body_scanned ? 0 : 1;
        with_moved_call += plan.call_returns_to_function ? 1 : 0;
        with_resize += plan.first_resized_offset < plan.moved_bytes ? 1 : 0;
        with_relative += std::any_of(plan.moved.begin(), plan.moved.end(),
                             [](const MovedInstruction& moved) { return moved.kind != MovedInstruction::Kind::copy; })
            ? 1
            : 0;
    }

    const auto percent = [candidates](std::size_t count) {
        return candidates != 0 ? 100.0 * static_cast<double>(count) / static_cast<double>(candidates) : 0.0;
    };
    std::printf("funciones en la tabla        %zu\n", rows.size());
    std::printf("  fragmentos (no se miran)   %zu\n", skipped_fragments);
    std::printf("  sin código que leer        %zu\n", skipped_other);
    std::printf("analizadas                   %zu\n", candidates);
    std::printf("admiten gancho               %zu (%.2f %%)\n", accepted, percent(accepted));
    std::printf("  moviendo algo relativo     %zu\n", with_relative);
    std::printf("  con una llamada movida     %zu\n", with_moved_call);
    std::printf("  cambiando algún tamaño     %zu\n", with_resize);
    std::printf("  con lectura parcial        %zu\n", partial_scan);
    std::size_t refused = prologue_resize;
    for (const auto& [reason, count] : rejected) {
        refused += count;
    }
    std::printf("no admiten gancho            %zu (%.2f %%)\n", refused, percent(refused));
    for (const auto& [reason, count] : rejected) {
        std::printf("  %-58s %zu\n", reject_text(reason), count);
    }
    if (prologue_resize != 0) {
        std::printf("  %-58s %zu\n", "una instrucción del prólogo cambiaría de tamaño", prologue_resize);
    }
    return 0;
}
