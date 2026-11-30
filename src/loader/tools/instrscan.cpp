// lt_instrscan: busca en un ejecutable, sin cargarlo, las instrucciones que el
// procesador de la consola tiene y el de este PC puede no tener.
//
// Uso: lt_instrscan <ejecutable> [--list]
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <windows.h>

#include "lt/loader/instruction_scan.h"
#include "lt/titledb/database.h"
#include "lt/titledb/files.h"
#include "lt/titledb/pe.h"

using namespace lt::loader;
using lt::titledb::PeImage;

int wmain(int argc, wchar_t** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2) {
        std::puts("uso: lt_instrscan <ejecutable> [--list]");
        return 2;
    }
    const bool list = argc >= 3 && std::wcscmp(argv[2], L"--list") == 0;
    std::vector<std::uint8_t> file;
    std::string error;
    PeImage image;
    lt::titledb::TitleDb db;
    lt::titledb::FunctionTableStats table_stats;
    if (!lt::titledb::read_file(std::filesystem::path(argv[1]), file, error) || !PeImage::parse(file, image, error) ||
        !lt::titledb::scan_image(image, db, table_stats, error)) {
        std::printf("lt_instrscan: %s\n", error.c_str());
        return 1;
    }

    std::vector<CodeRange> code;
    for (const auto& section : image.sections) {
        if (section.executable() && section.backed_size != 0) {
            code.push_back(CodeRange{section.rva, image.backed(section.rva).first(section.backed_size)});
        }
    }
    std::vector<FunctionRange> functions;
    functions.reserve(db.functions.size());
    for (const auto& row : db.functions) {
        functions.push_back(FunctionRange{row.rva, row.size});
    }

    std::vector<ConsoleInstruction> found;
    ScanStats stats;
    scan_console_instructions(code, functions, found, stats);

    const HostFeatures host = HostFeatures::detect();
    std::printf("funciones leídas           %zu (%zu con bytes que no se decodifican)\n", stats.functions,
        stats.functions_unclean);
    std::printf("código en funciones        %.1f MiB\n", static_cast<double>(stats.function_bytes) / 1048576.0);
    std::printf("código entre funciones     %.1f MiB\n", static_cast<double>(stats.gap_bytes) / 1048576.0);
    std::printf("instrucciones              %llu en %.2f s\n", static_cast<unsigned long long>(stats.instructions),
        stats.seconds);
    std::printf("instrucciones de consola   %zu\n", found.size());
    for (std::size_t feature = 0; feature < static_cast<std::size_t>(CpuFeature::count); ++feature) {
        std::size_t total = 0;
        std::size_t trusted = 0;
        for (const ConsoleInstruction& instruction : found) {
            if (static_cast<std::size_t>(instruction.feature) == feature) {
                ++total;
                trusted += instruction.trusted ? 1 : 0;
            }
        }
        if (total != 0) {
            std::printf("  %-10s %6zu  (%zu en tramos limpios)  este PC %s\n",
                feature_name(static_cast<CpuFeature>(feature)), total, trusted,
                host.has(static_cast<CpuFeature>(feature)) ? "la tiene" : "NO la tiene");
        }
    }
    if (list) {
        for (const ConsoleInstruction& instruction : found) {
            std::printf("  +%#010x  %-9s %u bytes  %s  %s\n", instruction.rva, op_name(instruction.op),
                static_cast<unsigned>(instruction.length), instruction.function_rva != 0 ? "en función" : "entre funciones",
                instruction.trusted ? "limpio" : "dudoso");
        }
    }
    return 0;
}
