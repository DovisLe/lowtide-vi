// lt: herramienta de línea de comandos de la base de funciones.
//
//   lt scan <ejecutable>          analiza un ejecutable y guarda su base en la carpeta local
//   lt info                       resumen de la base
//   lt sym <dirección|nombre>...  traduce direcciones a nombres y nombres a direcciones
//   lt names import <fichero>     incorpora una lista de nombres
//   lt names check                comprueba que cada nombre sigue apuntando al mismo código
//   lt names list                 lista los nombres
//
// Todo lo que escribe va a la carpeta local, que no se versiona: depende de la copia del
// ejecutable que tenga cada uno.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <windows.h>

#include "lt/titledb/database.h"
#include "lt/titledb/files.h"
#include "lt/titledb/names.h"
#include "lt/titledb/pe.h"
#include "lt/titledb/symbolize.h"

namespace fs = std::filesystem;
using namespace lt::titledb;

namespace {

constexpr int exit_ok = 0;
constexpr int exit_failed = 1;
constexpr int exit_usage = 2;

constexpr char current_file_name[] = "current.txt";

struct Options {
    fs::path local;
    std::string build;
    bool replace = false;
    std::vector<std::string> arguments; // lo que no es opción, en UTF-8
    std::vector<fs::path> paths;        // lo mismo, como rutas
};

std::string to_utf8(std::wstring_view text)
{
    if (text.empty()) {
        return {};
    }
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr,
        nullptr);
    std::string result(static_cast<std::size_t>(std::max(length, 0)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), length, nullptr, nullptr);
    return result;
}

std::wstring environment(const wchar_t* name)
{
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) {
        return {};
    }
    std::wstring value(needed, L'\0');
    const DWORD written = GetEnvironmentVariableW(name, value.data(), needed);
    value.resize(written < needed ? written : 0);
    return value;
}

std::string hex32(std::uint32_t value)
{
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%08x", value);
    return buffer;
}

std::string hex64(std::uint64_t value)
{
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "0x%llx", static_cast<unsigned long long>(value));
    return buffer;
}

void print_usage()
{
    std::puts(
        "lt - base de funciones de Lowtide VI\n"
        "\n"
        "  lt scan <ejecutable>           analiza un ejecutable y guarda su base\n"
        "  lt info                        resumen de la base\n"
        "  lt sym <direccion|nombre>...   traduce direcciones y nombres\n"
        "  lt names import <fichero>      incorpora una lista de nombres\n"
        "  lt names check                 comprueba que los nombres siguen siendo validos\n"
        "  lt names list                  lista los nombres\n"
        "\n"
        "Opciones:\n"
        "  --local <carpeta>   carpeta local (por defecto LOWTIDE_LOCAL, o ./local)\n"
        "  --build <id>        compilacion a usar (por defecto, la del ultimo scan)\n"
        "  --replace           en 'names import', permite cambiar un nombre ya puesto\n"
        "\n"
        "Lista de nombres para importar, una funcion por linea, separada por tabuladores:\n"
        "  direccion   nombre   [leido|medido|deducido]   [nota]");
}

