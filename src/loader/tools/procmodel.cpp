// lt_procmodel: los dos experimentos que deciden el modelo de proceso (docs/DISENO.md,
// sección 5). Ninguno ejecuta código del ejecutable que se le da.
//
//   A. Copia preparada como biblioteca, cargada por Windows dentro de este proceso.
//      Mide si Windows la acepta, dónde cae, si le da almacenamiento por hilo (también a
//      los hilos que ya existían) y si registra su tabla de funciones.
//   B. Copia preparada como ejecutable, arrancada como proceso. Su única importación es
//      la biblioteca ancla, que anota lo que ve y termina el proceso antes de que el
//      ejecutable reciba el control.
//
// Uso: lt_procmodel <ejecutable> <carpeta de trabajo> [<lt_anchor.dll>]
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <intrin.h>
#include <windows.h>

#include <psapi.h>

#include "lt/loader/prepare.h"
#include "lt/titledb/files.h"
#include "lt/titledb/pe.h"

namespace fs = std::filesystem;
using lt::loader::PrepareMode;
using lt::loader::PrepareOptions;
using lt::loader::PrepareReport;
using lt::titledb::PeImage;

namespace {

int failures = 0;

void line(const char* what, bool ok, const std::string& detail = {})
{
    std::printf("  %-52s %s%s%s\n", what, ok ? "sí" : "NO", detail.empty() ? "" : "  ", detail.c_str());
    if (!ok) {
        ++failures;
    }
}

std::uint64_t private_bytes()
{
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters));
    return counters.PrivateUsage;
}

struct TlsProbe {
    const PeImage* image = nullptr;
    const std::uint8_t* base = nullptr;
    HANDLE go = nullptr;
    bool has_block = false;
    bool matches_template = false;
};

// Mira el bloque por hilo que Windows le ha dado a este hilo para el módulo cargado.
void probe_tls(TlsProbe& probe)
{
    const std::uint32_t index = *reinterpret_cast<const std::uint32_t*>(probe.base + probe.image->tls.index_rva);
    auto** blocks = reinterpret_cast<std::uint8_t**>(__readgsqword(0x58));
    const std::uint8_t* block = blocks != nullptr ? blocks[index] : nullptr;
    probe.has_block = block != nullptr;
    probe.matches_template = block != nullptr &&
        std::memcmp(block, probe.base + probe.image->tls.template_rva, probe.image->tls.template_size) == 0;
}

DWORD WINAPI tls_thread(LPVOID parameter)
{
    auto& probe = *static_cast<TlsProbe*>(parameter);
    if (probe.go != nullptr) {
        WaitForSingleObject(probe.go, INFINITE);
    }
    probe_tls(probe);
    return 0;
}

std::string megabytes(std::uint64_t bytes)
{
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f MiB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    return text;
}

bool experiment_library(const std::vector<std::uint8_t>& file, const PeImage& image, const fs::path& work)
{
    std::printf("\nA. Copia preparada como biblioteca, cargada por Windows en este proceso\n");
    std::vector<std::uint8_t> prepared;
    PrepareReport report;
    std::string error;
    PrepareOptions options;
    options.mode = PrepareMode::library;
    options.keep_tls = true; // lo que se mide es justo qué le da Windows
    if (!lt::loader::prepare_image(file, image, options, prepared, report, error)) {
        std::printf("  no se puede preparar: %s\n", error.c_str());
        return false;
    }
    const fs::path copy = work / "a" / "title.dll";
    fs::create_directories(copy.parent_path());
    if (!lt::titledb::write_file(copy, prepared, error)) {
        std::printf("  no se puede escribir la copia: %s\n", error.c_str());
        return false;
    }

    MEMORY_BASIC_INFORMATION info{};
    VirtualQuery(reinterpret_cast<const void*>(image.headers.image_base), &info, sizeof(info));
    const bool range_free = info.State == MEM_FREE && info.RegionSize >= image.headers.image_size;
    line("la dirección preferida está libre al arrancar", range_free);

    // Un hilo que ya existe cuando se carga la biblioteca.
    TlsProbe before;
    before.image = &image;
    before.go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const HANDLE early = CreateThread(nullptr, 0, tls_thread, &before, 0, nullptr);

    const std::uint64_t private_before = private_bytes();
    const auto started = std::chrono::steady_clock::now();
    const HMODULE module = LoadLibraryExW(copy.c_str(), nullptr, 0);
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started);
    const DWORD load_error = GetLastError();
    char detail[96];
    std::snprintf(detail, sizeof(detail), "%.0f ms", elapsed.count());
    line("Windows carga la copia", module != nullptr,
        module != nullptr ? std::string(detail) : "error " + std::to_string(load_error));
    if (module == nullptr) {
        SetEvent(before.go);
        WaitForSingleObject(early, INFINITE);
        return false;
    }
    const auto* base = reinterpret_cast<const std::uint8_t*>(module);
    line("cae en su dirección preferida", reinterpret_cast<std::uint64_t>(base) == image.headers.image_base);
    line("memoria privada que cuesta cargarla", true, megabytes(private_bytes() - private_before));

    if (image.tls.present) {
        TlsProbe here;
        here.image = &image;
        here.base = base;
        probe_tls(here);
        line("bloque por hilo en el hilo que carga", here.has_block && here.matches_template);

        before.base = base;
        SetEvent(before.go);
        WaitForSingleObject(early, INFINITE);
        line("bloque por hilo en un hilo que ya existía", before.has_block && before.matches_template);

        TlsProbe after;
        after.image = &image;
        after.base = base;
        const HANDLE late = CreateThread(nullptr, 0, tls_thread, &after, 0, nullptr);
        WaitForSingleObject(late, INFINITE);
        CloseHandle(late);
        line("bloque por hilo en un hilo nuevo", after.has_block && after.matches_template);
        const std::uint32_t index = *reinterpret_cast<const std::uint32_t*>(base + image.tls.index_rva);
        line("Windows asigna el índice TLS", true, "índice " + std::to_string(index));
    } else {
        SetEvent(before.go);
        WaitForSingleObject(early, INFINITE);
        std::printf("  (el ejecutable no usa almacenamiento por hilo)\n");
    }
    CloseHandle(early);
    CloseHandle(before.go);

    if (!image.runtime_functions.empty()) {
        DWORD64 found_base = 0;
        const PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(
            reinterpret_cast<DWORD64>(base) + image.runtime_functions.front().begin, &found_base, nullptr);
        line("Windows registra la tabla de funciones", entry != nullptr && found_base == reinterpret_cast<DWORD64>(base));
    }
    return FreeLibrary(module) != 0;
}

