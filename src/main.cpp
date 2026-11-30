// lowtide: el anfitrión. Carga el juego y lo deja parado antes de ejecutar.
//
//   lowtide load <ejecutable> [--local <carpeta>] [--no-rewrite] [--verify] [--denied]
//
//   lowtide run  <ejecutable> [--local <carpeta>] [--no-rewrite] [--seconds <n>]
//
// load carga el ejecutable y las bibliotecas del juego de las que importa, enlaza todas
// sus importaciones y cuenta en qué estado queda todo, sin ejecutar nada del juego.
// run hace lo mismo y después le da el control (src/run.cpp).
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include <windows.h>

#include "host.h"
#include "lt/loader/title_loader.h"
#include "lt/titledb/files.h"
#include "lt/titledb/symbolize.h"

namespace fs = std::filesystem;
using namespace lt::loader;

namespace {

constexpr int exit_ok = 0;
constexpr int exit_failed = 1;
constexpr int exit_usage = 2;

void print_usage()
{
    std::puts("Lowtide VI " LOWTIDE_VERSION "\n"
              "\n"
              "uso: lowtide load <ejecutable> [opciones]\n"
              "     lowtide run  <ejecutable> [opciones]\n"
              "\n"
              "  --seconds <n>       run: cuánto se deja correr al juego antes de pararlo (30)\n"
              "  --console <s|x>     run: qué consola se le dice al juego que es (s)\n"
              "  --keys <guion>      run: teclas a su hora para el mando de teclado (150:Enter,190:Enter)\n"
              "  --local <carpeta>   carpeta local (por defecto LOWTIDE_LOCAL, o ./local)\n"
              "  --no-rewrite        no reescribe las instrucciones de consola\n"
              "  --verify            comprueba la huella de todas las funciones, no una muestra\n"
              "  --denied            lista las importaciones denegadas una por una\n"
              "\n"
              "load carga el juego, enlaza sus importaciones y se para ahí: no ejecuta nada suyo.\n"
              "run le da después el control y cuenta hasta dónde llega.");
}

std::string megabytes(std::uint64_t bytes)
{
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f MiB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    return text;
}

void print_module(const LoadedModule& module, const lt::titledb::Symbolizer* symbolizer)
{
    std::printf("\n%s\n", module.name.c_str());
    std::printf("  imagen                    %s en %#llx%s, cargada por Windows en %.0f ms\n", megabytes(module.size).c_str(),
        static_cast<unsigned long long>(reinterpret_cast<std::uint64_t>(module.base)),
        module.at_preferred_base() ? " (su dirección preferida)" : " (Windows la ha movido: su dirección estaba ocupada)",
        module.load_ms);
    std::printf("  copia preparada           %s\n", module.prepared_now ? "escrita ahora" : "reutilizada");
    if (module.has_tls) {
        std::printf("  almacenamiento por hilo   sí, índice %u; %zu avisos quedan a cargo de la capa\n", module.tls_index,
            module.tls_callbacks.size());
    } else {
        std::printf("  almacenamiento por hilo   no usa\n");
    }
    if (module.entry_rva != 0) {
        const std::string name = symbolizer != nullptr ? symbolizer->describe(module.entry_rva) : std::string();
        std::printf("  punto de entrada          +%#x %s (no se ha llamado)\n", module.entry_rva, name.c_str());
    }
    std::printf("  instrucciones de consola  %zu: %zu anuladas, %zu desviadas, %zu sin reescribir, %zu que este PC ya tiene\n",
        module.console_instructions.size(), module.pass.nops, module.pass.detours, module.pass.left, module.pass.native);
    for (const RewriteOutcome& outcome : module.pass.outcomes) {
        if (outcome.action == RewriteAction::left) {
            std::printf("    sin reescribir: %s en +%#x: %s\n", op_name(outcome.instruction.op), outcome.instruction.rva,
                outcome.reason.c_str());
        }
    }
    std::printf("  importaciones             %zu: %zu a Windows, %zu al juego, %zu propias, %zu denegadas (%zu son datos)\n",
        module.imports.size(), module.count(ImportClass::windows), module.count(ImportClass::title),
        module.count(ImportClass::own), module.count(ImportClass::denied), module.count_data());
}

void print_denied(const LoadedTitle& title, bool each)
{
    std::map<std::string, std::vector<const BoundImport*>> by_library;
    std::size_t total = 0;
    for (const auto& module : title.modules()) {
        for (const BoundImport& bound : module->imports) {
            if (bound.gate != nullptr && bound.gate->mode() == GateMode::deny) {
                auto& list = by_library[bound.library];
                if (std::none_of(list.begin(), list.end(),
                        [&](const BoundImport* other) { return other->symbol == bound.symbol; })) {
                    list.push_back(&bound);
                    ++total;
                }
            }
        }
    }
    std::printf("\nfunciones sin nadie detrás  %zu, de %zu bibliotecas\n", total, by_library.size());
    for (const auto& [library, list] : by_library) {
        const std::string& note = list.front()->note;
        std::printf("  %-48s %3zu  %s\n", library.c_str(), list.size(), note.empty() ? "denegada por regla" : note.c_str());
        if (each) {
            for (const BoundImport* bound : list) {
                std::printf("      %s\n", bound->symbol.c_str());
            }
        }
    }
}

// Comprueba sobre la imagen ya cargada lo que el gestor de ganchos va a necesitar: que
// el código en memoria es el que describe la base y que una sonda se pone y se quita.
bool check_hooks(LoadedTitle& title, bool all)
{
    lt::hook::HookManager& hooks = title.hooks();
    const auto& functions = title.db().functions;
    const std::size_t step = all ? 1 : 97;
    std::size_t checked = 0;
    std::size_t mismatched = 0;
    std::size_t accepted = 0;
    for (std::size_t index = 0; index < functions.size(); index += step) {
        if (functions[index].is_fragment()) {
            continue;
        }
        const lt::hook::HookResult result = hooks.check(functions[index].rva);
        ++checked;
        accepted += result.ok() ? 1 : 0;
        mismatched += result.error == lt::hook::HookError::fingerprint_mismatch ? 1 : 0;
    }
    std::printf("\ncerrojo de versión          %zu funciones comprobadas%s, %zu con huella distinta a la base\n", checked,
        all ? "" : " (muestra)", mismatched);
    std::printf("ganchos                     %zu de ellas admiten gancho\n", accepted);

    bool probe_ok = true;
    if (title.title().entry_rva != 0) {
        lt::hook::HookResult result;
        lt::hook::Hook* probe = hooks.install_probe(title.title().entry_rva, result, false);
        probe_ok = probe != nullptr && hooks.uninstall_all();
        std::printf("sonda en el punto de entrada %s\n",
            probe_ok ? "se instala y se retira (apagada: nada se ejecuta)" : result.message.c_str());
    }
    return mismatched == 0 && probe_ok;
}

int command_load(const fs::path& executable, const fs::path& local, bool rewrite, bool verify, bool each_denied)
{
    LoadOptions options;
    options.executable = executable;
    options.local = local;
    options.rewrite_instructions = rewrite;
    std::string error;
    std::unique_ptr<LoadedTitle> title = LoadedTitle::load(options, error);
    if (title == nullptr) {
        std::fprintf(stderr, "lowtide: %s\n", error.c_str());
        return exit_failed;
    }

    std::printf("Lowtide VI " LOWTIDE_VERSION "\n");
    std::printf("compilación                 %s\n", title->db().short_id().c_str());
    std::printf("carpeta local               %s\n", lt::titledb::path_text(title->folder()).c_str());
    const lt::titledb::Symbolizer symbolizer(title->db(), &title->names());
    bool first = true;
    for (const auto& module : title->modules()) {
        print_module(*module, first ? &symbolizer : nullptr);
        first = false;
    }
    std::printf("\npasarelas                   %zu\n", title->gateways().gates().size());
    print_denied(*title, each_denied);
    const bool hooks_ok = check_hooks(*title, verify);

    std::printf("\nplan de direcciones\n");
    for (const AddressRange& range : title->plan().ranges()) {
        std::printf("  %#014llx  %10s  %-16s %-22s %s\n", static_cast<unsigned long long>(range.begin),
            megabytes(range.size).c_str(), class_name(range.cls), range.owner.c_str(), backing_name(range.backing));
    }

    if (!title->seal(error)) {
        std::fprintf(stderr, "lowtide: %s\n", error.c_str());
        return exit_failed;
    }
    std::printf("\nestado: importaciones enlazadas y código de la capa cerrado. El juego no se ha ejecutado.\n");
    return hooks_ok ? exit_ok : exit_failed;
}

int run(int argc, wchar_t** argv)
{
    if (argc < 2 || std::wcscmp(argv[1], L"--help") == 0) {
        print_usage();
        return argc < 2 ? exit_usage : exit_ok;
    }
    if (std::wcscmp(argv[1], L"--version") == 0) {
        std::puts("Lowtide VI " LOWTIDE_VERSION);
        return exit_ok;
    }
    const bool run_title = std::wcscmp(argv[1], L"run") == 0;
    if (!run_title && std::wcscmp(argv[1], L"load") != 0) {
        print_usage();
        return exit_usage;
    }

    fs::path executable;
    fs::path local;
    bool rewrite = true;
    bool verify = false;
    bool each_denied = false;
    unsigned seconds = 30;
    bool keep_going = false;
    bool series_x = false;
    int port = 0;
    bool draw = false;
    std::string keys;
    for (int index = 2; index < argc; ++index) {
        const std::wstring_view argument = argv[index];
        if (argument == L"--local" && index + 1 < argc) {
            local = argv[++index];
        } else if (argument == L"--seconds" && index + 1 < argc) {
            seconds = static_cast<unsigned>(std::wcstoul(argv[++index], nullptr, 10));
        } else if (argument == L"--console" && index + 1 < argc) {
            series_x = std::wstring_view(argv[++index]) == L"x";
        } else if (argument == L"--draw") {
            draw = true;
        } else if (argument == L"--port" && index + 1 < argc) {
            const std::wstring_view mode(argv[++index]);
            port = mode == L"replace" ? 2 : mode == L"verify" ? 1 : 0;
        } else if (argument == L"--keys" && index + 1 < argc) {
            const std::wstring_view script(argv[++index]);
            for (const wchar_t character : script) { // solo letras, cifras y signos
                keys.push_back(character < 0x80 ? static_cast<char>(character) : '?');
            }
        } else if (argument == L"--keep-going") {
            keep_going = true;
        } else if (argument == L"--no-rewrite") {
            rewrite = false;
        } else if (argument == L"--verify") {
            verify = true;
        } else if (argument == L"--denied") {
            each_denied = true;
        } else if (executable.empty() && !argument.starts_with(L"--")) {
            executable = argument;
        } else {
            print_usage();
            return exit_usage;
        }
    }
    if (executable.empty()) {
        print_usage();
        return exit_usage;
    }
    if (local.empty()) {
        wchar_t buffer[1024];
        const DWORD length = GetEnvironmentVariableW(L"LOWTIDE_LOCAL", buffer, 1024);
        local = length != 0 && length < 1024 ? fs::path(buffer) : fs::path("local");
    }
    if (run_title) {
        lt::host::RunOptions options;
        options.executable = executable;
        options.local = local;
        options.rewrite_instructions = rewrite;
        options.seconds = seconds;
        options.keep_going = keep_going;
        options.series_x = series_x;
        options.port = port;
        options.draw = draw;
        options.keys = keys;
        return lt::host::command_run(options);
    }
    return command_load(executable, local, rewrite, verify, each_denied);
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    return run(argc, argv);
}