bool is_build_folder_name(const std::string& name)
{
    return name.size() == 16
        && std::all_of(name.begin(), name.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::vector<std::string> list_builds(const fs::path& local)
{
    std::vector<std::string> builds;
    std::error_code code;
    for (fs::directory_iterator it(local, code), end; !code && it != end; it.increment(code)) {
        const std::string name = path_text(it->path().filename());
        if (it->is_directory(code) && is_build_folder_name(name)
            && fs::exists(it->path() / database_file_name, code)) {
            builds.push_back(name);
        }
    }
    std::sort(builds.begin(), builds.end());
    return builds;
}

// Decide con qué compilación se trabaja: la pedida, la del último scan o la única que hay.
bool resolve_build(const Options& options, std::string& build, std::string& error)
{
    const std::vector<std::string> builds = list_builds(options.local);
    if (builds.empty()) {
        error = "no hay ninguna base en '" + path_text(options.local) + "'; ejecute primero 'lt scan <ejecutable>'";
        return false;
    }
    if (!options.build.empty()) {
        std::vector<std::string> matches;
        for (const std::string& candidate : builds) {
            if (candidate.compare(0, options.build.size(), options.build) == 0) {
                matches.push_back(candidate);
            }
        }
        if (matches.size() != 1) {
            error = matches.empty() ? "ninguna compilación empieza por '" + options.build + "'"
                                    : "varias compilaciones empiezan por '" + options.build + "'";
            return false;
        }
        build = matches.front();
        return true;
    }

    std::vector<std::uint8_t> bytes;
    std::string ignored;
    std::error_code code;
    if (fs::exists(options.local / current_file_name, code) && read_file(options.local / current_file_name, bytes, ignored)) {
        std::string text(bytes.begin(), bytes.end());
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
            text.pop_back();
        }
        if (std::find(builds.begin(), builds.end(), text) != builds.end()) {
            build = text;
            return true;
        }
    }
    if (builds.size() == 1) {
        build = builds.front();
        return true;
    }
    error = "hay varias compilaciones en '" + path_text(options.local) + "'; elija una con --build";
    return false;
}

struct Workspace {
    std::string build;
    fs::path folder;
    TitleDb db;
    NameTable names;
};

bool open_workspace(const Options& options, Workspace& workspace)
{
    std::string error;
    if (!resolve_build(options, workspace.build, error)) {
        std::fprintf(stderr, "lt: %s\n", error.c_str());
        return false;
    }
    workspace.folder = options.local / workspace.build;
    if (!load_db(workspace.folder / database_file_name, workspace.db, error)
        || !load_names(workspace.folder / names_file_name, workspace.names, error)) {
        std::fprintf(stderr, "lt: %s\n", error.c_str());
        return false;
    }
    return true;
}

std::size_t count_libraries(const TitleDb& db)
{
    std::set<std::string> libraries;
    for (const PeImport& item : db.imports) {
        std::string name = item.dll;
        for (char& c : name) {
            if (c >= 'A' && c <= 'Z') {
                c = static_cast<char>(c - 'A' + 'a');
            }
        }
        libraries.insert(std::move(name));
    }
    return libraries.size();
}

void print_summary(const TitleDb& db, const NameTable* names)
{
    const Symbolizer symbolizer(db, names);
    std::printf("compilación     %s\n", db.short_id().c_str());
    std::printf("base preferida  %s\n", hex64(db.image_base).c_str());
    std::printf("imagen          %u bytes\n", db.image_size);
    std::printf("entrada         +0x%s  %s\n", hex32(db.entry_rva).c_str(), symbolizer.describe(db.entry_rva).c_str());
    std::printf("funciones       %zu (%zu son fragmentos de otra)\n", db.functions.size(), db.fragment_count());
    std::printf("código          %.1f MiB\n", static_cast<double>(db.total_bytes()) / (1024.0 * 1024.0));
    std::printf("importaciones   %zu de %zu bibliotecas\n", db.imports.size(), count_libraries(db));
    std::printf("exportaciones   %zu\n", db.exports.size());
    std::printf("reubicaciones   %zu dentro de funciones\n", db.code_relocs.size());
    if (names != nullptr) {
        std::size_t by_evidence[3] = {0, 0, 0};
        for (const NameEntry& entry : names->entries()) {
            ++by_evidence[static_cast<std::size_t>(entry.evidence)];
        }
        std::printf("nombres         %zu (leído %zu, medido %zu, deducido %zu)\n", names->size(), by_evidence[0],
            by_evidence[1], by_evidence[2]);
    }
}

void print_anomalies(const FunctionTableStats& stats)
{
    std::printf("anomalías       %u\n", stats.anomalies());
    const struct {
        const char* label;
        std::uint32_t count;
    } rows[] = {
        {"entradas desordenadas", stats.unsorted_entries},
        {"entradas repetidas", stats.duplicate_entries},
        {"de tamaño cero", stats.zero_size},
        {"con rango imposible", stats.bad_range},
        {"fuera del código", stats.not_executable},
        {"solapadas", stats.overlapping},
        {"con desenrollado ilegible", stats.bad_unwind},
        {"fragmentos sin padre", stats.orphan_fragments},
    };
    for (const auto& row : rows) {
        if (row.count != 0) {
            std::printf("  %-26s %u\n", row.label, row.count);
        }
    }
}

// Devuelve cuántos nombres han dejado de ser válidos e imprime cuáles.
std::size_t report_name_checks(const TitleDb& db, const NameTable& names, bool verbose)
{
    std::size_t broken = 0;
    std::size_t unstamped = 0;
    for (const NameCheck& check : check_names(db, names)) {
        const char* reason = nullptr;
        switch (check.status) {
        case NameStatus::ok:
            break;
        case NameStatus::no_fingerprint:
            ++unstamped;
            if (verbose) {
                std::printf("  sin huella   +0x%s  %s\n", hex32(check.entry->rva).c_str(), check.entry->name.c_str());
            }
            break;
        case NameStatus::not_a_function:
            reason = "ya no es el inicio de una función";
            break;
        case NameStatus::fingerprint_mismatch:
            reason = "el código ha cambiado";
            break;
        }
        if (reason != nullptr) {
            ++broken;
            std::printf("  NO VÁLIDO    +0x%s  %s: %s\n", hex32(check.entry->rva).c_str(), check.entry->name.c_str(),
                reason);
        }
    }
    std::printf("nombres comprobados: %zu, no válidos: %zu, sin huella: %zu\n", names.size(), broken, unstamped);
    return broken;
}

int command_scan(const Options& options)
{
    if (options.paths.size() != 1) {
        std::fprintf(stderr, "lt: 'scan' necesita la ruta de un ejecutable\n");
        return exit_usage;
    }
    std::string error;
    std::vector<std::uint8_t> file;
    PeImage image;
    TitleDb db;
    FunctionTableStats stats;
    if (!read_file(options.paths[0], file, error) || !PeImage::parse(file, image, error)
        || !scan_image(image, db, stats, error)) {
        std::fprintf(stderr, "lt: %s\n", error.c_str());
        return exit_failed;
    }

    const fs::path folder = options.local / db.short_id();
    const fs::path db_path = folder / database_file_name;
    const std::string short_id = db.short_id() + "\n";
    if (!save_db(db_path, db, error)
        || !write_file(options.local / current_file_name,
               std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(short_id.data()), short_id.size()),
               error)) {
        std::fprintf(stderr, "lt: %s\n", error.c_str());
        return exit_failed;
    }

    NameTable names;
    const bool names_ok = load_names(folder / names_file_name, names, error);
    std::printf("fichero         %zu bytes\n", file.size());
    print_summary(db, names_ok ? &names : nullptr);
    print_anomalies(stats);
    std::printf("base guardada en %s\n", path_text(db_path).c_str());
    if (!names_ok) {
        std::fprintf(stderr, "lt: %s\n", error.c_str());
        return exit_failed;
    }
    if (!names.empty() && report_name_checks(db, names, false) != 0) {
        return exit_failed;
    }
    return exit_ok;
}