bool experiment_executable(const std::vector<std::uint8_t>& file, const PeImage& image, const fs::path& work,
    const fs::path& anchor)
{
    std::printf("\nB. Copia preparada como ejecutable, arrancada como proceso\n");
    std::vector<std::uint8_t> prepared;
    PrepareReport report;
    std::string error;
    PrepareOptions options;
    options.mode = PrepareMode::executable;
    options.anchor_library = "lt_anchor.dll";
    options.anchor_symbol = "lt_anchor";
    options.trap_entry = true;
    if (!lt::loader::prepare_image(file, image, options, prepared, report, error)) {
        std::printf("  no se puede preparar: %s\n", error.c_str());
        return false;
    }
    const fs::path folder = work / "b";
    const fs::path copy = folder / "title.exe";
    const fs::path result = folder / "resultado.txt";
    fs::create_directories(folder);
    std::error_code ignored;
    fs::remove(result, ignored);
    if (!lt::titledb::write_file(copy, prepared, error)) {
        std::printf("  no se puede escribir la copia: %s\n", error.c_str());
        return false;
    }
    fs::copy_file(anchor, folder / "lt_anchor.dll", fs::copy_options::overwrite_existing, ignored);
    if (ignored) {
        std::printf("  no se puede copiar la biblioteca ancla\n");
        return false;
    }

    SetEnvironmentVariableW(L"LT_ANCHOR_REPORT", result.c_str());
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    std::wstring command = L"\"" + copy.wstring() + L"\"";
    const auto started = std::chrono::steady_clock::now();
    const BOOL created = CreateProcessW(copy.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
        folder.c_str(), &startup, &process);
    const DWORD create_error = GetLastError();
    line("Windows crea el proceso", created != 0, created != 0 ? "" : "error " + std::to_string(create_error));
    if (created == 0) {
        return false;
    }
    const DWORD waited = WaitForSingleObject(process.hProcess, 60000);
    if (waited != WAIT_OBJECT_0) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 5000);
    }
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started);
    DWORD exit_code = 0;
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    char detail[96];
    std::snprintf(detail, sizeof(detail), "%.0f ms, código de salida %#lx", elapsed.count(), exit_code);
    line("el ancla toma el control antes que el ejecutable", waited == WAIT_OBJECT_0 && exit_code == 0x4C54, detail);

    std::vector<std::uint8_t> text;
    if (!lt::titledb::read_file(result, text, error)) {
        line("el ancla deja su informe", false);
        return false;
    }
    const std::string report_text(text.begin(), text.end());
    const auto value = [&](const char* key) -> long long {
        const std::string needle = std::string(key) + "=";
        const std::size_t at = report_text.find(needle);
        return at == std::string::npos ? -1 : std::atoll(report_text.c_str() + at + needle.size());
    };
    const std::uint64_t base =
        (static_cast<std::uint64_t>(value("base_alta")) << 32) | static_cast<std::uint64_t>(value("base_baja"));
    line("cae en su dirección preferida", base == image.headers.image_base);
    if (image.tls.present) {
        line("bloque por hilo en el hilo principal", value("tls_bloque") == 1 && value("tls_plantilla_igual") == 1,
            "índice " + std::to_string(value("tls_indice")));
        line("la lista de avisos TLS está retirada", value("tls_avisos") == 0);
    }
    line("Windows registra la tabla de funciones", value("tabla_funciones") == 1);
    return true;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 3) {
        std::puts("uso: lt_procmodel <ejecutable> <carpeta de trabajo> [<lt_anchor.dll>]");
        return 2;
    }
    const fs::path source = argv[1];
    // Absoluta: el proceso del segundo experimento arranca en otra carpeta.
    std::error_code path_error;
    const fs::path work = fs::absolute(argv[2], path_error);
    std::vector<std::uint8_t> file;
    std::string error;
    if (!lt::titledb::read_file(source, file, error)) {
        std::printf("no se puede leer el ejecutable: %s\n", error.c_str());
        return 1;
    }
    PeImage image;
    if (!PeImage::parse(file, image, error)) {
        std::printf("el ejecutable no es válido: %s\n", error.c_str());
        return 1;
    }
    std::printf("imagen de %s, %zu importaciones, TLS %s\n", megabytes(image.headers.image_size).c_str(),
        image.imports.size(), image.tls.present ? "sí" : "no");

    experiment_library(file, image, work);
    if (argc >= 4) {
        experiment_executable(file, image, work, argv[3]);
    } else {
        std::printf("\nB. omitido: no se ha dado la biblioteca ancla\n");
    }
    std::printf("\n%s\n", failures == 0 ? "todo lo medido salió bien" : "hay comprobaciones fallidas");
    return failures == 0 ? 0 : 1;
}