int command_info(const Options& options)
{
    if (!options.arguments.empty()) {
        std::fprintf(stderr, "lt: 'info' no lleva argumentos\n");
        return exit_usage;
    }
    Workspace workspace;
    if (!open_workspace(options, workspace)) {
        return exit_failed;
    }
    print_summary(workspace.db, &workspace.names);
    std::printf("carpeta         %s\n", path_text(workspace.folder).c_str());
    return exit_ok;
}

void print_function_line(const TitleDb& db, const NameTable& names, const Symbolizer& symbolizer, std::uint32_t rva)
{
    const Resolved found = symbolizer.resolve(rva);
    std::printf("%s  +0x%s  %s", hex64(db.image_base + rva).c_str(), hex32(rva).c_str(),
        symbolizer.describe(rva).c_str());
    if (found.row != nullptr && found.offset == 0) {
        std::printf("  [%u bytes", found.row->size);
        if (const NameEntry* entry = names.find_rva(rva)) {
            std::printf(", %.*s", static_cast<int>(evidence_text(entry->evidence).size()),
                evidence_text(entry->evidence).data());
        }
        std::printf("]");
    }
    std::printf("\n");
}

int command_sym(const Options& options)
{
    if (options.arguments.empty()) {
        std::fprintf(stderr, "lt: 'sym' necesita al menos una dirección o un nombre\n");
        return exit_usage;
    }
    Workspace workspace;
    if (!open_workspace(options, workspace)) {
        return exit_failed;
    }
    const Symbolizer symbolizer(workspace.db, &workspace.names);
    int result = exit_ok;
    for (const std::string& argument : options.arguments) {
        std::uint32_t rva = 0;
        std::uint64_t address = 0;
        // Primero como nombre: "add" es un nombre posible y también hexadecimal.
        if (symbolizer.address_of(argument, rva)) {
            print_function_line(workspace.db, workspace.names, symbolizer, rva);
        } else if (parse_hex_u64(argument, address)) {
            if (address_to_rva(workspace.db, address, rva)) {
                print_function_line(workspace.db, workspace.names, symbolizer, rva);
            } else {
                std::printf("%s  fuera de la imagen\n", hex64(address).c_str());
                result = exit_failed;
            }
        } else {
            std::printf("%s  nombre desconocido\n", argument.c_str());
            result = exit_failed;
        }
    }
    return result;
}

int command_names_import(const Options& options)
{
    if (options.paths.size() != 2) {
        std::fprintf(stderr, "lt: 'names import' necesita la ruta de una lista de nombres\n");
        return exit_usage;
    }
    Workspace workspace;
    if (!open_workspace(options, workspace)) {
        return exit_failed;
    }
    std::string error;
    std::vector<std::uint8_t> bytes;
    if (!read_file(options.paths[1], bytes, error)) {
        std::fprintf(stderr, "lt: %s\n", error.c_str());
        return exit_failed;
    }

    ImportOptions import_options;
    import_options.replace = options.replace;
    ImportReport report;
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    const bool clean = import_names(workspace.db, text, workspace.names, import_options, report);
    for (const NameIssue& issue : report.issues) {
        std::fprintf(stderr, "lt: línea %zu: %s\n", issue.line, issue.message.c_str());
    }
    // Lo que sí se entiende se guarda aunque otras líneas hayan fallado.
    if (report.added + report.updated != 0
        && !save_names(workspace.folder / names_file_name, workspace.names, workspace.build, error)) {
        std::fprintf(stderr, "lt: %s\n", error.c_str());
        return exit_failed;
    }
    std::printf("nombres nuevos: %zu, cambiados: %zu, sin cambios: %zu, líneas rechazadas: %zu\n", report.added,
        report.updated, report.unchanged, report.issues.size());
    return clean ? exit_ok : exit_failed;
}

int command_names_check(const Options& options)
{
    Workspace workspace;
    if (!open_workspace(options, workspace)) {
        return exit_failed;
    }
    return report_name_checks(workspace.db, workspace.names, true) == 0 ? exit_ok : exit_failed;
}

int command_names_list(const Options& options)
{
    Workspace workspace;
    if (!open_workspace(options, workspace)) {
        return exit_failed;
    }
    for (const NameEntry& entry : workspace.names.entries()) {
        const std::string_view evidence = evidence_text(entry.evidence);
        std::printf("+0x%s  %-8.*s  %s", hex32(entry.rva).c_str(), static_cast<int>(evidence.size()), evidence.data(),
            entry.name.c_str());
        if (!entry.note.empty()) {
            std::printf("  # %s", entry.note.c_str());
        }
        std::printf("\n");
    }
    return exit_ok;
}

int command_names(const Options& options)
{
    if (options.arguments.empty()) {
        std::fprintf(stderr, "lt: 'names' necesita una orden: import, check o list\n");
        return exit_usage;
    }
    const std::string& action = options.arguments[0];
    if (action == "import") {
        return command_names_import(options);
    }
    if (options.arguments.size() != 1) {
        std::fprintf(stderr, "lt: 'names %s' no lleva argumentos\n", action.c_str());
        return exit_usage;
    }
    if (action == "check") {
        return command_names_check(options);
    }
    if (action == "list") {
        return command_names_list(options);
    }
    std::fprintf(stderr, "lt: orden desconocida 'names %s'\n", action.c_str());
    return exit_usage;
}

int run(int argc, wchar_t** argv)
{
    Options options;
    std::string command;
    for (int index = 1; index < argc; ++index) {
        const std::wstring_view argument = argv[index];
        if (argument == L"--local" || argument == L"--build") {
            if (index + 1 >= argc) {
                std::fprintf(stderr, "lt: falta el valor de %s\n", to_utf8(argument).c_str());
                return exit_usage;
            }
            ++index;
            if (argument == L"--local") {
                options.local = fs::path(argv[index]);
            } else {
                options.build = to_utf8(argv[index]);
            }
        } else if (argument == L"--replace") {
            options.replace = true;
        } else if (argument == L"--help" || argument == L"-h" || argument == L"/?") {
            print_usage();
            return exit_ok;
        } else if (argument.size() > 2 && argument.substr(0, 2) == L"--") {
            std::fprintf(stderr, "lt: opción desconocida %s\n", to_utf8(argument).c_str());
            return exit_usage;
        } else if (command.empty()) {
            command = to_utf8(argument);
        } else {
            options.arguments.push_back(to_utf8(argument));
            options.paths.emplace_back(argv[index]);
        }
    }

    if (options.local.empty()) {
        const std::wstring from_environment = environment(L"LOWTIDE_LOCAL");
        options.local = from_environment.empty() ? fs::path(L"local") : fs::path(from_environment);
    }

    if (command.empty() || command == "help") {
        print_usage();
        return command.empty() ? exit_usage : exit_ok;
    }
    if (command == "scan") {
        return command_scan(options);
    }
    if (command == "info") {
        return command_info(options);
    }
    if (command == "sym") {
        return command_sym(options);
    }
    if (command == "names") {
        return command_names(options);
    }
    std::fprintf(stderr, "lt: orden desconocida '%s'; pruebe 'lt help'\n", command.c_str());
    return exit_usage;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    // Los mensajes están en UTF-8; sin esto la consola muestra mal las tildes.
    const UINT previous = GetConsoleOutputCP();
    SetConsoleOutputCP(CP_UTF8);
    int result = exit_failed;
    try {
        result = run(argc, argv);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "lt: error inesperado: %s\n", error.what());
    }
    std::fflush(stdout);
    std::fflush(stderr);
    if (previous != 0) {
        SetConsoleOutputCP(previous);
    }
    return result;
}
